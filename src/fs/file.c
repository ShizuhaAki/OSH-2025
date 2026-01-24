#include "file.h"
#include "fs/cache.h"
#include "fs/pipe.h"
#include "fs/defines.h"
#include "kernel/printk.h"
#include <common/defines.h>
#include <common/spinlock.h>
#include <common/sem.h>
#include <fs/inode.h>
#include <common/string.h>
#include <common/list.h>
#include <kernel/mem.h>

// the global file table.
static struct ftable ftable;
static const BlockCache* cache;

void init_ftable(BlockCache* _cache)
{
    cache = _cache;
    init_spinlock(&ftable.lock);
    memset(ftable.file, 0, sizeof ftable.file);
}

void init_oftable(struct oftable *oftable)
{
    init_spinlock(&oftable->lock);
    memset(oftable->file, 0, sizeof oftable->file);
}

/* Allocate a file structure. */
struct file *file_alloc()
{
    acquire_spinlock(&ftable.lock);
    for (int i = 0; i < NFILE; i++) {
        if (ftable.file[i].ref == 0 && ftable.file[i].type == FD_NONE) {
            ftable.file[i].ref++;
            release_spinlock(&ftable.lock);
            return &ftable.file[i];
        }
    }
    release_spinlock(&ftable.lock);
    return 0;
}

/* Increment ref count for file f. */
struct file *file_dup(struct file *f)
{
    /* (Final) TODO BEGIN */
    acquire_spinlock(&ftable.lock);
    f->ref++;
    release_spinlock(&ftable.lock);
    /* (Final) TODO END */
    return f;
}

/* Close file f. (Decrement ref count, close when reaches 0.) */
void file_close(struct file *f)
{
    acquire_spinlock(&ftable.lock);
    Inode* inode;
    f->ref--;
    if (f->ref > 0) {
        release_spinlock(&ftable.lock);
        return;
    }
    ASSERT(f->ref == 0);
    struct pipe * pipe;
    switch (f->type) {
    case FD_NONE:
        break;

    case FD_PIPE:
        pipe = f->pipe;
        f->type = FD_NONE;
        release_spinlock(&ftable.lock);
        pipe_close(pipe, f->writable);
        return;

    case FD_INODE:
        inode = f->ip;
        release_spinlock(&ftable.lock);
        OpContext ctx;
        cache->begin_op(&ctx);
        inodes.put(&ctx, inode);
        cache->end_op(&ctx);
        acquire_spinlock(&ftable.lock);
        break;
    }
    f->type = FD_NONE;
    release_spinlock(&ftable.lock);
}

/* Get metadata about file f. */
int file_stat(struct file *f, struct stat *st)
{
    if (f->type == FD_INODE) {
        inodes.lock(f->ip);
        stati(f->ip, st);
        inodes.unlock(f->ip);
        return 0;
    }
    return -1;
}

/* Read from file f. */
isize file_read(struct file *f, char *addr, isize n)
{
    if (!f->readable) {
        errk("trying to read an unreadable file");
        return 0;
    }
    switch (f->type) {
    case FD_NONE:
        break;
    
    case FD_PIPE:
        return pipe_read(f->pipe, (u64)addr, n);
        break;
    
    case FD_INODE:
        ASSERT(f->ip != NULL);
        inodes.lock(f->ip);
        usize did_read = inodes.read(f->ip, (u8*)addr, f->off, n);
        f->off += did_read;
        inodes.unlock(f->ip);
        return did_read;
    }
    PANIC();
}

/* Write to file f. */
isize file_write(struct file *f, char *addr, isize n)
{
    if (!f->writable) {
        errk("trying to write an unwriteable file");
        return 0;
    }
    int total_written = 0;
    switch (f->type) {
    case FD_NONE:
        break;
    
    case FD_PIPE:
        return pipe_write(f->pipe, (u64)addr, n);
    
    case FD_INODE:
        ASSERT(f->ip != NULL);
        isize maxbytes = (OP_MAX_NUM_BLOCKS - 1 - 1 - 2) / 2 * BLOCK_SIZE;
        OpContext ctx;
        for (isize i = 0; i < n; ) {
            int should_write = MIN(n - i, maxbytes);
            cache->begin_op(&ctx);
            inodes.lock(f->ip);
            int did_write = inodes.write(&ctx, f->ip, (u8*)addr, f->off, should_write);
            inodes.unlock(f->ip);
            cache->end_op(&ctx);
            i += should_write;
            total_written += should_write;
            f->off += should_write;
            if (did_write != should_write) {
                errk("didn't succeed writing: did %d, should %d\n", did_write, should_write);
                return 0;
            }
        }

        return total_written;
    }
    PANIC();
}