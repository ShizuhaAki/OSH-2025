#include <aarch64/intrinsic.h>
#include <kernel/cpu.h>
#include <kernel/printk.h>
#include <kernel/mem.h>
#include <kernel/sched.h>
#include <kernel/paging.h>
#include <kernel/proc.h>
#include <test/test.h>
#include <common/buf.h>
#include <driver/virtio.h>
#include <driver/memlayout.h>

volatile bool panic_flag;

NO_RETURN void idle_entry()
{
    set_cpu_on();
    debugk("idle_entry started on CPU %lld\n", cpuid());  // Add this
    while (1) {
        yield();
        if (panic_flag)
            break;
        arch_with_trap
        {
            arch_wfi();
        }
    }
    set_cpu_off();
    arch_stop_cpu();
}

void trap_return();

NO_RETURN void kernel_entry()
{
    debugk("kernel entry!\n");
    init_filesystem();

    debugk("Hello world! (Core %lld)\n", cpuid());
    // proc_test();
    // vm_test();
    // user_proc_test();
    // io_test();
    // fork_exec_test();

    extern char icode[], eicode[];
    Proc *proc = create_proc();

    u64 icode_page = (u64)PAGE_BASE(icode);
    for (u64 q = icode_page; q < (u64)eicode; q += PAGE_SIZE) {
        vmmap(&proc->pgdir, EXTMEM + q - icode_page, (void *)q, PTE_USER_DATA);
    }
    ASSERT(proc->pgdir.pt);

    struct section *code_section =
            (struct section *)kalloc(sizeof(struct section));
    code_section->begin = EXTMEM + (u64)(icode - icode_page);
    code_section->end = code_section->begin + (eicode - icode);
    code_section->flags = ST_DATA;
    code_section->fp = NULL;
    _insert_into_list(&proc->pgdir.section_head, &code_section->stnode);

    proc->cwd = inodes.share(inodes.root);

    proc->ucontext->elr = code_section->begin;
    // Put stack pointer at max address
    proc->ucontext->sp = PHYSTOP;
    // Hint enter user mode
    proc->ucontext->spsr = 0;
    start_proc(proc, trap_return, 0);

    // An infinite loop
    while (true) {
        int code;
        int pid = wait(&code);
        ASSERT(pid != 0);
    }

}

NO_INLINE NO_RETURN void _panic(const char *file, int line)
{
    debugk("=====%s:%d PANIC%lld!=====\n", file, line, cpuid());
    panic_flag = true;
    set_cpu_off();
    for (int i = 0; i < NCPU; i++) {
        if (cpus[i].online)
            i--;
    }
    debugk("Kernel PANIC invoked at %s:%d. Stopped.\n", file, line);
    arch_stop_cpu();
}