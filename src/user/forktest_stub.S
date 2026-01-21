#include <kernel/syscallno.h>
#include <sys/syscall.h>


.global forktest_start
.global forktest_end

.align 12
forktest_start:
    mov     x8, #SYS_execve
    adr     x0, forktest_path
    mov     x1, #0          
    mov     x2, #0          
    svc     #0

    // If execve fails, exit with error code
    mov     x8, #SYS_exit
    mov     x0, #-1
    svc     #0
    b       .              

forktest_path:
    .string "/forktest\0"

.align 12
forktest_end:
