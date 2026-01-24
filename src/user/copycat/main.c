#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

char buf[512];

int main(int argc, char *argv[])
{
    int n;

    // Simple program to copy stdin to stdout
    // Useful for testing pipes: echo "hello" | copycat
    printf("userland: copycat started as %d\n", getpid());
    while ((n = read(0, buf, sizeof(buf))) > 0) {
        if (write(1, buf, n) != n) {
            printf("copycat: write error\n");
            exit(1);
        }
    }

    if (n < 0) {
        printf("copycat: read error\n");
        exit(1);
    }

    exit(0);
}
