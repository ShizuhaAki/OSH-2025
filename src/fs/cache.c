#include "common/defines.h"
#include "common/list.h"
#include "common/rc.h"
#include "common/sem.h"
#include "common/spinlock.h"
#include "fs/defines.h"
#include <common/bitmap.h>
#include <common/string.h>
#include <fs/cache.h>
#include <kernel/mem.h>
#include <kernel/printk.h>
#include <kernel/proc.h>

/**
    @brief the private reference to the super block.

    @note we need these two variables because we allow the caller to
            specify the block device and super block to use.
            Correspondingly, you should NEVER use global instance of
            them, e.g. `get_super_block`, `block_device`

    @see init_bcache
 */
static const SuperBlock *sblock;

/**
    @brief the reference to the underlying block device.
 */
static const BlockDevice *device;

/**
    @brief global lock for block cache.

    Use it to protect anything you need.

    e.g. the list of allocated blocks, etc.
 */
static SpinLock lock;

/**
    @brief the list of all allocated in-memory block.

    We use a linked list to manage all allocated cached blocks.

    You can implement your own data structure if you like better performance.

    @see Block
 */
static ListNode head;

static LogHeader header; // in-memory copy of log header block.

static RefCount cnt_blocks;

/**
    @brief a struct to maintain other logging states.
    
    You may wonder where we store some states, e.g.
    
    * how many atomic operations are running?
    * are we checkpointing?
    * how to notify `end_op` that a checkpoint is done?

    Put them here!

    @see cache_begin_op, cache_end_op, cache_sync
 */
struct {
    /* your fields here */
    SpinLock lock;
    bool checkpointing;
    usize num_pending;

    Semaphore begin_sem; // to block begin_op during checkpointing
    Semaphore end_sem; // to notify end_op checkpoint is done
} log;

static Semaphore evict_sem;

// read the content from disk.
static INLINE void device_read(Block *block)
{
    device->read(block->block_no, block->data);
}

// write the content back to disk.
static INLINE void device_write(Block *block)
{
    device->write(block->block_no, block->data);
}

// read log header from disk.
static INLINE void read_header()
{
    device->read(sblock->log_start, (u8 *)&header);
}

// write log header back to disk.
static INLINE void write_header()
{
    device->write(sblock->log_start, (u8 *)&header);
}

// initialize a block struct.
static void init_block(Block *block)
{
    block->block_no = 0;
    init_list_node(&block->node);
    block->acquired = false;
    block->pinned = false;

    init_sleeplock(&block->lock);
    block->valid = false;
    memset(block->data, 0, sizeof(block->data));
}

// see `cache.h`.
static usize get_num_cached_blocks()
{
    return cnt_blocks.count;
}

static Block *find_block(usize block_no)
{
    for (ListNode *node = head.next; node != &head; node = node->next) {
        Block *cur_block = container_of(node, Block, node);
        if (cur_block->block_no == block_no) {
            return cur_block;
        }
    }
    return NULL;
}

static Block *find_evictable_block(void)
{
    for (ListNode *node = head.next; node != &head; node = node->next) {
        Block *cur_block = container_of(node, Block, node);
        if (cur_block->pin_count == 0 && !cur_block->pinned) {
            return cur_block;
        }
    }
    return NULL;
}

static void cache_evict(void)
{
    Block *victim = find_evictable_block();
    IF_SET (victim) {
        _detach_from_list(&victim->node);
        decrement_rc(&cnt_blocks);
        kfree(victim);
    }
}

// see `cache.h`.
static Block *cache_acquire(usize block_no)
{
    acquire_spinlock(&lock);
    Block *block = find_block(block_no);
    IF_UNSET(block)
    {
        if (get_num_cached_blocks() >= EVICTION_THRESHOLD) {
            // evict!!
            cache_evict();
        }

        block = (Block *)kalloc(sizeof(Block));
        IF_UNSET(block)
        {
            return NULL;
        }
        init_block(block);
        block->block_no = block_no;
        device_read(block);
        block->valid = true;
        block->acquired = true;
        block->pin_count = 0;
        increment_rc(&cnt_blocks);
        _insert_into_list(&head, &block->node);
    }


    block->pin_count++;
    release_spinlock(&lock);

    // ensure caller holds block lock after acquiring
    if (!acquire_sleeplock(&block->lock)) {
        return NULL;
    }
    block->acquired = true;
    return block;
}

// see `cache.h`.
static void cache_release(Block *block)
{
    release_sleeplock(&block->lock);
    acquire_spinlock(&lock);
    block->acquired = false;
    block->pin_count--;
    if (block->pin_count == 0 && !block->pinned) {
        // evictable now
        post_all_sem(&evict_sem);
    }
    release_spinlock(&lock);
}

// see `cache.h`.
static void cache_sync(OpContext *ctx, Block *block)
{
    if (ctx == NULL) {
        device_write(block);
        return;
    }
    acquire_spinlock(&log.lock);
    block->pinned = 1;
    for (usize i = 0; i < header.num_blocks; i++) {
        if (header.block_no[i] == block->block_no) {
            release_spinlock(&log.lock);
            return;
        }
    }
    // new block: now must check rm
    if (ctx->rm == 0) {
        release_spinlock(&log.lock);
        PANIC();     // overflow
    }

    // check log capacity
    if (header.num_blocks == LOG_MAX_SIZE) {
        release_spinlock(&log.lock);
        PANIC();     // log full
    }
    header.block_no[header.num_blocks++] = block->block_no;
    block->pinned = 1;
    ctx->rm--;
    release_spinlock(&log.lock);
}

static void commit_data()
{
    for (usize i = 0; i < header.num_blocks; i++) {
        usize log_no  = sblock->log_start + 1 + i;
        usize home_no = header.block_no[i];

        Block temp;
        Block temp2;

        init_block(&temp);
        init_block(&temp2);

        temp.block_no = log_no;
        device_read(&temp);

        temp2.block_no = home_no;
        memcpy(temp2.data, temp.data, BLOCK_SIZE);
        device_write(&temp2);
    }
    header.num_blocks = 0;
    memset(header.block_no, 0, sizeof(header.block_no));
    write_header();
}

// see `cache.h`.
void init_bcache(const SuperBlock *_sblock, const BlockDevice *_device)
{
    sblock = _sblock;
    device = _device;

    init_spinlock(&lock);
    init_list_node(&head);
    init_rc(&cnt_blocks);
    init_sem(&evict_sem, 0);

    init_spinlock(&log.lock);
    log.checkpointing = false;
    log.num_pending = 0;
    init_sem(&log.begin_sem, 0);
    init_sem(&log.end_sem, 0);

    read_header();
    commit_data();
}

// see `cache.h`.
static void cache_begin_op(OpContext *ctx)
{
    ASSERT(ctx);
    acquire_spinlock(&log.lock);
    while (log.checkpointing ||
           (header.num_blocks + (log.num_pending * OP_MAX_NUM_BLOCKS)) >
                   LOG_MAX_SIZE) {
        release_spinlock(&log.lock);
        if (!wait_sem(&log.begin_sem)) {
            PANIC();
        }
        acquire_spinlock(&log.lock);
    }
    log.num_pending++;
    ctx->rm = OP_MAX_NUM_BLOCKS;
    release_spinlock(&log.lock);
}



// see `cache.h`.
static void cache_end_op(OpContext *ctx)
{
    acquire_spinlock(&log.lock);
    log.num_pending--;
    bool need_checkpoint =
        (log.num_pending == 0) || (header.num_blocks == LOG_MAX_SIZE);
    if (!need_checkpoint) {
        post_all_sem(&log.begin_sem);
        release_spinlock(&log.lock);
        return;
    }

    log.checkpointing = true;
    release_spinlock(&log.lock);

    // 1. Write dirty blocks to log area
    for (usize i = 0; i < header.num_blocks; i++) {
        usize home_no = header.block_no[i];
        usize log_no  = sblock->log_start + i + 1;

        Block *b = cache_acquire(home_no);
        Block temp;
        init_block(&temp);

        temp.block_no = log_no;
        memcpy(temp.data, b->data, BLOCK_SIZE);
        device_write(&temp);

        cache_release(b);
    }

    // 2. Write header (committed)
    write_header();

    // 3. Install to home blocks
    commit_data();

    // 4. Clear header
    header.num_blocks = 0;
    memset(header.block_no, 0, sizeof(header.block_no));
    write_header();

    acquire_spinlock(&log.lock);
    log.checkpointing = false;
    post_all_sem(&log.begin_sem);
    release_spinlock(&log.lock);
}

// see `cache.h`.
static usize cache_alloc(OpContext *ctx)
{
    ASSERT(ctx);
    usize tot_size = sblock->num_blocks;
    usize allocated = -1;

    for (usize block_no = 0; block_no < tot_size; block_no++) {
        usize bitmap_block_no =
                sblock->bitmap_start + block_no / ((BLOCK_SIZE * 8));
        usize bit_index = block_no % ((BLOCK_SIZE * 8));

        Block *bm = cache_acquire(bitmap_block_no);
        if (!bitmap_get((BitmapCell *)bm->data, bit_index)) {
            bitmap_set((BitmapCell *)bm->data, bit_index);
            cache_sync(ctx, bm);
            cache_release(bm);

            allocated = block_no;
            break;
        }
        cache_release(bm);
    }

    ASSERT(allocated != (usize)-1);
    Block *b = cache_acquire(allocated);
    memset(b->data, 0, BLOCK_SIZE);
    cache_sync(ctx, b);
    cache_release(b);
    return allocated;
}

// see `cache.h`.
static void cache_free(OpContext *ctx, usize block_no)
{
    ASSERT(ctx != NULL);

    usize bitmap_block_no =
            sblock->bitmap_start + block_no / ((BLOCK_SIZE * 8));
    usize bit_index = block_no % ((BLOCK_SIZE * 8));

    Block *bm = cache_acquire(bitmap_block_no);

    // No panic if already free — assignment permits this.
    bitmap_clear((BitmapCell *)bm->data, bit_index);

    cache_sync(ctx, bm);

    cache_release(bm);
}

BlockCache bcache = {
    .get_num_cached_blocks = get_num_cached_blocks,
    .acquire = cache_acquire,
    .release = cache_release,
    .begin_op = cache_begin_op,
    .sync = cache_sync,
    .end_op = cache_end_op,
    .alloc = cache_alloc,
    .free = cache_free,
};