#include <stdio.h>
#include <stdlib.h>
#include <sys/wait.h>
#include <unistd.h>

static void fork_basic_test(void)
{
    printf("fork_basic_test\n");
    int pid = fork();
    if (pid < 0) {
        printf("fork failed\n");
        exit(1);
    }
    if (pid == 0) {
        exit(0);
    }

    int wpid = wait(NULL);
    if (wpid != pid) {
        printf("wait returned %d, expected %d\n", wpid, pid);
        exit(1);
    }
    printf("fork_basic_test ok\n");
}

static void fork_many_test(void)
{
    printf("fork_many_test\n");
    const int n = 8;
    int pids[n];

    for (int i = 0; i < n; i++) {
        int pid = fork();
        if (pid < 0) {
            printf("fork failed at %d\n", i);
            exit(1);
        }
        if (pid == 0)
            exit(0);
        pids[i] = pid;
    }

    for (int i = 0; i < n; i++) {
        int wpid = wait(NULL);
        if (wpid < 0) {
            printf("wait failed at %d\n", i);
            exit(1);
        }
        int found = 0;
        for (int j = 0; j < n; j++) {
            if (pids[j] == wpid) {
                found = 1;
                break;
            }
        }
        if (!found) {
            printf("wait returned unexpected pid %d\n", wpid);
            exit(1);
        }
    }
    printf("fork_many_test ok\n");
}

static void execve_test(void)
{
    printf("execve_test\n");
    int pid = fork();
    if (pid < 0) {
        printf("fork failed\n");
        exit(1);
    }
    if (pid == 0) {
        char *argv[] = { "echo", "forktest execve ok", NULL };
        char *envp[] = { "TEST_ENV=FROM_FORKTEST", NULL };
        execve("echo", argv, envp);
        printf("execve echo failed\n");
        exit(1);
    }

    int wpid = wait(NULL);
    if (wpid != pid) {
        printf("wait returned %d, expected %d\n", wpid, pid);
        exit(1);
    }
    printf("execve_test ok\n");
}

static void execve_fail_test(void)
{
    printf("execve_fail_test\n");
    int pid = fork();
    if (pid < 0) {
        printf("fork failed\n");
        exit(1);
    }
    if (pid == 0) {
        char *argv[] = { "does-not-exist", NULL };
        char *envp[] = { NULL };
        int rc = execve("does-not-exist", argv, envp);
        if (rc >= 0) {
            printf("execve unexpectedly succeeded\n");
            exit(1);
        }
        exit(0);
    }

    int wpid = wait(NULL);
    if (wpid != pid) {
        printf("wait returned %d, expected %d\n", wpid, pid);
        exit(1);
    }
    printf("execve_fail_test ok\n");
}

int main(void)
{
    printf("forktest starting\n");
    fork_basic_test();
    fork_many_test();
    execve_test();
    execve_fail_test();
    printf("forktest PASS\n");
    exit(0);
}
