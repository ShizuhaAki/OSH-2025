#include "common/defines.h"
#include <aarch64/mmu.h>
#include <common/rc.h>
#include <common/spinlock.h>
#include <driver/memlayout.h>
#include <kernel/mem.h>
#include <common/list.h>
#include <common/string.h>
#include <kernel/printk.h>

RefCount kalloc_page_cnt;
SpinLock mem_lock;
extern char end[];
int page_cnt = 0;
void *zero_page;
QueueNode *pages;

/* --- COW ADDITIONS START --- */
#define MAX_PHY_PAGES (PHYSTOP / PAGE_SIZE) // Approx size based on physical memory top
u8 ref_counts[MAX_PHY_PAGES];               // Reference count array
SpinLock ref_lock;                          // Lock for ref_counts

// Helper to convert Kernel Address to Physical Page Index
static inline u64 kaddr_to_idx(void *ptr) {
    return K2P((u64)ptr) / PAGE_SIZE;
}
/* --- COW ADDITIONS END --- */

typedef struct PageHeader {
    ListNode link;
    u16 tot_blocks;
    u16 free_blocks;
    u16 class;
    void *free_head;
} PageHeader;
#define MAX_CLASSES 17
static const usize class_sizes[MAX_CLASSES] = { 8,   16,  24,   32,   48,  64,
                                                96,  128, 160,  192,  256, 384,
                                                512, 768, 1024, 1536, 2048 };

static ListNode *class_pages_with_free[MAX_CLASSES];
static SpinLock class_locks[MAX_CLASSES];

void kinit()
{
    init_rc(&kalloc_page_cnt);
    init_spinlock(&mem_lock);
    init_spinlock(&ref_lock); // Init ref lock

    // Initialize ref counts to 0
    memset(ref_counts, 0, sizeof(ref_counts));

    u64 base_page = PAGE_BASE((u64)(&end)) + 2 * PAGE_SIZE;
    for (u64 p = base_page; p < P2K(PHYSTOP); p += PAGE_SIZE) {
        add_to_queue(&pages, (QueueNode *)p);
        page_cnt++;
    }
    zero_page = (void *)(base_page - PAGE_SIZE); /* != nil */
    memset(zero_page, 0, PAGE_SIZE);
    
    // Mark zero_page as having 1 reference so it is never accidentally freed
    ref_counts[kaddr_to_idx(zero_page)] = 1;

    for (int i = 0; i < MAX_CLASSES; ++i) {
        init_spinlock(&class_locks[i]);
        class_pages_with_free[i] = NULL;
    }
}

void *kalloc_page()
{
    acquire_spinlock(&mem_lock);
    QueueNode *queue_top = fetch_from_queue(&pages);
    if (queue_top == NULL) {
        release_spinlock(&mem_lock);
        debugk("kalloc_page: fail to alloc new page");
        return NULL;
    }
    void *p = (void *)queue_top;
    release_spinlock(&mem_lock);
    
    // COW: Set ref count to 1
    acquire_spinlock(&ref_lock);
    ref_counts[kaddr_to_idx(p)] = 1;
    release_spinlock(&ref_lock);

    memset(p, 0, PAGE_SIZE);
    increment_rc(&kalloc_page_cnt);
    return p;
}

// COW: Helper to manually increment ref count (used in fork)
void share_page(void *p) {
    if (p == NULL) return;
    acquire_spinlock(&ref_lock);
    ref_counts[kaddr_to_idx(p)]++;
    release_spinlock(&ref_lock);
}

void kfree_page(void *p)
{
    if (p == NULL) {
        return;
    }

    // COW: Decrement ref count; only free if it hits 0
    acquire_spinlock(&ref_lock);
    u64 idx = kaddr_to_idx(p);
    
    if (ref_counts[idx] > 0) 
        ref_counts[idx]--;

    if (ref_counts[idx] > 0) {
        // Page is still shared, don't free physical memory
        release_spinlock(&ref_lock);
        return;
    }
    release_spinlock(&ref_lock);

    acquire_spinlock(&mem_lock);
    add_to_queue(&pages, (QueueNode *)p);
    release_spinlock(&mem_lock);
    decrement_rc(&kalloc_page_cnt);
    return;
}

static inline int get_size_class(usize n)
{
    // round up to 8-byte units
    n = (n + 7) & ~7ULL;
    for (int i = 0; i < MAX_CLASSES; i++) {
        if (n <= class_sizes[i]) {
            return i;
        }
    }
    return -1; // too big: fallback to full-page allocation
}

void *kalloc(unsigned long long size)
{
    int cls = get_size_class((usize)size);
    if (cls < 0)
        return kalloc_page(); // out of scope for Lab 1, but safe

    acquire_spinlock(&class_locks[cls]);
    ListNode *head = class_pages_with_free[cls];

    if (head) {
        PageHeader *ph = container_of(head, PageHeader, link);
        void *blk = ph->free_head;
        ph->free_head = *(void **)blk;
        ph->free_blocks--;

        if (ph->free_blocks == 0)
            class_pages_with_free[cls] = _detach_from_list(&ph->link);

        release_spinlock(&class_locks[cls]);
        return blk;
    }
    release_spinlock(&class_locks[cls]);

    void *pg = kalloc_page();
    if (!pg)
        return NULL;

    PageHeader *ph = (PageHeader *)pg;
    ph->class = cls;
    ph->free_head = NULL;

    const usize hsz = (sizeof(PageHeader) + 7) & ~7ULL;
    const usize bsz = class_sizes[cls];
    const usize avail = PAGE_SIZE - hsz;
    const int nblk = (int)(avail / bsz);

    ph->tot_blocks = (u16)nblk;
    ph->free_blocks = (u16)nblk;

    char *cur = (char *)pg + hsz;
    for (int i = 0; i < nblk; ++i) {
        *(void **)cur = ph->free_head;
        ph->free_head = cur;
        cur += bsz;
    }

    // Allocate one block from this page, then publish the page if still has free
    void *blk = ph->free_head;
    ph->free_head = *(void **)blk;
    ph->free_blocks--;

    acquire_spinlock(&class_locks[cls]);
    if (ph->free_blocks > 0) // page still has free slots: put it on the list
        class_pages_with_free[cls] =
                _insert_into_list(class_pages_with_free[cls], &ph->link);
    release_spinlock(&class_locks[cls]);

    return blk;
}

void kfree(void *ptr)
{
    if (!ptr)
        return;

    // owner page is the page base
    PageHeader *ph = (PageHeader *)PAGE_BASE((u64)ptr);
    int cls = ph->class;

    acquire_spinlock(&class_locks[cls]);

    bool was_full = (ph->free_blocks == 0);

    // push block back to page's in-page free stack
    *(void **)ptr = ph->free_head;
    ph->free_head = ptr;
    ph->free_blocks++;

    if (ph->free_blocks == ph->tot_blocks) {
        if (was_full == false) {
            class_pages_with_free[cls] = _detach_from_list(&ph->link);
        }
        release_spinlock(&class_locks[cls]);
        kfree_page((void *)ph);
        return;
    }

    // page has some free slots but is not empty: if it was full, (re)publish it
    if (was_full)
        class_pages_with_free[cls] =
                _insert_into_list(class_pages_with_free[cls], &ph->link);

    release_spinlock(&class_locks[cls]);
}

void* get_zero_page() {
    // COW: Often useful to return the shared zero page
    return zero_page;
}

u64 left_page_cnt()
{
    acquire_spinlock(&mem_lock);
    u64 count = 0;
    QueueNode *current = pages;
    while (current != NULL) {
        count++;
        current = current->next;
    }
    release_spinlock(&mem_lock);
    return count;
}