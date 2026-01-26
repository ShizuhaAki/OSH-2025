#include "aarch64/mmu.h"
#include "common/defines.h"
#include "common/list.h"
#include "common/spinlock.h"
#include "fs/file.h"
#include "kernel/paging.h"
#include <aarch64/intrinsic.h>
#include <common/string.h>
#include <kernel/mem.h>
#include <kernel/pt.h>
#include <kernel/printk.h>

// helper macros

static int va_part(u64 va, int level)
{
    switch (level) {
    case 0:
        return VA_PART0(va);
    case 1:
        return VA_PART1(va);
    case 2:
        return VA_PART2(va);
    case 3:
        return VA_PART3(va);
    default:
        errk("Shouldn't access va_part other than 1, 2, 3, but got %d\n",
             level);
        return -1;
    }
}

static PTEntriesPtr dfs_access_page(PTEntriesPtr pt, int level, u64 va,
                                    bool alloc)
{
    int idx = va_part(va, level);

    if (level == 3)
        return &pt[idx];

    if (!PAGE_VALID(pt[idx])) {
        if (!alloc)
            return NULL;

        void *new_pt = kalloc_page();
        memset(new_pt, 0, PAGE_SIZE);
        pt[idx] = K2P(new_pt) | PTE_TABLE;
    }

    PTEntriesPtr next = GET_PTEPTR(pt[idx]);
    return dfs_access_page(next, level + 1, va, alloc);
}

// Return a pointer to the PTE (Page Table Entry) for virtual address 'va'
// If the entry not exists (NEEDN'T BE VALID), allocate it if alloc=true, or return NULL if false.
// THIS ROUTINUE GETS THE PTE, NOT THE PAGE DESCRIBED BY PTE.
// Return Kernel Address.
PTEntriesPtr get_pte(struct pgdir *pgdir, u64 va, bool alloc)
{
    if (pgdir->pt == NULL) {
        if (!alloc)
            return NULL;
        pgdir->pt = kalloc_page();
        memset(pgdir->pt, 0, PAGE_SIZE);
    }
    return dfs_access_page(pgdir->pt, 0, va, alloc);
}

void init_pgdir(struct pgdir *pgdir)
{
    pgdir->pt = kalloc_page();
    memset(pgdir->pt, 0, PAGE_SIZE);
    init_spinlock(&pgdir->lock);
    init_sections(&pgdir->section_head);
}

static void dfs_free_page(PTEntriesPtr p, int dep)
{
    if (dep == 3) {
        kfree_page(p);
        return;
    }

    if (p == NULL) {
        kfree_page(p);
        return;
    }

    for (int i = 0; i < N_PTE_PER_TABLE; i++) {
        if (p[i] != NULL) {
            PTEntriesPtr q = GET_PTEPTR(p[i]);
            dfs_free_page(q, dep + 1);
            p[i] = NULL;
        }
    }

    kfree_page(p);
}

// Free pages used by the page table. If pgdir->pt=NULL, do nothing.
// DONT FREE PAGES DESCRIBED BY THE PAGE TABLE
// note: actual implementation in dfs_free_page
void free_pgdir(struct pgdir *pgdir)
{
    if (pgdir->pt == NULL)
        return;
    dfs_free_page(pgdir->pt, 0);
    pgdir->pt = NULL;
}

void attach_pgdir(struct pgdir *pgdir)
{
    extern PTEntries invalid_pt;
    if (pgdir->pt != NULL)
        arch_set_ttbr0(K2P(pgdir->pt));
    else
        arch_set_ttbr0(K2P(&invalid_pt));
}

/**
 * Map virtual address 'va' to the physical address represented by kernel
 * address 'ka' in page directory 'pd', 'flags' is the flags for the page
 * table entry.
 */
void vmmap(struct pgdir *pd, u64 va, void *ka, u64 flags)
{
    ASSERT(va % PAGE_SIZE == 0);
    ASSERT((u64)ka % PAGE_SIZE == 0);

    PTEntriesPtr pte = get_pte(pd, va, true);

    // Free the original page if there is one
    if (PAGE_VALID(*pte)) {
        void *old_page = GET_PTEPTR(*pte);
        kfree_page(old_page);
    }

    *pte = K2P(ka) | flags;

    // Flush TLB to ensure CPU sees the new mapping
    arch_tlbi_vmalle1is();
}

int vm_load_from_inode(struct pgdir *pd, u64 va, Inode *inode, usize offset,
                       usize size)
{
    usize did_read = 0;
    u64 vptr = va;
    while (did_read < size) {
        void *new_page = kalloc_page();
        memset(new_page, 0, PAGE_SIZE);
        u64 vbase = PAGE_BASE(vptr);
        u64 voffset = vptr - vbase;
        u32 should_read = MIN(PAGE_SIZE - voffset, size - did_read);
        if (inodes.read(inode, (u8 *)new_page + voffset, offset, should_read) !=
            should_read) {
           kfree_page(new_page);
            errk("could not read");
            return -1;
        }
        vmmap(pd, vbase, new_page, PTE_USER_DATA);
        did_read += should_read;
        offset += should_read;
        vptr += should_read;
    }
    return 0;
}

int vm_load_from_file(struct pgdir* pd, u64 va, File* f, usize offset, usize size, u64 flags) {
    usize did_read = 0;
    u64 vptr = va;

    // Preserve original file offset
    usize old_off = f->off;
    f->off = offset;

    while (did_read < size) {
        void *new_page = kalloc_page();
        if (new_page == NULL) {
            f->off = old_off;
            return -1;
        }
        memset(new_page, 0, PAGE_SIZE);

        u64 vbase = PAGE_BASE(vptr);
        u64 voffset = vptr - vbase;
        u32 should_read = MIN(PAGE_SIZE - voffset, size - did_read);

        isize nread = file_read(f, new_page + voffset, should_read);
        if (nread < 0) {
            kfree_page(new_page);
            f->off = old_off;
            return -1;
        }

        vmmap(pd, vbase, new_page, flags);

        did_read += should_read;
        vptr += should_read;
    }

    // Restore original file offset
    f->off = old_off;
    return 0;
}

int vm_write_to_file(struct pgdir* pd, u64 va, File* f, usize offset, usize size) {
    usize did_write = 0;
    u64 vptr = va;
    f->off = offset;

    while (did_write < size) {
        u64 vbase = PAGE_BASE(vptr);
        PTEntriesPtr pte = get_pte(pd, vptr, false);
        if (pte == NULL || !PAGE_VALID(*pte)) {
            return 0;
        }
        void* addr = GET_PTEPTR(*pte);
        u64 voffset = vptr - vbase;
        u32 should_write = MIN(PAGE_SIZE - voffset, size - did_write);
        if (file_write(f, addr, should_write) != should_write) {
            errk("didn't write correctly\n");
            return -1;
        }
        did_write += should_write;
        vptr += should_write;
    }
    return did_write;
}

void copy_pgdir_eager(struct pgdir *src, struct pgdir *dst)
{
    debugk("entering: copy_pgdir_eager\n");
    if (src->pt == NULL) {
        debugk("src->pt is NULL, returning\n");
        return;
    }
    
    debugk("section_head: %p, next: %p\n", &src->section_head, src->section_head.next);
    
    ListNode *node = src->section_head.next;
    while (node != &src->section_head) {
        struct section *sec = container_of(node, struct section, stnode);
        
        debugk("processing section: begin=%p end=%p\n", (void*)sec->begin, (void*)sec->end);
        
        for (u64 page_base = PAGE_BASE(sec->begin); page_base < sec->end;
             page_base += PAGE_SIZE) {
            PTEntriesPtr src_pte = get_pte(src, page_base, false);

            if (src_pte != NULL && PAGE_VALID(*src_pte)) {
                PTEntriesPtr dst_pte = get_pte(dst, page_base, true);
                if (dst_pte != NULL && PAGE_VALID(*dst_pte)) {
                    continue;
                }

                void *new_page = kalloc_page();
                if (new_page == NULL) {
                    errk("failed to kalloc_page\n");
                    PANIC();
                }

                void *src_page = (void *)GET_PTEPTR(*src_pte);
                memcpy(new_page, src_page, PAGE_SIZE);

                u64 flags = PTE_FLAGS(*src_pte);
                *dst_pte = K2P(new_page) | flags;
            }
        }
        
        node = node->next;
    }
    
    arch_tlbi_vmalle1is();
    debugk(":leaving\n");
}

void copy_pgdir_lazy(struct pgdir *src, struct pgdir *dst)
{
    debugk("entering: copy_pgdir_lazy\n");
    if (src->pt == NULL) {
        debugk("src->pt is NULL, returning\n");
        return;
    }
    
    debugk("section_head: %p, next: %p\n", &src->section_head, src->section_head.next);
    
    foreach (node, &src->section_head) {
        struct section *sec = container_of(node, struct section, stnode);

        for (u64 page_base = PAGE_BASE(sec->begin); page_base < sec->end;
             page_base += PAGE_SIZE) {
            PTEntriesPtr src_pte = get_pte(src, page_base, false);

            // Skip unallocated pages
            if (src_pte != NULL && PAGE_VALID(*src_pte)) {
                void *shared_page = GET_PTEPTR(*src_pte);
                PTEntriesPtr dst_pte = get_pte(dst, page_base, true);
                if (dst_pte == NULL) {
                    errk("failed to alloc dst pte\n");
                    PANIC();
                }
                if (PAGE_VALID(*dst_pte)) {
                    continue;
                }

                share_page(shared_page);
                *dst_pte = (*src_pte) | PTE_RO;

                // Change original pte to readonly
                *src_pte |= PTE_RO;
            }
        }
    }

    arch_tlbi_vmalle1is();
    debugk(":leaving\n");
}

/*
 * Copy len bytes from p to user address va in page table pgdir.
 * Allocate physical pages if required.
 * Useful when pgdir is not the current page table.
 */
int copyout(struct pgdir *pd, void *va, void *p, usize len)
{
    u64 vptr = (u64)va;
    while (len > 0) {
        u64 vbase = PAGE_BASE(vptr);
        PTEntriesPtr pte = get_pte(pd, vbase, true);
        if (pte == NULL) {
            return -1;
        }
        if (!PAGE_VALID(*pte)) {
            void *new_page = kalloc_page();
            if (new_page == NULL) {
                return -1;
            }
            *pte = K2P(new_page) | PTE_USER_DATA;
            arch_tlbi_vmalle1is();
        }

        void *page = GET_PTEPTR(*pte);
        usize voffset = vptr - vbase;
        usize should_copy = MIN(PAGE_SIZE - voffset, len);
        memcpy(page + voffset, p, should_copy);
        len -= should_copy;
        p += should_copy;
        vptr += should_copy;
    }
    return 0;
}
