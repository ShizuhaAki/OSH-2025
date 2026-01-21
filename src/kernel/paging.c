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


void init_sections(ListNode *section_head) {
    init_list_node(section_head);
}

void free_sections(struct pgdir *pd) {
    ListNode *node = pd->section_head.next;
    while (node != &pd->section_head) {
        struct section *sec = container_of(node, struct section, stnode);
        ListNode *next = node->next;
        if (sec->fp != NULL) {
            // Close the file if it's file-backed
            file_close(sec->fp);
        }
        kfree(sec);
        node = next;
    }
    init_list_node(&pd->section_head);
}
u64 sbrk(i64 size) {
    /**
     * (Final) TODO BEGIN 
     * 
     * Increase the heap size of current process by `size`.
     * If `size` is negative, decrease heap size. `size` must
     * be a multiple of PAGE_SIZE.
     * 
     * Return the previous heap_end.
     */

    return 0;
    /* (Final) TODO END */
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
     debugk("ARGH! PAGE FAULT!");
    return -1;
    /* (Final) TODO END */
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

        if (from_sec->fp != NULL) {
            to_sec->fp = file_dup(from_sec->fp);
            to_sec->offset = from_sec->offset;
            to_sec->length = from_sec->length;
        }

        _insert_into_list(to_head, &to_sec->stnode);
    }
}


