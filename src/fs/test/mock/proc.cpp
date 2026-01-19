extern "C" {
#include <fs/inode.h>
#include <fs/file.h>
}

// Global mock process that tests can configure
// Define Proc locally to avoid conflicts with kernel/proc.h
typedef struct Proc {
    bool killed;
    bool idle;
    int pid;
    int exitcode;
    int state;
    struct oftable oftable;
    Inode *cwd;
} Proc;


// Global mock process that tests can configure
Proc mock_proc;

extern "C" {
    Proc* thisproc() {
        return &mock_proc;
    }
}