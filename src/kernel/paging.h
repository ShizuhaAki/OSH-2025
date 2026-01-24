#pragma once

#include <aarch64/mmu.h>
#include <kernel/proc.h>

#define ST_FILE 1
#define ST_SWAP (1 << 1)
#define ST_RO (1 << 2)
#define ST_HEAP (1 << 3)
#define ST_TEXT (ST_FILE | ST_RO)
#define ST_DATA ST_FILE
#define ST_BSS ST_FILE

// stack related
#define USER_STACK_TOP  0x00007ffffffff000UL
#define MMAP_BASE       0x0000400000000000UL
#define STACK_PAGES     4
#define ST_STACK        (1 << 4)
#define ST_MMAP_PRIVATE         (1 << 5)
#define ST_MMAP_SHARED         (1 << 6)
#define ST_MMAP  (ST_MMAP_PRIVATE | ST_MMAP_SHARED)
struct section {
    u64 flags;
    u64 begin;
    u64 end;
    ListNode stnode;

    /* The following fields are for the file-backed sections. */

    struct file *fp;
    u64 offset; // Offset in file
    u64 length; // Length of mapped content in file
    u64 prot; // mmap protection
};

int pgfault_handler(u64 iss);
void init_sections(ListNode *section_head);
void free_sections(struct pgdir *pd);
void copy_sections(ListNode *from_head, ListNode *to_head);
u64 sbrk(i64 size);
