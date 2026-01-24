#include "common/defines.h"
#include "common/list.h"
#include "common/spinlock.h"
#include "driver/clock.h"
#include <kernel/sched.h>
#include <kernel/proc.h>
#include <kernel/mem.h>
#include <kernel/printk.h>
#include <aarch64/intrinsic.h>
#include <kernel/cpu.h>
#include <common/rbtree.h>
#include <common/string.h>

extern bool panic_flag;

// this is used to define how long a time slice is
#define PLANCK_TIME 20

extern void swtch(KernelContext *new_ctx, KernelContext **old_ctx);
static SpinLock schedlock;
static ListNode ready_queue;
static struct rb_root_ sched_rb_tree = { NULL };
static struct timer sched_timer[NCPU];

static bool cmp(rb_node lhs, rb_node rhs)
{
    struct schinfo *lnode = container_of(lhs, struct schinfo, rb_tree_node);
    struct schinfo *rnode = container_of(rhs, struct schinfo, rb_tree_node);
    if (lnode->rruntime < rnode->rruntime) {
        return true;
    } else if (lnode->rruntime == rnode->rruntime) {
        return lnode < rnode;
    } else {
        return false;
    }
}

static void timer_tick(struct timer *t)
{
    t->triggered = false;
    acquire_sched_lock();
    sched(RUNNABLE);
}

void init_sched()
{
    // debugk("init_sched: line 1\n");
    init_spinlock(&schedlock);
    // debugk("init_sched: line 2\n");
    init_list_node(&ready_queue);
    // debugk("init_sched: line 3\n");

    for (int i = 0; i < NCPU; ++i) {
        // debugk("init_sched: CPU %d line A\n", i);
        Proc *idle = kalloc(sizeof(Proc));
        if (idle == NULL)
            PANIC();

        // debugk("init_sched: CPU %d line B\n", i);
        memset(idle, 0, sizeof(Proc));
        idle->idle = true;
        idle->state = RUNNING;
        idle->pid = -1;
        init_schinfo(&idle->schinfo);
        init_list_node(&idle->children);
        init_list_node(&idle->ptnode);

        cpus[i].sched.idle = idle;
        cpus[i].sched.thisproc = idle;

        sched_timer[i].triggered = false;
        sched_timer[i].elapse = PLANCK_TIME;
        sched_timer[i].handler = timer_tick;
        // debugk("init_sched: CPU %d line C\n", i);
    }

    // debugk("init_sched: done\n");
}
Proc *thisproc()
{
    return cpus[cpuid()].sched.thisproc;
}

void init_schinfo(struct schinfo *p)
{
    // TODO: initialize your customized schinfo for every newly-created process

    p->rb_tree_node.rb_right = p->rb_tree_node.rb_left = NULL;
    p->rruntime = 0;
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

bool _activate_proc(Proc *p, bool onalert)
{
    // debugk("activate proc %d\n", p->pid);
    acquire_sched_lock();

    if (p->state == DEEPSLEEPING && onalert) {
        return false;
    }

    switch (p->state) {
    case RUNNING:
    case RUNNABLE:
    case ZOMBIE:
        // debugk("activate proc %d: did nothing because it is already runnable\n", p->pid);
        release_sched_lock();
        return false;

    case DEEPSLEEPING:
    case SLEEPING:
    case UNUSED:
        // debugk("activate proc %d: set to runnable\n", p->pid);
        p->state = RUNNABLE;
        int err = _rb_insert(&p->schinfo.rb_tree_node, &sched_rb_tree, cmp);
        if (err) {
            PANIC();
        }
        break;

    default:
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
    enum procstate old_state = this->state;
    this->state = new_state;

    if (this->idle) {
        return;
    }

    if (old_state != RUNNABLE && new_state == RUNNABLE) {
        // became runnable
        int err = _rb_insert(&this->schinfo.rb_tree_node, &sched_rb_tree, cmp);
        if (err) {
            PANIC();
        }
    } else if (old_state == RUNNABLE && new_state != RUNNABLE) {
        _rb_erase(&this->schinfo.rb_tree_node, &sched_rb_tree);
    }
}

static Proc *pick_next()
{
    // TODO: if using template sched function, you should implement this routinue
    // choose the next process to run, and return idle if no runnable process
    // debugk("pick next\n");
    if (panic_flag) {
        goto idle;
    }
    if (sched_rb_tree.rb_node == NULL) {
        goto idle;
    }

    rb_node node = _rb_first(&sched_rb_tree);
    if (node != NULL) {
        return container_of(node, Proc, schinfo.rb_tree_node);
    }
idle:
    // debugk("idle\n");
    return cpus[cpuid()].sched.idle;
}

static void update_this_proc(Proc *p)
{
    // TODO: you should implement this routinue
    // update thisproc to the choosen process
    cpus[cpuid()].sched.thisproc = p;
    struct timer *t = &sched_timer[cpuid()];
    if (!t->triggered) {
        cancel_cpu_timer(t);
    }
    set_cpu_timer(t);
}

// A simple scheduler.
// You are allowed to replace it with whatever you like.
// call with sched_lock
void sched(enum procstate new_state)
{
    // debugk("enter\n");
    auto this = thisproc();
    ASSERT(this->state == RUNNING);
    update_this_state(new_state);
    this->schinfo.rruntime = get_timestamp_ms();
    if (this->killed && new_state != ZOMBIE) {
        release_sched_lock();
        return;
    }

    auto next = pick_next();
    update_this_proc(next);
    ASSERT(next->state == RUNNABLE);
    next->state = RUNNING;
    _rb_erase(&next->schinfo.rb_tree_node, &sched_rb_tree);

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
