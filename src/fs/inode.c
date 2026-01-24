#include "common/defines.h"
#include "common/list.h"
#include "common/rc.h"
#include "common/sem.h"
#include "common/spinlock.h"
#include "fs/defines.h"
#include "kernel/console.h"
#include "kernel/sched.h"
#include <common/string.h>
#include <fs/inode.h>
#include <kernel/mem.h>
#include <kernel/printk.h>
#include <sys/stat.h>

/**
    @brief the private reference to the super block.

    @note we need these two variables because we allow the caller to
            specify the block cache and super block to use.
            Correspondingly, you should NEVER use global instance of
            them.

    @see init_inodes
 */
static const SuperBlock *sblock;

/**
    @brief the reference to the underlying block cache.
 */
static const BlockCache *cache;

/**
    @brief global lock for inode layer.

    Use it to protect anything you need.

    e.g. the list of allocated blocks, ref counts, etc.
 */
static SpinLock lock;

/**
    @brief the list of all allocated in-memory inodes.

    We use a linked list to manage all allocated inodes.

    You can implement your own data structure if you want better performance.

    @see Inode
 */
static ListNode head;

// return which block `inode_no` lives on.
static INLINE usize to_block_no(usize inode_no)
{
    return sblock->inode_start + (inode_no / (INODE_PER_BLOCK));
}

// return the pointer to on-disk inode.
static INLINE InodeEntry *get_entry(Block *block, usize inode_no)
{
    return ((InodeEntry *)block->data) + (inode_no % INODE_PER_BLOCK);
}

// return address array in indirect block.
static INLINE u32 *get_addrs(Block *block)
{
    return ((IndirectBlock *)block->data)->addrs;
}

// initialize inode tree.
void init_inodes(const SuperBlock *_sblock, const BlockCache *_cache)
{
    init_spinlock(&lock);
    init_list_node(&head);
    sblock = _sblock;
    cache = _cache;

    if (ROOT_INODE_NO < sblock->num_inodes)
        inodes.root = inodes.get(ROOT_INODE_NO);
    else{
        debugk("(warn) init_inodes: no root inode.\n");}
}

// initialize in-memory inode.
static void init_inode(Inode *inode)
{
    init_sleeplock(&inode->lock);
    init_rc(&inode->rc);
    init_list_node(&inode->node);
    inode->inode_no = 0;
    inode->valid = false;
}

// see `inode.h`.
static usize inode_alloc(OpContext *ctx, InodeType type)
{
    // debugk("entering: inode_alloc\n");
    ASSERT(type != INODE_INVALID);
    Block *inode_block = cache->acquire(to_block_no(1));
    for (usize i = 1; i < sblock->num_inodes; i++) {
        // try to find a free slot
        // move on to the next block
        if (i % INODE_PER_BLOCK == 0) {
            inode_block = cache->acquire(to_block_no(i));
        }
        InodeEntry *entry = get_entry(inode_block, i);
        if (entry->type == INODE_INVALID) {
            memset(entry, 0, sizeof(InodeEntry));
            entry->type = type;
            cache->sync(ctx, inode_block);
            cache->release(inode_block);
            // debugk("inode_alloc: success, return: %llu\n", i);
            return i;
        }

        // release if this block is about to be exhausted / all blocks will be exhausted
        if (i % INODE_PER_BLOCK == INODE_PER_BLOCK - 1 ||
            i == sblock->num_inodes - 1) {
            cache->release(inode_block);
        }
    }
    return 0;
}

// this is here because it is insanely confusing whether we are defining an array or a pointer
static inline InodeEntry *block_as_inode_array(Block *b)
{
    return (InodeEntry *)b->data;
}

// loads and deserializes raw data from the block to an inode entry
static void inode_deserialize(Inode *inode, Block *raw)
{
    InodeEntry *inodes = block_as_inode_array(raw);
    memcpy(&inode->entry, &inodes[inode->inode_no % INODE_PER_BLOCK],
           sizeof(InodeEntry));
}

static void inode_serialize(Inode *inode, Block *raw)
{
    InodeEntry *inodes = block_as_inode_array(raw);
    memcpy(&inodes[inode->inode_no % INODE_PER_BLOCK], &inode->entry,
           sizeof(InodeEntry));
}

static void dirent_deserialize(DirEntry *entry, const u8 *raw)
{
    memcpy(entry, raw, sizeof(DirEntry));
}

static void dirent_serialize(u8 *raw, const DirEntry *entry)
{
    memcpy(raw, entry, sizeof(DirEntry));
}

// see `inode.h`.
static void inode_lock(Inode *inode)
{
    ASSERT(inode->rc.count > 0);
    ASSERT(acquire_sleeplock(&inode->lock));
    debugk("pid=%d: locking inode_id %llu\n", thisproc()->pid, inode->inode_no);
    if (inode->valid == false) {
        Block *raw = cache->acquire(to_block_no(inode->inode_no));
        inode_deserialize(inode, raw);
        cache->release(raw);
        inode->valid = true;
    }
}

// see `inode.h`.
static void inode_unlock(Inode *inode)
{
    ASSERT(inode->rc.count > 0);
    debugk("pid=%d: unlocking inode_id %llu\n", thisproc()->pid, inode->inode_no);
    release_sleeplock(&inode->lock);
}

// see `inode.h`.
static void inode_sync(OpContext *ctx, Inode *inode, bool do_write)
{
    Block *raw = cache->acquire(to_block_no(inode->inode_no));
    if (do_write) {
        inode_serialize(inode, raw);
        cache->sync(ctx, raw);
        cache->release(raw);
    } else {
        if (inode->valid == false) {
            inode_deserialize(inode, raw);
            cache->release(raw);
            inode->valid = true;
        } else {
            cache->release(raw);
        }
    }
}

static Inode *find_inode(usize inode_no)
{
    // debugk("entering: find_inode\n");
    for (ListNode *node = head.next; node != &head; node = node->next) {
        Inode *cur_inode = container_of(node, Inode, node);
        if (cur_inode->inode_no == inode_no) {
            // debugk("find_inode: found %llu\n", inode_no);
            return cur_inode;
        }
    }
    return NULL;
}

// see `inode.h`.
static Inode *inode_get(usize inode_no)
{
    // debugk("entering: inode_get\n");
    ASSERT(inode_no > 0);
    ASSERT(inode_no < sblock->num_inodes);
    acquire_spinlock(&lock);
    Inode *inode = find_inode(inode_no);
    if (inode != NULL) {
        increment_rc(&inode->rc);
        release_spinlock(&lock);
        return inode;
    }
    inode = (Inode *)kalloc(sizeof(Inode));
    init_inode(inode);
    inode->inode_no = inode_no;
    increment_rc(&inode->rc);
    _insert_into_list(&head, &inode->node);
    // debugk("leaving inode_get: found inode: %llu\n", inode->inode_no);
    release_spinlock(&lock);
    return inode;
}

// see `inode.h`.
static void inode_clear(OpContext *ctx, Inode *inode)
{
    InodeEntry *entry = &inode->entry;
    for (u32 i = 0; i < INODE_NUM_DIRECT; i++) {
        if (entry->addrs[i] != 0) {
            cache->free(ctx, entry->addrs[i]);
            entry->addrs[i] = 0;
        }
    }
    if (entry->indirect != 0) {
        // has indirect entry, clean it
        Block *indirect_block = cache->acquire(inode->entry.indirect);
        u32 *indirect_addrs = get_addrs(indirect_block);
        for (u32 i = 0; i < INODE_NUM_INDIRECT; i++) {
            if (indirect_addrs[i]) {
                cache->free(ctx, indirect_addrs[i]);
                indirect_addrs[i] = 0;
            }
        }
        cache->release(indirect_block);
        cache->free(ctx, inode->entry.indirect);
        inode->entry.indirect = 0;
    }
    inode->entry.num_bytes = 0;
    inode_sync(ctx, inode, true);
}

// see `inode.h`.
static Inode *inode_share(Inode *inode)
{
    increment_rc(&inode->rc);
    return inode;
}

// see `inode.h`.
static void inode_put(OpContext *ctx, Inode *inode)
{
    if (!inode->valid) {
        inode_sync(ctx, inode, false);
    }
    // debugk("entering: inode_put %llu\n", inode->inode_no);
    acquire_spinlock(&lock);
    decrement_rc(&inode->rc);
    if (inode->rc.count == 0) { // this checks for in-memory references
        // debugk("inode_put: rc is 0\n");
        if (inode->entry.num_links ==
            0) { // this checks for references to the on-disk identity
            // debugk("inode_put: num_links is 0\n");
            inode_clear(ctx, inode);
            inode->entry.type = INODE_INVALID;

            inode_sync(ctx, inode, true);

            inode->valid = false;
        }
        _detach_from_list(&inode->node);
        kfree(inode);
    }
    release_spinlock(&lock);
}

/**
    @brief get which block is the offset of the inode in.

    e.g. `inode_map(ctx, my_inode, 1234, &modified)` will return the block_no
    of the block that contains the 1234th byte of the file
    represented by `my_inode`.

    If a block has not been allocated for that byte, `inode_map` will
    allocate a new block and update `my_inode`, at which time, `modified`
    will be set to true.

    HOWEVER, if `ctx == NULL`, `inode_map` will NOT try to allocate any new block,
    and when it finds that the block has not been allocated, it will return 0.
    
    @param[out] modified true if some new block is allocated and `inode`
    has been changed.

    @return usize the block number of that block, or 0 if `ctx == NULL` and
    the required block has not been allocated.

    @note the caller must hold the lock of `inode`.
 */
static usize inode_map(OpContext *ctx, Inode *inode, usize offset,
                       bool *modified)
{
    *modified = false;
    // check direct blocks
    if (offset < BLOCK_SIZE * INODE_NUM_DIRECT) {
        u32 block_index = offset / BLOCK_SIZE;
        if (inode->entry.addrs[block_index] == 0) {
            if (ctx == NULL) {
                // debugk("(warn) denied attempt to mutate inodes without providing a ctk");
                return 0;
            }
            inode->entry.addrs[block_index] = cache->alloc(ctx);
            *modified = true;
        }
        return inode->entry.addrs[block_index];
    }
    usize indirect_offset = offset - BLOCK_SIZE * INODE_NUM_DIRECT;
    if (indirect_offset < BLOCK_SIZE * INODE_NUM_INDIRECT) {
        if (inode->entry.indirect == 0) {
            if (ctx == NULL) {
                // debugk("(warn)denied attempt to mutate inodes without providing a ctk");
                return 0;
            }
            inode->entry.indirect = cache->alloc(ctx);
            *modified = true;
        }
        Block *indirect_block = cache->acquire(inode->entry.indirect);
        u32 indirect_block_index = indirect_offset / BLOCK_SIZE;
        u32 *indirect_addrs = get_addrs(indirect_block);
        if (indirect_addrs[indirect_block_index] == 0) {
            if (ctx == NULL) {
                // debugk("(warn) denied attempt to mutate inodes without providing a ctk");
                return 0;
            }
            indirect_addrs[indirect_block_index] = cache->alloc(ctx);
            cache->sync(ctx, indirect_block);
        }
        cache->release(indirect_block);
        return indirect_addrs[indirect_block_index];
    }
    // debugk("(error) file to large");
    return 0;
}

// Unified inode_read and inode_write
static usize inode_rw(OpContext *ctx, Inode *inode, void *buf, usize offset,
                      usize count, bool do_write)
{
    if (do_write) {
        ASSERT(ctx != NULL);
    } else {
        ASSERT(ctx == NULL);
    }
    debugk("pid=%d: entering, do_write? %d inode_id %llu\n", thisproc()->pid, do_write, inode->inode_no);
    usize cur, end;
    for (cur = offset, end = offset + count; cur < end;) {
        debugk("pid=%d: doing begin, %llu/%llu, inode_id %llu\n", thisproc()->pid, cur, end, inode->inode_no);
        bool modified = false;
        u32 data_block_no = inode_map(ctx, inode, cur, &modified);
        debugk("pid=%d: inode_map done, %llu/%llu, inode_id %llu\n", thisproc()->pid, cur, end, inode->inode_no);
        if (do_write && modified) {
            inode_sync(ctx, inode, true);
        }
        debugk("pid=%d: inode_sync done, %llu/%llu, inode_id %llu\n", thisproc()->pid, cur, end, inode->inode_no);
        if (data_block_no == 0) {
            warnk("cannot read/write (do_write = %d) inode at position %llu\n", do_write, cur);
            return cur - offset;
        }
        Block *data_block = cache->acquire(data_block_no);
        debugk("pid=%d: cache acquired, %llu/%llu, inode_id %llu\n", thisproc()->pid, cur, end, inode->inode_no);
        u32 block_idx = cur % BLOCK_SIZE;
        u32 should_do = MIN(end - cur, BLOCK_SIZE - block_idx);
        if (do_write) {
            // copy from buf to data block
            // NOTE: buf will be treated as a pointer, incremented as well, so we always read/write on buf
            memcpy(&data_block->data[block_idx], buf, should_do);
            cache->sync(ctx, data_block);
        } else {
            memcpy(buf, &data_block->data[block_idx], should_do);
        }
        debugk("pid=%d: copy done, %llu/%llu, inode_id %llu\n", thisproc()->pid, cur, end, inode->inode_no);
        cache->release(data_block);
        debugk("pid=%d: cache released, %llu/%llu, inode_id %llu\n", thisproc()->pid, cur, end, inode->inode_no);
        cur += should_do;
        buf += should_do;
        debugk("pid=%d: doing end, %llu/%llu, inode_id %llu\n", thisproc()->pid, cur, end, inode->inode_no);
    }
    return cur - offset;
}

// see `inode.h`.
static usize inode_read(Inode *inode, u8 *dest, usize offset, usize count)
{
    InodeEntry *entry = &inode->entry;
    if (entry->type == INODE_DEVICE) {
        return console_read(inode, (char *)dest, count);
    }
    if (count + offset > entry->num_bytes)
        count = entry->num_bytes - offset;
    usize end = offset + count;
    ASSERT(offset <= entry->num_bytes);
    ASSERT(end <= entry->num_bytes);
    ASSERT(offset <= end);
    return inode_rw(NULL, inode, dest, offset, count, false);
}

// see `inode.h`.
static usize inode_write(OpContext *ctx, Inode *inode, u8 *src, usize offset,
                         usize count)
{
    InodeEntry *entry = &inode->entry;
    if (entry->type == INODE_DEVICE) {
        return console_write(inode, (char *)src, count);
    }
    usize end = offset + count;
    ASSERT(offset <= entry->num_bytes);
    ASSERT(end <= INODE_MAX_BYTES);
    ASSERT(offset <= end);
    usize written = inode_rw(ctx, inode, src, offset, count, true);
    if (offset + written > entry->num_bytes) {
        entry->num_bytes = offset + written;
        inode_sync(ctx, inode, true);
    }
    return written;
}

// see `inode.h`.
static usize inode_lookup(Inode *inode, const char *name, usize *index)
{
    InodeEntry *entry = &inode->entry;
    ASSERT(entry->type == INODE_DIRECTORY);

    u32 len = strlen(name);
    u8 raw_entry[sizeof(DirEntry)];
    DirEntry dir_entry;
    for (usize i = 0; i < entry->num_bytes; i += sizeof(DirEntry)) {
        usize read_size = inode_read(inode, raw_entry, i, sizeof(DirEntry));
        if (read_size != sizeof(DirEntry)) {
            continue;
        }
        dirent_deserialize(&dir_entry, raw_entry);
        if (dir_entry.inode_no == 0) {
            continue;
        }
        char *entry_name = dir_entry.name;
        if (strlen(entry_name) != len) {
            continue;
        }
        if (strncmp(name, dir_entry.name, len) == 0) {
            if (index) {
                *index = i / sizeof(DirEntry);
            }
            return dir_entry.inode_no;
        }
    }
    return 0;
}

// see `inode.h`.
static isize inode_insert(OpContext *ctx, Inode *inode, const char *name,
                          usize inode_no)
{
    InodeEntry *entry = &inode->entry;
    ASSERT(entry->type == INODE_DIRECTORY);

    usize dir_index;
    DirEntry dir_entry;
    u8 raw_entry[sizeof(DirEntry)];
    usize dir_entry_inode_no = inode_lookup(inode, name, &dir_index);
    usize entry_offset = 0;

    if (dir_entry_inode_no != 0) {
        return -1;
    }

    for (; entry_offset < inode->entry.num_bytes;
         entry_offset += sizeof(DirEntry)) {
        usize read_size =
                inode_read(inode, raw_entry, entry_offset, sizeof(DirEntry));
        ASSERT(read_size == sizeof(DirEntry));
        dirent_deserialize(&dir_entry, raw_entry);

        // found a slot
        if (dir_entry.inode_no == 0) {
            break;
        }
    }

    dir_entry.inode_no = inode_no;
    ASSERT(strlen(name) <= FILE_NAME_MAX_LENGTH - 1);
    memcpy(dir_entry.name, name, strlen(name) + 1);
    dirent_serialize(raw_entry, &dir_entry);

    inode_write(ctx, inode, raw_entry, entry_offset, sizeof(DirEntry));
    return entry_offset / sizeof(DirEntry);
}

// see `inode.h`.
static void inode_remove(OpContext *ctx, Inode *inode, usize index)
{
    InodeEntry *entry = &inode->entry;
    ASSERT(entry->type == INODE_DIRECTORY);

    DirEntry dir_entry;
    u8 raw_entry[sizeof(DirEntry)];
    usize read_size = inode_read(inode, raw_entry, index * sizeof(DirEntry),
                                 sizeof(DirEntry));
    ASSERT(read_size == sizeof(DirEntry));
    dirent_deserialize(&dir_entry, raw_entry);

    if (dir_entry.inode_no != 0) {
        dir_entry.inode_no = 0;
        dirent_serialize(raw_entry, &dir_entry);
        inode_write(ctx, inode, raw_entry, index * sizeof(DirEntry),
                    sizeof(DirEntry));
    }
}

InodeTree inodes = {
    .alloc = inode_alloc,
    .lock = inode_lock,
    .unlock = inode_unlock,
    .sync = inode_sync,
    .get = inode_get,
    .clear = inode_clear,
    .share = inode_share,
    .put = inode_put,
    .read = inode_read,
    .write = inode_write,
    .lookup = inode_lookup,
    .insert = inode_insert,
    .remove = inode_remove,
};

/**
    @brief read the next path element from `path` into `name`.
    
    @param[out] name next path element.

    @return const char* a pointer offseted in `path`, without leading `/`. If no
    name to remove, return NULL.

    @example 
    skipelem("a/bb/c", name) = "bb/c", setting name = "a",
    skipelem("///a//bb", name) = "bb", setting name = "a",
    skipelem("a", name) = "", setting name = "a",
    skipelem("", name) = skipelem("////", name) = NULL, not setting name.
 */
static const char *skipelem(const char *path, char *name)
{
    const char *s;
    int len;

    while (*path == '/')
        path++;
    if (*path == 0)
        return 0;
    s = path;
    while (*path != '/' && *path != 0)
        path++;
    len = path - s;
    if (len >= FILE_NAME_MAX_LENGTH)
        memmove(name, s, FILE_NAME_MAX_LENGTH);
    else {
        memmove(name, s, len);
        name[len] = 0;
    }
    while (*path == '/')
        path++;
    return path;
}

/**
    @brief look up and return the inode for `path`.

    If `nameiparent`, return the inode for the parent and copy the final
    path element into `name`.
    
    @param path a relative or absolute path. If `path` is relative, it is
    relative to the current working directory of the process.

    @param[out] name the final path element if `nameiparent` is true.

    @return Inode* the inode for `path` (or its parent if `nameiparent` is true), 
    or NULL if such inode does not exist.

    @example
    namex("/a/b", false, name) = inode of b,
    namex("/a/b", true, name) = inode of a, setting name = "b",
    namex("/", true, name) = NULL (because "/" has no parent!)
 */
static Inode *namex(const char *path, bool nameiparent, char *name,
                    OpContext *ctx)
{
    /* (Final) TODO BEGIN */
    Inode *cur, *nxt;
    if (path[0] == '/') {
        cur = inodes.share(inodes.root);
    } else {
        cur = inodes.share(thisproc()->cwd);    // relative path
    }

    for (path = skipelem(path, name); path; path = skipelem(path, name)) {
        inodes.lock(cur);

        if (cur->entry.type == INODE_INVALID) {
            inodes.unlock(cur);
            inodes.put(ctx, cur);
            errk("namex encountered an invalid inode (inode %llu)\n", cur->inode_no);
            return NULL;
        }
        if (cur->entry.type != INODE_DIRECTORY) {
            inodes.unlock(cur);
            inodes.put(ctx, cur);
            errk("namex encountered something that is not a path -- it is %d\n", cur->entry.type);
            return NULL;
        }
        if (nameiparent && *path == '\0') {
            inodes.unlock(cur);
            return cur;
        }
        int nxtno = inodes.lookup(cur, name, NULL);
        if (nxtno == 0) {
            inodes.unlock(cur);
            inodes.put(ctx, cur);
            errk("cannot reach next hop %s\n", name);
            return NULL;
        }
        nxt = inode_get(nxtno);
        inodes.unlock(cur);
        inodes.put(ctx, cur);
        cur = nxt;
    }

    if (nameiparent) {
        inodes.put(ctx, cur);
        return NULL;
    }
    return cur;
}

Inode *namei(const char *path, OpContext *ctx)
{
    char name[FILE_NAME_MAX_LENGTH];
    return namex(path, false, name, ctx);
}

Inode *nameiparent(const char *path, char *name, OpContext *ctx)
{
    return namex(path, true, name, ctx);
}

/**
    @brief get the stat information of `ip` into `st`.
    
    @note the caller must hold the lock of `ip`.
 */
void stati(Inode *ip, struct stat *st)
{
    st->st_dev = 1;
    st->st_ino = ip->inode_no;
    st->st_nlink = ip->entry.num_links;
    st->st_size = ip->entry.num_bytes;
    switch (ip->entry.type) {
    case INODE_REGULAR:
        st->st_mode = S_IFREG;
        break;
    case INODE_DIRECTORY:
        st->st_mode = S_IFDIR;
        break;
    case INODE_DEVICE:
        st->st_mode = 0;
        break;
    default:
        PANIC();
    }
}