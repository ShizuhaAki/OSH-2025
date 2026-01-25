#pragma once
#include <string.h>
#include <unistd.h>
static char *heap_end = 0;
void *Malloc(size_t n) {
    if (heap_end == 0) {
        heap_end = sbrk(0);
    }

    n = (n + 7) & ~7;

    char *p = heap_end;
    if (sbrk(n) == (void*)-1)
        return 0;

    heap_end += n;
    return p;
}

void Free(void *p) {
    (void)p;
}

void *Realloc(void *p, size_t n) {
    if (!p) return Malloc(n);
    void *q = Malloc(n);
    if (!q) return 0;
    memcpy(q, p, n);
    return q;
}

static char *Strdup(const char *s) {
    size_t n = strlen(s) + 1;
    char *p = Malloc(n);
    memcpy(p, s, n);
    return p;
}