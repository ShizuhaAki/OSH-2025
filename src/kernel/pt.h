#pragma once

#include "common/list.h"
#include "common/spinlock.h"
#include "fs/inode.h"
#include "fs/file.h"
#include <aarch64/mmu.h>

struct pgdir {
    PTEntriesPtr pt;
    SpinLock lock;
    ListNode section_head;
};

void init_pgdir(struct pgdir *pgdir);
WARN_RESULT PTEntriesPtr get_pte(struct pgdir *pgdir, u64 va, bool alloc);
void free_pgdir(struct pgdir *pgdir);
void attach_pgdir(struct pgdir *pgdir);
void vmmap(struct pgdir *pd, u64 va, void *ka, u64 flags);
void copy_pgdir_eager(struct pgdir *src, struct pgdir *dst);
void copy_pgdir_lazy(struct pgdir *src, struct pgdir *dst);
int copyout(struct pgdir *pd, void *va, void *p, usize len);
int vm_load_from_inode(struct pgdir* pd, u64 va, Inode* inode, usize offset, usize size);
int vm_load_from_file (struct pgdir* pd, u64 va, File* f,      usize offset, usize size, u64 flags);
int vm_write_to_file(struct pgdir* pd, u64 va, File* f, usize offset, usize size);
#define PAGE_VALID(x) (x & PTE_VALID)
#define GET_PTEPTR(x) ((PTEntriesPtr)P2K(PTE_ADDRESS(x)))
