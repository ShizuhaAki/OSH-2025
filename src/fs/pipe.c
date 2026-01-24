#include "common/sem.h"
#include "common/spinlock.h"
#include "fs/file.h"
#include <kernel/mem.h>
#include <kernel/sched.h>
#include <fs/pipe.h>
#include <common/string.h>
#include <kernel/printk.h>

void init_pipe(Pipe *pi)
{
    pi->nread = 0;
    pi->nwrite = 0;
    pi->readopen = true;
    pi->writeopen = true;

    init_spinlock(&pi->lock);
    init_sem(&pi->rlock, 0);
    init_sem(&pi->wlock, 0);
}

void init_read_pipe(File *readp, Pipe *pipe)
{
    readp->readable = true;
    readp->writable = false;
    readp->type = FD_PIPE;
    readp->pipe = pipe;
    readp->off = 0;
}

void init_write_pipe(File *writep, Pipe *pipe)
{
    writep->readable = false;
    writep->writable = true;
    writep->type = FD_PIPE;
    writep->pipe = pipe;
    writep->off = 0;
}

int pipe_alloc(File **f0, File **f1)
{
    Pipe *p = NULL;
    *f0 = file_alloc();
    *f1 = file_alloc();
    if (*f0 == NULL || *f1 == NULL) {
        errk("failed to create underlying files\n");
        return -1;
    }
    p = kalloc(sizeof(Pipe));

    if (p == NULL) {
        file_close(*f0);
        file_close(*f1);
        return -1;
    }

    init_pipe(p);
    init_read_pipe(*f0, p);
    init_write_pipe(*f1, p);
    return 0;
}

void pipe_close(Pipe *pi, int writable)
{
    acquire_spinlock(&pi->lock);
    if (writable) {
        pi->writeopen = 0;
        post_sem(&pi->rlock);
    } else {
        pi->readopen = 0;
        post_sem(&pi->wlock);
    }
    if (!pi->readopen && !pi->writeopen) {
        release_spinlock(&pi->lock);
        kfree(pi);
    } else {
        release_spinlock(&pi->lock);
    }
}


int pipe_write(Pipe *pi, u64 addr, int n)
{
    /* (Final) TODO BEGIN */
    acquire_spinlock(&pi->lock);

    if(!pi->writeopen){
        release_spinlock(&pi->lock);
        return -1;
    }

    int count = 0;
    while (count < n) {
        // Already full
        while (pi->nwrite == pi->nread + PIPE_SIZE) {
            post_all_sem(&pi->rlock); // Fix deadlock: notify reader before sleeping
            _lock_sem(&pi->wlock);
            release_spinlock(&pi->lock);
            if (!pi->readopen || !_wait_sem(&pi->wlock, 1)) {
                // Process already killed or read pipe closed
                return -1;
            }
            acquire_spinlock(&pi->lock);
        }

        pi->data[pi->nwrite++ % PIPE_SIZE] = *(char *)(addr + count);
        count++;
    }

    // Wake up reader
    post_all_sem(&pi->rlock);
    release_spinlock(&pi->lock);

    return count;
    /* (Final) TODO END */
}

int pipe_read(Pipe *pi, u64 addr, int n)
{
    acquire_spinlock(&pi->lock);

    if(!pi->readopen){
        release_spinlock(&pi->lock);
        return -1;
    }

    // Wait for pending data
    while (pi->nwrite == pi->nread && pi->writeopen) {
        _lock_sem(&pi->rlock);
        release_spinlock(&pi->lock);
        if (!_wait_sem(&pi->rlock, 1)) {
            errk("pipe is no longer available for read\n");
            return -1;
        }
        acquire_spinlock(&pi->lock);
    }

    int count = 0;
    while (count < n) {
        if (pi->nread == pi->nwrite) {
            break;
        }

        *(char *)(addr + count) = pi->data[pi->nread++ % PIPE_SIZE];
        count++;
    }

    // Wake up reader
    post_all_sem(&pi->wlock);
    release_spinlock(&pi->lock);

    return count;
}