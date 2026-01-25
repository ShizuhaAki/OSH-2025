#include "common/spinlock.h"
#include "fs/file.h"
#include <aarch64/mmu.h>
#include <common/defines.h>
#include <common/list.h>
#include <common/sem.h>
#include <common/string.h>
#include <fs/block_device.h>
#include <fs/cache.h>
#include <kernel/mem.h>
#include <kernel/paging.h>
#include <kernel/printk.h>
#include <kernel/proc.h>
#include <kernel/pt.h>
#include <kernel/sched.h>
#include <sys/mman.h>

void init_sections(ListNode *section_head) {
    init_list_node(section_head);
}

void free_sections(struct pgdir *pd) {
    acquire_spinlock(&pd->lock);
    foreach (node, &pd->section_head) {
        struct section *sec = container_of(node, struct section, stnode);
        if (sec->fp != NULL) {
            // Close the file if it's file-backed
            file_close(sec->fp);
        }  
        kfree(sec);
    }
    release_spinlock(&pd->lock);
}
u64 sbrk(i64 size) {
    debugk("sbrk calling %lld\n", size);
    Proc* p = thisproc();
    struct section* heap_sec = NULL;
    acquire_spinlock(&p->pgdir.lock);

    foreach (node, &p->pgdir.section_head) {
        struct section* sec = container_of(node, struct section, stnode);
        if (sec->flags & ST_HEAP) {
            heap_sec = sec;
            break;
        }
    }

    if (heap_sec == NULL) {
        errk("cannot find a heap section, this usually means execve did not create one in the first place\n");
        release_spinlock(&p->pgdir.lock);
        return -1;
    }

    debugk("sbrk: heap section [%llx, %llx)\n", heap_sec->begin, heap_sec->end);
    u64 old_end = heap_sec->end;
    if (size == 0) {
        // no need to allocate more
        // per manual page:  Calling sbrk() with an increment of 0 can be used to find the current location of the program break.
        release_spinlock(&p->pgdir.lock);
        debugk("sbrk will give you %llx\n", old_end);
        return old_end;
    }


    i64 new_end = (i64)old_end + size;
    if (size < 0 && new_end < (i64)heap_sec->begin) {
        warnk("you can't allocate negative memory");
        release_spinlock(&p->pgdir.lock);
        return -1;
    }

    if (size < 0) {
        // Unmap and free fully unused pages in [PGROUNDUP(new_end), PGROUNDUP(old_end))
        u64 unmap_start = PGROUNDUP((u64)new_end);
        u64 unmap_end = PGROUNDUP(old_end);
        for (u64 addr = unmap_start; addr < unmap_end; addr += PAGE_SIZE) {
            PTEntriesPtr pte = get_pte(&p->pgdir, addr, false);
            if (pte != NULL && PAGE_VALID(*pte)) {
                void *page = GET_PTEPTR(*pte);
                kfree_page(page);
                *pte = 0;
            }
        }
        arch_tlbi_vmalle1is();
    }

    heap_sec->end = (u64)new_end;
    release_spinlock(&p->pgdir.lock);
    debugk("sbrk will give you %llx\n", old_end);
    return old_end;
}

int pgfault_handler(u64 iss) {
    /** 
     * (Final) TODO BEGIN
     * 
     * 1. Find the section struct which contains the faulting address `addr`.
     * 2. Check section flags to determine page fault type.
     * 3. Handle the page fault accordingly.
     * 4. Return to user code or kill the process.
     */
    Proc *p = thisproc();
    struct pgdir *pd = &p->pgdir;
    u64 addr =
            arch_get_far();

    infok("pgfault: addr=%llx, pd->pt=%p, ttbr0=%llx\n", addr, pd->pt, arch_get_ttbr0());

    if ((iss << 10) & 0x1) {
        errk("Invalid FAR");
        return -1;
    }
    
    struct section* containing_sec = NULL;
    acquire_spinlock(&p->pgdir.lock);

    foreach (node, &p->pgdir.section_head) {
        struct section* sec = container_of(node, struct section, stnode);
        if (sec->begin <= addr && addr < sec->end) {
            containing_sec = sec;
            break;
        }
    }

    if (containing_sec == NULL) {
        warnk("requested address %llu does not seem be inside any section\n", addr);
        release_spinlock(&p->pgdir.lock);
        return -1;
    }

    u64 page_addr = PAGE_BASE(addr);

    u64 dfsc = iss & 0x3F; // dfsc holds the reason of the fault
    // ARMv8 DFSC encoding (bits [5:2]):
    // Translation fault: 0b0001 (DFSC 0x04-0x07)
    // Access flag fault: 0b0010 (DFSC 0x08-0x0B)
    // Permission fault:  0b0011 (DFSC 0x0C-0x0F)

    if (/* translation fault */ (dfsc & 0x3C) == 0x04) {
        infok("translation fault at addr=%llx, page_addr=%llx\n", addr, page_addr);
        if ((containing_sec->flags & ST_HEAP) || (containing_sec->flags & ST_STACK)) {
            // lazily allocated sections
            void* new_page = kalloc_page();
            if (new_page == NULL) {
                release_spinlock(&p->pgdir.lock);
                return -1;
            }
            vmmap(pd, page_addr, new_page, PTE_USER_DATA);
            release_spinlock(&p->pgdir.lock);
            return 0;
        } else if (containing_sec->fp != NULL) {
            // file backed section (mmap)
            infok("file backed translation fault, loading from file\n");
            
            // Check if page is already mapped
            PTEntriesPtr existing_pte = get_pte(pd, page_addr, false);
            if (existing_pte && PAGE_VALID(*existing_pte)) {
                infok("WARNING: page already mapped with PTE=%llx, but got translation fault!\n", *existing_pte);
                release_spinlock(&p->pgdir.lock);
                return 0;  // Page is already there, just return
            }
            
            u64 flags = PTE_USER_DATA;
            
            // Determine flags based on section protection
            if ((containing_sec->flags & (ST_MMAP_PRIVATE | ST_MMAP_SHARED)) &&
                containing_sec->prot == 1 /* PROT_READ */) {
                flags |= PTE_RO;
            } else if (containing_sec->flags == ST_MMAP_PRIVATE) {
                // For private mappings with write permission, map as RO initially for COW
                flags |= PTE_RO;
            }
            
            infok("flags determined, will call vm_load_from_file\n");
            // Calculate the file offset for this specific page
            u64 page_offset_in_section = page_addr - containing_sec->begin;
            u64 file_offset = containing_sec->offset + page_offset_in_section;
            u64 bytes_to_read = MIN((u64)PAGE_SIZE, containing_sec->length - page_offset_in_section);
            
            // Load just this one page from file
            infok("calling vm_load_from_file: page_addr=%llx, file_offset=%llx, bytes=%llx\n", page_addr, file_offset, bytes_to_read);
            int result = vm_load_from_file(pd, page_addr, containing_sec->fp, 
                                          file_offset, bytes_to_read, flags);
            infok("vm_load_from_file returned %d\n", result);
            
            // Debug: check if page is actually mapped
            PTEntriesPtr check_pte = get_pte(pd, page_addr, false);
            if (check_pte) {
                infok("PTE after load: %llx, valid=%d\n", *check_pte, PAGE_VALID(*check_pte) ? 1 : 0);
            } else {
                errk("PTE is NULL after vm_load_from_file!\n");
            }
            
            release_spinlock(&p->pgdir.lock);
            return result;
        } else {
            errk("unimplemented dfsc %llx", dfsc);
            release_spinlock(&p->pgdir.lock);
            return -1;
        }
    } else if (/* permission fault */ (dfsc >> 2) & (0x3)) {
        infok("permission fault at addr=%llx, page_addr=%llx\n", addr, page_addr);
        if ((iss & (0x40)) == 0) {
            errk("unimplemented: permission fault only understood when writing\n");
            release_spinlock(&p->pgdir.lock);
            return -1;
        }

        if ((containing_sec->flags & (ST_MMAP_PRIVATE | ST_MMAP_SHARED)) && !(containing_sec->prot & PROT_WRITE)) {
            errk("cannot write into a readonly mmap\n");
            release_spinlock(&p->pgdir.lock);
            return -1;
        }

        // we are certain that someone tries to write into the read-only memory
        // so COW should happen
        infok("doing COW\n");
        PTEntriesPtr pte = get_pte(pd, addr, false);
        void *old_page = (void*)P2K(PTE_ADDRESS(*pte));
        void *new_page = kalloc_page();
        if (new_page == NULL) {
            errk("cannot kalloc a new page when doing COW\n");
            release_spinlock(&p->pgdir.lock);
            return -1;
        }
        infok("copying page\n");
        memcpy(new_page, old_page, PAGE_SIZE);
        infok("remapping page\n");
        vmmap(pd, page_addr, new_page, PTE_USER_DATA);
        infok("COW complete\n");
        release_spinlock(&p->pgdir.lock);
        return 0;
    }
    warnk("pgfault handler is GOING DOWN!!!\n");
    release_spinlock(&p->pgdir.lock);
    return -1;
}

void copy_sections(ListNode *from_head, ListNode *to_head)
{
    foreach (node, from_head) {
        struct section* from_sec = container_of(node, struct section, stnode);
        struct section* to_sec = kalloc(sizeof(struct section));
        to_sec->begin = from_sec->begin;
        to_sec->end = from_sec->end;
        to_sec->flags = from_sec->flags;
        to_sec->fp = NULL;
        to_sec->offset = 0;
        to_sec->length = 0;
        to_sec->prot = from_sec->prot;

        if (from_sec->fp != NULL) {
            to_sec->fp = file_dup(from_sec->fp);
            to_sec->offset = from_sec->offset;
            to_sec->length = from_sec->length;
        }

        _insert_into_list(to_head, &to_sec->stnode);
    }
}
