#include "aarch64/mmu.h"
#include "common/list.h"
#include "fs/cache.h"
#include "kernel/printk.h"
#include <elf.h>
#include <common/string.h>
#include <common/defines.h>
#include <kernel/console.h>
#include <kernel/proc.h>
#include <kernel/sched.h>
#include <kernel/syscall.h>
#include <kernel/pt.h>
#include <kernel/mem.h>
#include <kernel/paging.h>
#include <aarch64/trap.h>
#include <fs/file.h>
#include <fs/inode.h>

extern int fdalloc(struct file *f);

int execve(const char *path, char *const argv[], char *const envp[])
{
    // open file
    debugk("execve: path='%s', called by pid=%d\n", path, thisproc()->pid);
    OpContext ctx;
    bcache.begin_op(&ctx);
    Inode *inode = namei(path, &ctx);
    if (inode == NULL) {
        bcache.end_op(&ctx);
        errk("cannot find file %s\n", path);
        return -1;
    }
    inodes.lock(inode);
    debugk("execve[%d], got lock of files\n", thisproc()->pid);
    // read ELF header
    debugk("execve[%d], inode type=%d, size=%d reading ELF header\n",
           thisproc()->pid, inode->entry.type, inode->entry.num_bytes);
    Elf64_Ehdr elf_header;
    usize elf_read = inodes.read(inode, (u8 *)&elf_header, 0, sizeof(Elf64_Ehdr));
    debugk("execve[%d], ELF header read bytes=%llu\n", thisproc()->pid, elf_read);
    if (elf_read != sizeof(Elf64_Ehdr)) {
        errk("failed to read ELF header");
        inodes.unlock(inode);
        inodes.put(&ctx, inode);
        bcache.end_op(&ctx);
        return -1;
    }

    if (memcmp(elf_header.e_ident, ELFMAG, SELFMAG) != 0) {
        inodes.unlock(inode);
        inodes.put(&ctx, inode);
        bcache.end_op(&ctx);
        errk("invalid ELF magic number\n");
        return -1;
    }

    debugk("execve[%d], done checking ELF head\n", thisproc()->pid);
    // create address space
    struct pgdir new_pgdir;
    init_pgdir(&new_pgdir);
    init_sections(&new_pgdir.section_head);

    Elf64_Phdr program_header;
    u64 heap_start = 0;
    for (usize i = 0; i < elf_header.e_phnum; i++) {
        u64 offset = elf_header.e_phoff + i * sizeof(Elf64_Phdr);
        if (inodes.read(inode, (u8 *)&program_header, offset,
                        sizeof(Elf64_Phdr)) != sizeof(Elf64_Phdr)) {
            errk("failed to read ELF program header");
            free_sections(&new_pgdir);
            free_pgdir(&new_pgdir);
            inodes.unlock(inode);
            inodes.put(&ctx, inode);
            bcache.end_op(&ctx);
            return -1;
        }

        // only load if type is PT_LOAD
        if (program_header.p_type != PT_LOAD) {
            continue;
        }

        struct section *sec = (struct section *)kalloc(sizeof(struct section));
        sec->begin = program_header.p_vaddr;
        sec->end = program_header.p_vaddr + program_header.p_memsz;
        sec->flags = 0;
        sec->fp = NULL;
        debugk("execve: PT_LOAD vaddr=%llx memsz=%llx end=%llx\n",
               sec->begin, (u64)program_header.p_memsz, sec->end);

        switch (program_header.p_flags) {
        case (PF_R | PF_W):
            sec->flags = ST_DATA;
            break;
        case (PF_R | PF_X):
            sec->flags = ST_TEXT;
            break;
        default:
            warnk("unexpected program header p_flags: %d\n",
                  program_header.p_flags);
            free_sections(&new_pgdir);
            free_pgdir(&new_pgdir);
            inodes.unlock(inode);
            inodes.put(&ctx, inode);
            bcache.end_op(&ctx);
            return -1;
        }
        _insert_into_list(&new_pgdir.section_head, &sec->stnode);
        heap_start = MAX(sec->end, heap_start);

        // start loading program segments
        vm_load_from_inode(&new_pgdir, sec->begin, inode,
                           program_header.p_offset, program_header.p_filesz);
        u64 vptr = PGROUNDUP(sec->begin + program_header.p_filesz);
        if (program_header.p_filesz < program_header.p_memsz) {
            // we have bss
            while (vptr < sec->end) {
                void *bss_page = kalloc_page();
                if (bss_page == NULL) {
                    free_sections(&new_pgdir);
                    free_pgdir(&new_pgdir);
                    inodes.unlock(inode);
                    inodes.put(&ctx, inode);
                    bcache.end_op(&ctx);
                    return -1;
                }
                memset(bss_page, 0, PAGE_SIZE);
                vmmap(&new_pgdir, vptr, bss_page, PTE_USER_DATA);
                vptr += PAGE_SIZE;
            }
        }
    }
    

    // all file related stuff done now
    inodes.unlock(inode);
    inodes.put(&ctx, inode);
    bcache.end_op(&ctx);
    debugk("execve[%d], done loading files\n", thisproc()->pid);

    heap_start = PGROUNDUP(heap_start);
    debugk("execve: heap_start=%llx\n", heap_start);

    // create heap section
    struct section *heap_sec = (struct section *)kalloc(sizeof(struct section));
    heap_sec->begin = heap_start;
    heap_sec->end = heap_start; // empty initially
    heap_sec->flags = ST_HEAP;
    heap_sec->fp = NULL;
    _insert_into_list(&new_pgdir.section_head, &heap_sec->stnode);

    // create stack section
    struct section *stack_sec =
            (struct section *)kalloc(sizeof(struct section));
    stack_sec->begin = USER_STACK_TOP - STACK_PAGES * PAGE_SIZE;
    stack_sec->end = USER_STACK_TOP;
    stack_sec->flags = ST_STACK;
    stack_sec->fp = NULL;
    _insert_into_list(&new_pgdir.section_head, &stack_sec->stnode);

    for (u64 va = stack_sec->begin; va < stack_sec->end; va += PAGE_SIZE) {
        void *page = kalloc_page();
        if (page == NULL) {
            free_sections(&new_pgdir);
            free_pgdir(&new_pgdir);
            return -1;
        }
        memset(page, 0, PAGE_SIZE);
        vmmap(&new_pgdir, va, page, PTE_USER_DATA);
    }
    debugk("execve[%d], done setting up segments\n", thisproc()->pid);

    u64 sp = USER_STACK_TOP;
    int argc = 0;
    if (argv != NULL) {
        while (argv[argc] != NULL) {
            argc++;
        }
    }

    int envc = 0;
    if (envp != NULL) {
        while (envp[envc] != NULL) {
            envc++;
        }
    }
    u64 argv_strs[argc];
    u64 envp_strs[envc];

    // copy argv strings
    for (int i = argc - 1; i >= 0; i--) {
        usize len = user_strlen(argv[i], 256);
        if (len == 0) {
            free_sections(&new_pgdir);
            free_pgdir(&new_pgdir);
            return -1;
        }
        sp -= len;
        sp = sp & ~0xF;
        copyout(&new_pgdir, (void *)sp, argv[i], len);
        argv_strs[i] = sp;
    }

    // copy envp strings
    for (int i = envc - 1; i >= 0; i--) {
        usize len = user_strlen(envp[i], 256);
        if (len == 0) {
            free_sections(&new_pgdir);
            free_pgdir(&new_pgdir);
            return -1;
        }
        sp -= len;
        sp = sp & ~0xF;
        copyout(&new_pgdir, (void *)sp, envp[i], len);
        envp_strs[i] = sp;
    }

    sp = sp & ~0xF;

    if ((argc + envc) % 2 == 0) {
        sp -= sizeof(u64);
    }

    // AT_NULL
    sp -= 2 * sizeof(u64);
    u64 auxv[2] = { 0, 0 };
    copyout(&new_pgdir, (void *)sp, auxv, sizeof(auxv));

    // envp
    sp -= (envc + 1) * sizeof(u64);
    u64 *kenvp = kalloc((envc + 1) * sizeof(u64));
    for (int i = 0; i < envc; i++) {
        kenvp[i] = envp_strs[i];
    }
    kenvp[envc] = 0;
    copyout(&new_pgdir, (void *)sp, kenvp, (envc + 1) * sizeof(u64));

    // argv
    sp -= (argc + 1) * sizeof(u64);
    u64 *kargv = kalloc((argc + 1) * sizeof(u64));
    for (int i = 0; i < argc; i++) {
        kargv[i] = argv_strs[i];
    }
    kargv[argc] = 0;
    copyout(&new_pgdir, (void *)sp, kargv, (argc + 1) * sizeof(u64));

    // argc itself
    sp -= 1 * sizeof(u64);
    u64 kargc = argc;
    copyout(&new_pgdir, (void *)sp, &kargc, sizeof(u64));

    kfree(kenvp);
    kfree(kargv);

    sp = sp & ~0xF;

    // update current process
    free_sections(&thisproc()->pgdir);
    free_pgdir(&thisproc()->pgdir);
    thisproc()->pgdir.pt = new_pgdir.pt;
    // Note: lock should already be initialized in the process's pgdir
    
    // Properly transfer the section list by relinking
    // The section_head in new_pgdir points to actual sections
    // We need to make thisproc()->pgdir.section_head the new head
    if (!_empty_list(&new_pgdir.section_head)) {
        // Get first and last sections
        ListNode *first = new_pgdir.section_head.next;
        ListNode *last = new_pgdir.section_head.prev;
        
        // Relink to use thisproc()->pgdir.section_head as the head
        thisproc()->pgdir.section_head.next = first;
        thisproc()->pgdir.section_head.prev = last;
        first->prev = &thisproc()->pgdir.section_head;
        last->next = &thisproc()->pgdir.section_head;
    } else {
        init_list_node(&thisproc()->pgdir.section_head);
    }
    
    attach_pgdir(&thisproc()->pgdir);

    thisproc()->ucontext->sp = sp;
    thisproc()->ucontext->elr = elf_header.e_entry;
    thisproc()->ucontext->spsr = 0;

    for (int i = 0; i < 30; i++) {
        thisproc()->ucontext->x[i] = 0;
    }   

    debugk("execve[%d], done\n", thisproc()->pid);
    return 0;
}
