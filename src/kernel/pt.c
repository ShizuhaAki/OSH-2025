#include "common/list.h"
#include <aarch64/intrinsic.h>
#include <common/string.h>
#include <kernel/mem.h>
#include <kernel/pt.h>
#include <kernel/printk.h>

// helper macros
#define PAGE_VALID(x) (x & PTE_VALID)
#define GET_PTEPTR(x) ((PTEntriesPtr)P2K(PTE_ADDRESS(x)))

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
        void *old_page = (void *)P2K(PTE_ADDRESS(*pte));
        kfree_page(old_page);
    }

    *pte = K2P(ka) | flags;

    // Flush TLB to ensure CPU sees the new mapping
    arch_tlbi_vmalle1is();
}

void copy_pgdir_eager(struct pgdir *src, struct pgdir *dst)
{
    if (src->pt == NULL) {
        return;
    }
    foreach (node, &src->section_head) {
        
    }
}

/*
 * Copy len bytes from p to user address va in page table pgdir.
 * Allocate physical pages if required.
 * Useful when pgdir is not the current page table.
 */
int copyout(struct pgdir *pd, void *va, void *p, usize len)
{
    /* (Final) TODO BEGIN */

    /* (Final) TODO END */
}