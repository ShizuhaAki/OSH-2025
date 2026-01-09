#include "common/defines.h"
#include "common/sem.h"
#include "common/spinlock.h"
#include "kernel/pt.h"
#include <kernel/proc.h>
#include <kernel/mem.h>
#include <kernel/sched.h>
#include <aarch64/mmu.h>
#include <common/list.h>
#include <common/string.h>
#include <kernel/printk.h>
#include <kernel/paging.h>

Proc root_proc;

static SpinLock proclock, pidlock;

// PID Manager for recycling PIDs
#define PID_MIN 1
#define PID_MAX 32768
static u8 pid_map[PID_MAX / 8];
static int next_pid = PID_MIN; 

void kernel_entry();
void proc_entry();

static int alloc_pid()
{
    acquire_spinlock(&pidlock);

    int pid = next_pid;
    int attempts = 0;

    while (attempts < PID_MAX) {
        int byte_index = pid / 8;
        int bit_index = pid % 8;

        // Check if PID is available
        if (!(pid_map[byte_index] & (1 << bit_index))) {
            pid_map[byte_index] |= (1 << bit_index);
            next_pid = (pid + 1 < PID_MAX) ? (pid + 1) : PID_MIN;
            release_spinlock(&pidlock);
            return pid;
        }

        if (pid >= PID_MAX) {
            pid = PID_MIN;
        }
        attempts++;
    }

    release_spinlock(&pidlock);
    return -1;
}

static void free_pid(int pid)
{
    if (pid < PID_MIN || pid >= PID_MAX) {
        return;
    }

    acquire_spinlock(&pidlock);
    int byte_index = pid / 8;
    int bit_index = pid % 8;

    // Clear the bit to mark PID as available
    pid_map[byte_index] &= ~(1 << bit_index);
    release_spinlock(&pidlock);
}

// init_kproc initializes the kernel process
// NOTE: should call after kinit
void init_kproc()
{
    // TODO:
    // 1. init global resources (e.g. locks, semaphores)
    debugk("init_kproc begin\n");
    init_spinlock(&proclock);
    init_spinlock(&pidlock);

    // Initialize PID bitmap (all PIDs available)
    memset(pid_map, 0, sizeof(pid_map));

    // 2. init the root_proc (finished)

    init_proc(&root_proc);
    root_proc.parent = &root_proc;
    start_proc(&root_proc, kernel_entry, 123456);

    debugk("init_kproc end\n");
}

void init_proc(Proc *p)
{
    debugk("init_proc begin\n");
    acquire_spinlock(&proclock);
    memset(p, 0, sizeof(Proc));

    p->pid = alloc_pid();
    if (p->pid < 0) {
        release_spinlock(&proclock);
        errk("Failed to allocate PID: too many processes\n");
        PANIC();
    }
    debugk("assigned pid %d\n", p->pid);

    init_sem(&p->childexit, 0);
    init_list_node(&p->children);
    init_list_node(&p->ptnode);

    p->killed = 0;
    p->idle = 0;
    p->parent = NULL;
    p->kstack = kalloc_page();

    init_schinfo(&p->schinfo);
    init_pgdir(&p->pgdir);
    p->kcontext =
            (KernelContext *)((u64)p->kstack + PAGE_SIZE - 16 -
                              sizeof(UserContext) - sizeof(KernelContext));
    p->ucontext = (UserContext *)((u64)p->kstack + PAGE_SIZE - 16 -
                                  sizeof(UserContext));

    release_spinlock(&proclock);
    debugk("init_proc end\n");
}

Proc *create_proc()
{
    Proc *p = kalloc(sizeof(Proc));
    init_proc(p);
    return p;
}

void set_parent_to_this(Proc *proc)
{
    acquire_spinlock(&proclock);
    proc->parent = thisproc();
    _insert_into_list(&thisproc()->children, &proc->ptnode);
    release_spinlock(&proclock);
}

int start_proc(Proc *p, void (*entry)(u64), u64 arg)
{
    // 1. set the parent to root_proc if NULL
    debugk("start_proc %d, arg is %lld\n", p->pid, arg);
    acquire_spinlock(&proclock);
    if (p->parent == NULL) {
        p->parent = &root_proc;
        _insert_into_list(&root_proc.children, &p->ptnode);
    }
    release_spinlock(&proclock);
    // 2. setup the kcontext to make the proc start with proc_entry(entry, arg)
    p->kcontext->lr = (u64)&proc_entry;
    p->kcontext->x0 = (u64)entry;
    p->kcontext->x1 = (u64)arg;
    // 3. activate the proc and return its pid
    activate_proc(p);
    return p->pid;
}

int wait(int *exitcode)
{
    // 1. return -1 if no children
    Proc *this = thisproc();
    acquire_spinlock(&proclock);
    if (this->children.next == &this->children) {
        // refer to the list init logic in common/list.c
        release_spinlock(&proclock);
        return -1;
    }
    release_spinlock(&proclock);
    infok("try wait for sem\n");
    if (!wait_sem(&this->childexit)) {
        infok("black\n");
        return -1;
    } else {
        infok("white\n");
    }

    // 2. wait for childexit
    acquire_spinlock(&proclock);
    acquire_sched_lock();
    Proc *zombie_child = NULL;
    _for_in_list(p, &this->children)
    {
        if (p == &this->children) {
            // placeholder node
            continue;
        }
        Proc *child = container_of(p, Proc, ptnode);
        if (child->state == ZOMBIE) {
            zombie_child = child;
            break;
        }
    }
    // 3. if any child exits, clean it up and return its pid and exitcode
    if (zombie_child != NULL) {
        ASSERT(zombie_child->state == ZOMBIE);
        _detach_from_list(&zombie_child->ptnode);
        *exitcode = zombie_child->exitcode;
        kfree_page(zombie_child->kstack);
        int pid = zombie_child->pid;
        free_pid(pid); // Recycle the PID
        kfree(zombie_child);
        release_sched_lock();
        release_spinlock(&proclock);
        return pid;
    }
    release_sched_lock();
    release_spinlock(&proclock);
    warnk("wait: WARNING: NO ZOMBIE FOUND!\n");
    return -1;
}

NO_RETURN void exit(int code)
{
    // TODO:
    // 1. set the exitcode
    acquire_spinlock(&proclock);
    acquire_sched_lock();
    Proc *this = thisproc();
    this->exitcode = code;
    // 3. transfer children to the root_proc, and notify the root_proc if there is zombie
    int zombie_child_count = 0;
    _for_in_list(p, &this->children)
    {
        if (p == &this->children) {
            continue;
        }
        Proc *child = container_of(p, Proc, ptnode);
        if (child->state == ZOMBIE) {
            zombie_child_count++;
        }
        child->parent = &root_proc;
    }
    if (!_empty_list(&this->children)) {
        _merge_list(&root_proc.children, this->children.next);
        _detach_from_list(&this->children);
        release_sched_lock();
        // tell root_proc we have zombies
        for (int i = 0; i < zombie_child_count; i++) {
            post_sem(&root_proc.childexit);
        }
        acquire_sched_lock();
    }
    // 2. clean up the resources
    free_pgdir(&this->pgdir);
    // self exit
    release_sched_lock();
    post_sem(&thisproc()->parent->childexit);
    acquire_sched_lock();
    release_spinlock(&proclock);
    // 4. sched(ZOMBIE)
    sched(ZOMBIE);
    // NOTE: be careful of concurrency
    errk("ABOUT TO PANIC at exit!\n");
    PANIC(); // prevent the warning of 'no_return function returns'
}

static Proc *dfs_find_process(int pid, Proc *cur)
{
    if (cur->pid == pid && !is_unused(cur)) {
        // found
        return cur;
    }
    _for_in_list(p, &cur->children)
    {
        if (p == &cur->children)
            continue;
        Proc *child = container_of(p, Proc, ptnode);
        Proc *res = dfs_find_process(pid, child);
        if (res)
            return res;
    }
    return NULL;
}

int kill(int pid)
{
    // TODO:
    // Set the killed flag of the proc to true and return 0.
    // Return -1 if the pid is invalid (proc not found).
}

/*
 * Create a new process copying p as the parent.
 * Sets up stack to return as if from system call.
 */
void trap_return();
int fork()
{
    /**
     * (Final) TODO BEGIN
     * 
     * 1. Create a new child process.
     * 2. Copy the parent's memory space.
     * 3. Copy the parent's trapframe.
     * 4. Set the parent of the new proc to the parent of the parent.
     * 5. Set the state of the new proc to RUNNABLE.
     * 6. Activate the new proc and return its pid.
     */

    /* (Final) TODO END */
}