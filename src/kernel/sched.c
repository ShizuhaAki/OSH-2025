#include "common/defines.h"
#include "common/list.h"
#include "common/spinlock.h"
#include <kernel/sched.h>
#include <kernel/proc.h>
#include <kernel/mem.h>
#include <kernel/printk.h>
#include <aarch64/intrinsic.h>
#include <kernel/cpu.h>
#include <common/rbtree.h>

extern bool panic_flag;

extern void swtch(KernelContext *new_ctx, KernelContext **old_ctx);
static SpinLock schedlock;
static ListNode ready_queue;

void init_sched()
{
    // TODO: initialize the scheduler
    // 1. initialize the resources (e.g. locks, semaphores)
    printk("init_sched begin\n");
    init_spinlock(&schedlock);
    init_list_node(&ready_queue);
    // 2. initialize the scheduler info of each CPU
    for (int i = 0; i < NCPU; i++) {
        Proc *idle = (Proc *)kalloc(sizeof(Proc));
        idle->idle = 1;
        idle->state = RUNNING;
        cpus[i].sched.thisproc = idle;
        cpus[i].sched.idle = idle;
    }
    printk("init_sched end\n");
}

Proc *thisproc()
{
    return cpus[cpuid()].sched.thisproc;
}

void init_schinfo(struct schinfo *p)
{
    // TODO: initialize your customized schinfo for every newly-created process
    init_list_node(&p->ready_queue_node);
}

void acquire_sched_lock()
{
    acquire_spinlock(&schedlock);
}

void release_sched_lock()
{
    release_spinlock(&schedlock);
}

bool is_zombie(Proc *p)
{
    bool r;
    acquire_sched_lock();
    r = p->state == ZOMBIE;
    release_sched_lock();
    return r;
}

bool is_unused(Proc *p)
{
    bool r;
    acquire_sched_lock();
    r = p->state == UNUSED;
    release_sched_lock();
    return r;
}

bool activate_proc(Proc *p)
{
    debugk("activate proc %d\n", p->pid);
    acquire_sched_lock();
    // if the proc->state is RUNNING/RUNNABLE, do nothing
    if (p->state == RUNNING || p->state == RUNNABLE) {
        debugk("activate proc %d: did nothing because it is already runnable\n",
               p->pid);
        release_sched_lock();
        return false;
    }
    // if the proc->state if SLEEPING/UNUSED, set the process state to RUNNABLE and add it to the sched queue
    if (p->state == SLEEPING || p->state == UNUSED) {
        debugk("activate proc %d: set to runnable\n", p->pid);
        p->state = RUNNABLE;
        _insert_into_list(&ready_queue, &p->schinfo.ready_queue_node);
    } else {
        errk("ABOUT TO PANIC! p->state is unexpectedly %d\n", p->state);
        PANIC();
    }
    release_sched_lock();
    return true;
}

static void update_this_state(enum procstate new_state)
{
    // TODO: if you use template sched funExtend the configuration format, so that ction, you should implement this routinue
    // update the state of current process to new_state, and modify the sched queue if necessary
    Proc *this = thisproc();
    if((this != cpus[cpuid()].sched.idle) && (this->state == RUNNING || this->state == RUNNABLE)){
        _detach_from_list(&this->schinfo.ready_queue_node);
    }
    this->state = new_state;
    if((this != cpus[cpuid()].sched.idle) && (this->state == RUNNING || this->state == RUNNABLE)){
        _insert_into_list(ready_queue.prev, &this->schinfo.ready_queue_node);
        // _insert_into_list(&ready_queue, &this->schinfo.ready_queue_node);
    }
}

static Proc *pick_next()
{
    // TODO: if using template sched function, you should implement this routinue
    // choose the next process to run, and return idle if no runnable process
    debugk("enter\n");
    _for_in_list(p, &ready_queue)
    {
        if (p == &ready_queue) {
            continue;
        }
        Proc *proc = container_of(p, struct Proc, schinfo.ready_queue_node);
        if (proc->state == RUNNABLE) {
            debugk("picked %d\n", proc->pid);
            return proc;
        }
    }
    debugk("can't find anything so idle\n");
    return cpus[cpuid()].sched.idle;
}

static void update_this_proc(Proc *p)
{
    // TODO: you should implement this routinue
    // update thisproc to the choosen process
    cpus[cpuid()].sched.thisproc = p;
}

// A simple scheduler.
// You are allowed to replace it with whatever you like.
// call with sched_lock
void sched(enum procstate new_state)
{
    debugk("sched: enter\n");
    auto this = thisproc();
    ASSERT(this->state == RUNNING);
    update_this_state(new_state);
    auto next = pick_next();
    update_this_proc(next);
    ASSERT(next->state == RUNNABLE);
    next->state = RUNNING;
    if (next != this) {
        attach_pgdir(&next->pgdir);
        swtch(next->kcontext, &this->kcontext);
    }
    release_sched_lock();
}

u64 proc_entry(void (*entry)(u64), u64 arg)
{
    release_sched_lock();
    set_return_addr(entry);
    return arg;
}
