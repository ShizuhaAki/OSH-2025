//
// File-system system calls implementation.
// Mostly argument checking, since we don't trust
// user code, and calls into file.c and fs.c.
//

#include "common/list.h"
#include "fs/cache.h"
#include "fs/defines.h"
#include <kernel/paging.h>
#include "limits.h"
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/sysmacros.h>
#include <sys/mman.h>
#include <stddef.h>

#include "syscall.h"
#include <aarch64/intrinsic.h>
#include <aarch64/mmu.h>
#include <common/defines.h>
#include <common/spinlock.h>
#include <common/string.h>
#include <fs/file.h>
#include <fs/fs.h>
#include <fs/inode.h>
#include <fs/pipe.h>
#include <kernel/mem.h>
#include <kernel/pt.h>

#include <kernel/printk.h>
#include <kernel/proc.h>
#include <kernel/sched.h>

struct iovec {
    void *iov_base; /* Starting address. */
    usize iov_len; /* Number of bytes to transfer. */
};

/** 
 * Get the file object by fd. Return null if the fd is invalid.
 */
static struct file *fd2file(int fd)
{
    if (fd >= NPROCFILE || fd < 0) {
        return NULL;
    }    
    File* file = thisproc()->oftable.file[fd];
    if (file == NULL || file->type == FD_NONE) {
        return NULL;
    }
    return file;
}

/*
 * Allocate a file descriptor for the given file.
 * Takes over file reference from caller on success.
 */
int fdalloc(struct file *f)
{
    acquire_spinlock(&thisproc()->oftable.lock);
    for (usize i = 0; i < NPROCFILE; i++) {
        if (thisproc()->oftable.file[i] == NULL) {
            thisproc()->oftable.file[i] = f;
            release_spinlock(&thisproc()->oftable.lock);
            return i;
        }
    }
    release_spinlock(&thisproc()->oftable.lock);
    return -1;
}

define_syscall(ioctl, int fd, u64 request)
{
    // 0x5413 is TIOCGWINSZ (I/O Control to Get the WINdow SIZe, a magic request
    // to get the stdin terminal size) in our implementation. Just ignore it.
    ASSERT(request == 0x5413);
    (void)fd;
    return 0;
}

// mmap helpers
static u64 mmap_find_addr(struct pgdir* pd, u64 length) {
    u64 begin = MMAP_BASE;
    u64 end;

    while (true) {
        end = begin + length;
        
        // Check for overflow or reaching stack region
        if (end < begin) {
            infok("mmap_find_addr: overflow detected\n");
            return 0;
        }
        
        bool ok = true;

        foreach (node, &pd->section_head) {
            struct section *sec =
                container_of(node, struct section, stnode);

            if (sec->flags & ST_STACK) {
                if (end > sec->begin) {
                    infok("mmap_find_addr: would overlap with stack\n");
                    return 0;
                }
                continue;
            }

            // only care about sections in mmap area
            if (sec->end <= MMAP_BASE)
                continue;

            // overlap?
            if (begin < sec->end && end > sec->begin) {
                infok("mmap_find_addr: overlap detected, moving begin from %llx to %llx\n", begin, PGROUNDUP(sec->end));
                begin = PGROUNDUP(sec->end);
                ok = false;
                break;
            }
        }

        if (ok) {
            infok("mmap_find_addr: found address %llx\n", begin);
            return begin;
        }
    }
}

define_syscall(mmap, void *addr, int length, int prot, int flags, int fd,
               int offset)
{
    /* (Final) TODO BEGIN */
    infok("mmap called: addr=%p, length=%d, prot=%d, flags=%d, fd=%d, offset=%d\n", addr, length, prot, flags, fd, offset);
    
    File* f = fd2file(fd);
    if (f == NULL) {
        errk("cannot mmap a NULL file\n");
        return -1;
    }

    if ((prot & PROT_WRITE) && flags == MAP_SHARED && !f->writable) {
        errk("permission denied: cannot create shared writable mmap when file itself is not writable\n");
        return -1;
    }

    Proc* p = thisproc();
    acquire_spinlock(&p->pgdir.lock);
    u64 begin, end;
    if (addr == NULL) {
        begin = mmap_find_addr(&p->pgdir, length);
        end = begin + length;
        infok("mmap_find_addr returned begin=%llx\n", begin);
        if (begin == 0) {
            errk("mmap find addr failed\n");
            release_spinlock(&p->pgdir.lock);
            return -1;
        }
    } else {
        begin = (u64) addr;
        end = begin + length;
        foreach (node, &p->pgdir.section_head) {
            struct section* sec = container_of(node, struct section, stnode);
            if (begin < sec->end && end > sec->begin) {
                errk("given address is invalid\n");
                release_spinlock(&p->pgdir.lock);
                return -1;
            }
        }
    }
    
    struct section* mapped_sec = kalloc(sizeof(struct section));
    mapped_sec->begin = begin;
    mapped_sec->end = end;
    mapped_sec->flags = (
        flags == MAP_PRIVATE ?
        ST_MMAP_PRIVATE :
        ST_MMAP_SHARED
    );
    mapped_sec->fp = file_dup(f);
    mapped_sec->offset = offset;
    mapped_sec->length = length;
    mapped_sec->prot   = prot;
    _insert_into_list(&p->pgdir.section_head, &mapped_sec->stnode);
    release_spinlock(&p->pgdir.lock);
    infok("mmap returning begin=%llx\n", begin);
    return begin;
}

define_syscall(munmap, void *addr, size_t length)
{
    Proc* p = thisproc();
    if (addr == NULL || length == 0) {
        return -1;
    }

    u64 begin = (u64)addr;
    if (begin % PAGE_SIZE != 0) {
        return -1;
    }
    u64 len = PGROUNDUP(length);
    u64 end = begin + len;
    if (end < begin) {
        return -1;
    }

    acquire_spinlock(&p->pgdir.lock);

    bool found = false;
    // Use safe iteration to allow list modification during traversal
    // NOTE: DO NOT REPLACE WITH FOREACH!
    for (ListNode *node = p->pgdir.section_head.next, *next; 
         node != &p->pgdir.section_head; 
         node = next) {
        next = node->next; // Save next pointer before potential deletion
        struct section *sec = container_of(node, struct section, stnode);

        if (!(sec->flags & (ST_MMAP_PRIVATE | ST_MMAP_SHARED))) {
            continue;
        }

        if (end <= sec->begin || begin >= sec->end) {
            continue;
        }

        found = true;

        u64 unmap_begin = MAX(begin, sec->begin);
        u64 unmap_end = MIN(end, sec->end);

        if ((sec->flags & ST_MMAP_SHARED) && (sec->prot & PROT_WRITE) && sec->fp != NULL) {
            vm_write_to_file(&p->pgdir, unmap_begin, sec->fp,
                             sec->offset + (unmap_begin - sec->begin),
                             unmap_end - unmap_begin);
        }

        for (u64 va = PGROUNDDOWN(unmap_begin); va < unmap_end; va += PAGE_SIZE) {
            PTEntriesPtr pte = get_pte(&p->pgdir, va, false);
            if (pte != NULL && PAGE_VALID(*pte)) {
                void *page = GET_PTEPTR(*pte);
                kfree_page(page);
                *pte = 0;
            }
        }

        if (unmap_begin == sec->begin && unmap_end == sec->end) {
            _detach_from_list(&sec->stnode);
            if (sec->fp != NULL)
                file_close(sec->fp);
            kfree(sec);
        } else if (unmap_begin == sec->begin) {
            u64 delta = unmap_end - sec->begin;
            sec->begin = unmap_end;
            sec->offset += delta;
            sec->length = sec->end - sec->begin;
        } else if (unmap_end == sec->end) {
            sec->end = unmap_begin;
            sec->length = sec->end - sec->begin;
        } else {
            struct section *right = kalloc(sizeof(struct section));
            right->begin = unmap_end;
            right->end = sec->end;
            right->flags = sec->flags;
            right->fp = sec->fp ? file_dup(sec->fp) : NULL;
            right->offset = sec->offset + (unmap_end - sec->begin);
            right->length = right->end - right->begin;
            right->prot = sec->prot;
            _insert_into_list(&p->pgdir.section_head, &right->stnode);

            sec->end = unmap_begin;
            sec->length = sec->end - sec->begin;
        }

    }
    release_spinlock(&p->pgdir.lock);
    infok("found = %d\n", found);
    return found ? 0 : -1;
}

define_syscall(dup, int fd)
{
    struct file *f = fd2file(fd);
    if (!f)
        return -1;
    fd = fdalloc(f);
    if (fd < 0)
        return -1;
    file_dup(f);
    debugk("dup: duplicated fd, returning new fd=%d\n", fd);
    return fd;
}

define_syscall(read, int fd, char *buffer, int size)
{
    struct file *f = fd2file(fd);
    if (!f || size <= 0 || !user_writeable(buffer, size))
        return -1;
    return file_read(f, buffer, size);
}

define_syscall(write, int fd, char *buffer, int size)
{
    struct file *f = fd2file(fd);
    if (!f || size <= 0 || !user_readable(buffer, size))
        return -1;
    return file_write(f, buffer, size);
}

define_syscall(writev, int fd, struct iovec *iov, int iovcnt)
{
    struct file *f = fd2file(fd);
    struct iovec *p;
    if (!f || iovcnt <= 0 || !user_readable(iov, sizeof(struct iovec) * iovcnt))
        return -1;
    usize tot = 0;
    for (p = iov; p < iov + iovcnt; p++) {
        if (!user_readable(p->iov_base, p->iov_len))
            return -1;
        tot += file_write(f, p->iov_base, p->iov_len);
    }
    return tot;
}

define_syscall(close, int fd)
{
    File* fh = fd2file(fd);
    if (fh == NULL) return -1;
    thisproc()->oftable.file[fd] = 0;
    file_close(fh);
    return 0;
}

define_syscall(fstat, int fd, struct stat *st)
{
    struct file *f = fd2file(fd);
    if (!f || !user_writeable(st, sizeof(*st)))
        return -1;
    return file_stat(f, st);
}

define_syscall(newfstatat, int dirfd, const char *path, struct stat *st,
               int flags)
{
    if (!user_strlen(path, 256) || !user_writeable(st, sizeof(*st)))
        return -1;
    if (dirfd != AT_FDCWD) {
        debugk("sys_fstatat: dirfd unimplemented\n");
        return -1;
    }
    if (flags != 0) {
        debugk("sys_fstatat: flags unimplemented\n");
        return -1;
    }

    Inode *ip;
    OpContext ctx;
    bcache.begin_op(&ctx);
    if ((ip = namei(path, &ctx)) == 0) {
        bcache.end_op(&ctx);
        return -1;
    }
    inodes.lock(ip);
    stati(ip, st);
    inodes.unlock(ip);
    inodes.put(&ctx, ip);
    bcache.end_op(&ctx);

    return 0;
}

static int isdirempty(Inode *dp)
{
    usize off;
    DirEntry de;

    for (off = 2 * sizeof(de); off < dp->entry.num_bytes; off += sizeof(de)) {
        if (inodes.read(dp, (u8 *)&de, off, sizeof(de)) != sizeof(de))
            PANIC();
        if (de.inode_no != 0)
            return 0;
    }
    return 1;
}

define_syscall(unlinkat, int fd, const char *path, int flag)
{
    ASSERT(fd == AT_FDCWD && flag == 0);
    Inode *ip, *dp;
    DirEntry de;
    char name[FILE_NAME_MAX_LENGTH];
    usize off;
    if (!user_strlen(path, 256))
        return -1;
    OpContext ctx;
    bcache.begin_op(&ctx);
    if ((dp = nameiparent(path, name, &ctx)) == 0) {
        bcache.end_op(&ctx);
        return -1;
    }

    inodes.lock(dp);

    // Cannot unlink "." or "..".
    if (strncmp(name, ".", FILE_NAME_MAX_LENGTH) == 0 ||
        strncmp(name, "..", FILE_NAME_MAX_LENGTH) == 0)
        goto bad;

    usize inumber = inodes.lookup(dp, name, &off);
    if (inumber == 0)
        goto bad;
    ip = inodes.get(inumber);
    inodes.lock(ip);

    if (ip->entry.num_links < 1)
        PANIC();
    if (ip->entry.type == INODE_DIRECTORY && !isdirempty(ip)) {
        inodes.unlock(ip);
        inodes.put(&ctx, ip);
        goto bad;
    }

    memset(&de, 0, sizeof(de));
    if (inodes.write(&ctx, dp, (u8 *)&de, off * sizeof(DirEntry), sizeof(de)) != sizeof(de))
        PANIC();
    if (ip->entry.type == INODE_DIRECTORY) {
        dp->entry.num_links--;
        inodes.sync(&ctx, dp, true);
    }
    inodes.unlock(dp);
    inodes.put(&ctx, dp);
    ip->entry.num_links--;
    inodes.sync(&ctx, ip, true);
    inodes.unlock(ip);
    inodes.put(&ctx, ip);
    bcache.end_op(&ctx);
    return 0;

bad:
    inodes.unlock(dp);
    inodes.put(&ctx, dp);
    bcache.end_op(&ctx);
    return -1;
}

/**
    @brief create an inode at `path` with `type`.

    If the inode exists, just return it.

    If `type` is directory, you should also create "." and ".." entries and link
   them with the new inode.

    @note BE careful of handling error! You should clean up ALL the resources
   you allocated and free ALL acquired locks when error occurs. e.g. if you
   allocate a new inode "/my/dir", but failed to create ".", you should free the
   inode "/my/dir" before return.

    @note DOES NOT enter its own ctx, DOES lock its own inode

    @see `nameiparent` will find the parent directory of `path`.

    @return Inode* the created inode, or NULL if failed.
 */
Inode *create(const char *path, short type, short major, short minor,
              OpContext *ctx)
{
    Inode *cur, *fa;
    char name[FILE_NAME_MAX_LENGTH];
    fa = nameiparent(path, name, ctx);
    if (fa == NULL) {
        return NULL;
    }
    inodes.lock(fa);
    usize curno = inodes.lookup(fa, name, NULL);
    if (curno != 0) {
        // case 1: inode exists, just return it
        inodes.put(ctx, fa);
        inodes.unlock(fa);
        cur = inodes.get(curno);
        inodes.lock(cur);
        // we still need to check whether the type is valid
        if (type == cur->entry.type) {
            return cur;
        }
        inodes.unlock(cur);
        inodes.put(ctx, cur);
        return NULL;
    } else {
        curno = inodes.alloc(ctx, type);
        if (curno == 0) {
            errk("failed to allocate inode");
            inodes.unlock(fa);
            inodes.put(ctx, fa);
            return NULL;
        }
        cur = inodes.get(curno);
        inodes.lock(cur);
        cur->entry.type = type;
        cur->entry.major = major;
        cur->entry.minor = minor;
        cur->entry.num_links = 1;
        inodes.sync(ctx, cur, true);

        if (type == INODE_DIRECTORY) {
            // create `.` and `..`
            if (inodes.insert(ctx, cur, ".", cur->inode_no) < 0 || inodes.insert(ctx, cur, "..", fa->inode_no) < 0) {
                errk("cannot create . or ..");
                inodes.unlock(fa);
                inodes.put(ctx, fa);
                inodes.unlock(cur);
                // we need to `clear` cur because we won't allocate anything meaningful
                // if . and .. are not constructible
                inodes.clear(ctx, cur);
                inodes.put(ctx, cur);
                return NULL;
            }
            fa->entry.num_links++;
            inodes.sync(ctx, fa, true);
        }

        if (inodes.insert(ctx, fa, name, cur->inode_no) < 0) {
            inodes.unlock(fa);
            inodes.put(ctx, fa);
            inodes.clear(ctx, cur);
            inodes.unlock(cur);
            inodes.put(ctx, cur);
            return NULL;
        }
        inodes.unlock(fa);
        inodes.put(ctx, fa);
        return cur;
    }
}

define_syscall(openat, int dirfd, const char *path, int omode)
{
    int fd;
    struct file *f;
    Inode *ip;

    debugk("openat: path='%s', omode=0x%x\n", path, omode);

    if (!user_strlen(path, 256))
        return -1;

    if (dirfd != AT_FDCWD) {
        debugk("sys_openat: dirfd unimplemented\n");
        return -1;
    }

    OpContext ctx;
    bcache.begin_op(&ctx);
    debugk("openat: begin_op done\n");
    
    if (omode & O_CREAT) {
        // FIXME: Support acl mode.
        ip = create(path, INODE_REGULAR, 0, 0, &ctx);
        if (ip == 0) {
            bcache.end_op(&ctx);
            return -1;
        }
    } else {
        debugk("openat: calling namei\n");
        if ((ip = namei(path, &ctx)) == 0) {
            bcache.end_op(&ctx);
            debugk("openat: namei failed\n");
            return -1;
        }
        debugk("openat: namei succeeded, locking inode\n");
        inodes.lock(ip);
        debugk("openat: inode locked, type=%d\n", ip->entry.type);
    }

    if ((f = file_alloc()) == 0 || (fd = fdalloc(f)) < 0) {
        if (f)
            file_close(f);
        inodes.unlock(ip);
        inodes.put(&ctx, ip);
        bcache.end_op(&ctx);
        return -1;
    }
    debugk("openat: allocated file and fd=%d\n", fd);
    
    inodes.unlock(ip);
    bcache.end_op(&ctx);
    debugk("openat: end_op done\n");

    f->type = FD_INODE;
    f->ip = ip;
    f->off = 0;
    f->readable = !(omode & O_WRONLY);
    f->writable = (omode & O_WRONLY) || (omode & O_RDWR);
    
    debugk("openat: returning fd=%d\n", fd);
    return fd;
}
define_syscall(mkdirat, int dirfd, const char *path, int mode)
{
    Inode *ip;
    if (!user_strlen(path, 256))
        return -1;
    if (dirfd != AT_FDCWD) {
        debugk("sys_mkdirat: dirfd unimplemented\n");
        return -1;
    }
    if (mode != 0) {
        debugk("sys_mkdirat: mode unimplemented\n");
        return -1;
    }
    OpContext ctx;
    bcache.begin_op(&ctx);
    if ((ip = create(path, INODE_DIRECTORY, 0, 0, &ctx)) == 0) {
        bcache.end_op(&ctx);
        return -1;
    }
    inodes.unlock(ip);
    inodes.put(&ctx, ip);
    bcache.end_op(&ctx);
    return 0;
}

define_syscall(mknodat, int dirfd, const char *path, mode_t mode, dev_t dev)
{
    Inode *ip;
    if (!user_strlen(path, 256))
        return -1;
    if (dirfd != AT_FDCWD) {
        debugk("sys_mknodat: dirfd unimplemented\n");
        return -1;
    }

    unsigned int ma = major(dev);
    unsigned int mi = minor(dev);
    debugk("mknodat: path '%s', major:minor %u:%u\n", path, ma, mi);
    OpContext ctx;
    bcache.begin_op(&ctx);
    if ((ip = create(path, INODE_DEVICE, (short)ma, (short)mi, &ctx)) == 0) {
        bcache.end_op(&ctx);
        return -1;
    }
    inodes.unlock(ip);
    inodes.put(&ctx, ip);
    bcache.end_op(&ctx);

    debugk("mknodat succeeded, returning\n");
    return 0;
}

define_syscall(chdir, const char *path)
{
    OpContext ctx;
    bcache.begin_op(&ctx);
    Inode* cur = namei(path, &ctx);
    if (cur == NULL) {
        bcache.end_op(&ctx);
        return -1;
    }
    inodes.lock(cur);
    InodeType type = cur->entry.type;

    if (type != INODE_DIRECTORY) {
        inodes.put(&ctx, cur);
        inodes.unlock(cur);
        bcache.end_op(&ctx);
        return -1;
    }

    Proc *p = thisproc();
    Inode *old = p->cwd;
    p->cwd = inodes.share(cur);
    inodes.unlock(cur);
    inodes.put(&ctx, cur);
    if (old != NULL) {
        inodes.put(&ctx, old);
    }
    bcache.end_op(&ctx);
    return 0;
}

define_syscall(pipe2, int pipefd[2], int flags)
{
    File *rf, *wf;
    int fd0, fd1;
    infok("entering pipe2 syscall\n");

    /* (Final) TODO BEGIN */
    // Check if the user buffer is writable
    if (!user_writeable((char *)pipefd, sizeof(int) * 2))
        return -1;

    // Allocate the pipe and two file objects
    if (pipe_alloc(&rf, &wf) < 0)
        return -1;

    // Allocate file descriptors for the read and write ends
    fd0 = fdalloc(rf);
    if (fd0 < 0) {
        file_close(rf);
        file_close(wf);
        return -1;
    }

    fd1 = fdalloc(wf);
    if (fd1 < 0) {
        // Remove the previously allocated fd
        thisproc()->oftable.file[fd0] = NULL;
        file_close(rf);
        file_close(wf);
        return -1;
    }

    // Copy the file descriptors to user space
    pipefd[0] = fd0;
    pipefd[1] = fd1;
    infok("pipefd: %d, %d\n", fd0, fd1);
    (void)flags;

    return 0;
    /* (Final) TODO END */
}