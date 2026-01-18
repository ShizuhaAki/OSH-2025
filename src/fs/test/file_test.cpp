extern "C" {
#include <fs/file.h>
#include <fs/inode.h>
}

#include "assert.hpp"
#include "runner.hpp"
#include "mock/cache.hpp"

#include <cstring>
#include <iostream>
#include <vector>

void test_init()
{
    init_inodes(&sblock, &cache);
    init_ftable(&cache);
    
    // Check if we can alloc a file (implies ftable initialized correctly)
    struct file* f = file_alloc();
    assert_ne(f, (struct file*)0);
    f->ref = 0; // manual cleanup for this smoke test
}

namespace adhoc
{

static OpContext _ctx, *ctx = &_ctx;

// Helper to quickly get a setup file with an underlying inode
struct file* setup_file(bool readable = true, bool writable = true) 
{
    mock.begin_op(ctx);
    usize ino = inodes.alloc(ctx, INODE_REGULAR);
    mock.end_op(ctx);

    struct file* f = file_alloc();
    assert_ne(f, (struct file*)0);
    
    f->type = file::FD_INODE;
    f->ref = 1;
    f->readable = readable;
    f->writable = writable;
    f->ip = inodes.get(ino);
    f->off = 0;
    
    return f;
}

void test_alloc()
{
    struct file *f1 = file_alloc();
    assert_ne(f1, (struct file*)0);
    assert_eq(f1->ref, 1);
    assert_eq(f1->type, file::FD_NONE);

    struct file *f2 = file_alloc();
    assert_ne(f2, (struct file*)0);
    assert_ne(f1, f2);

    // Verify ref count isolation
    assert_eq(f1->ref, 1);
    assert_eq(f2->ref, 1);

    // Mock close (decrement ref manually to 0 since type is NONE)
    f1->ref = 0;
    f2->ref = 0;
}

void test_dup()
{
    struct file *f = file_alloc();
    assert_eq(f->ref, 1);

    struct file *f_dup = file_dup(f);
    assert_eq(f, f_dup);
    assert_eq(f->ref, 2);

    struct file *f_dup2 = file_dup(f);
    assert_eq(f, f_dup2);
    assert_eq(f->ref, 3);

    f->ref = 0; // cleanup
}

void test_close()
{
    // Case 1: Simple ref counting
    struct file *f = file_alloc();
    file_dup(f);
    assert_eq(f->ref, 2);
    
    file_close(f);
    assert_eq(f->ref, 1);
    
    file_close(f);
    assert_eq(f->ref, 0); // Should be free now
    assert_eq(f->type, file::FD_NONE);

    // Case 2: Closing an inode file
    f = setup_file();
    Inode* ip = f->ip;
    usize ino = ip->inode_no;
    
    // f holds a ref to ip, so does our pointer 'ip' (from inodes.get inside setup_file)
    // Actually setup_file calls inodes.get, so ref is 1 (new inode) + 1 (inodes.get) = 2.
    // wait, inodes.alloc does not inc ref for memory, but allocs on disk.
    // inodes.get increments ref memory count? 
    // In inode_test: auto *p = inodes.get(ino); ... inodes.put(ctx, p);
    
    // In setup_file: f->ip = inodes.get(ino). 
    // Usually inodes.get returns an inode with ref count.
    
    // When we close f, it should call inodes.put(f->ip).
    
    file_close(f);
    // f is now closed (ref 0).
    
    // If double close happens or ref counting is wrong, we might crash or panic.
    // Here we just verify f is freed.
    assert_eq(f->ref, 0);
    assert_eq(f->type, file::FD_NONE);
}

void test_rw()
{
    struct file *f = setup_file(true, true);
    std::cout << "test_rw" << std::endl;
    const char *msg = "hello world";
    isize len = strlen(msg);
    
    // Write
    isize wn = file_write(f, (char*)msg, len);
    assert_eq(wn, len);
    assert_eq(f->off, (usize)len);
    std::cout << "write completed" << std::endl;
    
    
    // Read back
    char buf[32];
    memset(buf, 0, sizeof(buf));
    
    f->off = 0; // seek to start
    isize rn = file_read(f, buf, len);
    assert_eq(rn, len);
    assert_eq(std::string(buf), std::string(msg));
    
    // Check offset advanced
    assert_eq(f->off, (usize)len);
    
    file_close(f);
}

void test_stat()
{
    struct file *f = setup_file(true, true);
    
    // Write something so size > 0
    file_write(f, (char*)"a", 1);
    
    struct stat st;
    int ret = file_stat(f, &st);
    assert_eq(ret, 0);
    
    // Note: If file_stat is unimplemented, this might fail or return -1
    if (ret == 0) {
        assert_eq(st.st_size, 1);
        assert_eq(st.st_mode & S_IFMT, S_IFREG);
    }
    
    file_close(f);
}

void test_permissions()
{
    // Write only
    struct file *f_w = setup_file(false, true); 
    char buf[10];
    
    // Try to read (should fail)
    assert_eq(file_read(f_w, buf, 5), 0);
    
    // Write (should succeed)
    assert_eq(file_write(f_w, (char*)"test", 4), 4);
    
    file_close(f_w);

    // Read only
    struct file *f_r = setup_file(true, false);
    
    // Try to write (should fail)
    assert_eq(file_write(f_r, (char*)"test", 4), 0);
    
    file_close(f_r);
}

} // namespace adhoc

int main()
{
    // Init in parent
    if (Runner::run({ "init", test_init })) {
        init_inodes(&sblock, &cache);
        init_ftable(&cache);
    } else {
        return -1;
    }

    std::vector<Testcase> tests = {
        { "alloc", adhoc::test_alloc },
        { "dup", adhoc::test_dup },
        { "close", adhoc::test_close },
        { "read_write", adhoc::test_rw },
        { "stat", adhoc::test_stat },
        { "permissions", adhoc::test_permissions },
    };
    Runner(tests).run();

    return 0;
}