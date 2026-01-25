#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>

#define INITIAL_CAP 4
#define MAX_LINE 1024

static char **lines = NULL;
static size_t nlines = 0;
static size_t cap = 0;
static size_t cur = 0;

static char *heap_end = 0;

/* ---------------- custom allocator ---------------- */

void *malloc(size_t n) {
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

void free(void *p) {
    (void)p;
}

void *realloc(void *p, size_t n) {
    if (!p) return malloc(n);
    void *q = malloc(n);
    if (!q) return 0;
    memcpy(q, p, n);
    return q;
}

/* ---------------- low level I/O ---------------- */

ssize_t readline_fd(int fd, char *buf, size_t max) {
    size_t i = 0;
    while (i + 1 < max) {
        char c;
        ssize_t n = read(fd, &c, 1);
        if (n <= 0) break;
        buf[i++] = c;
        if (c == '\n') break;
    }
    buf[i] = 0;
    return i;
}

/* ---------------- editor core ---------------- */

void ensure_capacity(size_t need) {
    if (need <= cap) return;
    size_t newcap = cap ? cap * 2 : INITIAL_CAP;
    while (newcap < need) newcap *= 2;
    lines = realloc(lines, newcap * sizeof(char *));
    cap = newcap;
}

void insert_line(size_t pos, char *s) {
    ensure_capacity(nlines + 1);
    memmove(&lines[pos + 1], &lines[pos],
            (nlines - pos) * sizeof(char *));
    lines[pos] = s;
    nlines++;
}

void insert_mode(void) {
    char buf[MAX_LINE];
    while (1) {
        if (readline_fd(0, buf, sizeof(buf)) <= 0)
            break;
        if (strcmp(buf, ".\n") == 0 || strcmp(buf, ".") == 0)
            break;
        size_t len = strlen(buf);
        char *s = malloc(len + 1);
        strcpy(s, buf);
        insert_line(cur, s);
        cur++;
    }
}

void delete_lines(size_t count) {
    if (cur >= nlines) return;
    if (cur + count > nlines)
        count = nlines - cur;

    memmove(&lines[cur],
            &lines[cur + count],
            (nlines - cur - count) * sizeof(char *));

    nlines -= count;
    if (cur >= nlines && nlines > 0)
        cur = nlines - 1;
}

void show_all(void) {
    for (size_t i = 0; i < nlines; i++) {
        if (i == cur) putchar('>');
        printf("%4zu: %s", i + 1, lines[i]);
    }
}

/* ---------------- main ---------------- */

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    setvbuf(stderr, NULL, _IONBF, 0);

    char cmd[64];
    printf("Welcome to tinyed\n");

    while (1) {
        printf("tinyed> ");
        if (readline_fd(0, cmd, sizeof(cmd)) <= 0)
            break;

        if (cmd[0] == 'i') {
            insert_mode();
        }
        else if (cmd[0] == 'p') {
            size_t n;
            if (sscanf(cmd + 1, "%zu", &n) == 1 && n > 0) {
                if (n <= nlines)
                    cur = n - 1;
            }
        }
        else if (cmd[0] == 'd') {
            size_t n;
            if (sscanf(cmd + 1, "%zu", &n) == 1) {
                delete_lines(n);
            }
        }
        else if (cmd[0] == 's') {
            show_all();
        }
        else if (cmd[0] == 'q') {
            break;
        }
        else if (cmd[0] == 'w') {
            char filename[256] = {0};
            sscanf(cmd + 1, "%s", filename);

            int fd = open(filename, O_WRONLY | O_CREAT | O_TRUNC, 0644);
            if (fd < 0) {
                printf("no such file\n");
                continue;
            }

            for (size_t i = 0; i < nlines; i++) {
                write(fd, lines[i], strlen(lines[i]));
            }
            close(fd);
        }
        else if (cmd[0] == 'r') {
            char filename[256] = {0};
            sscanf(cmd + 1, "%s", filename);

            int fd = open(filename, O_RDONLY);
            if (fd < 0) {
                printf("no such file\n");
                continue;
            }

            char buf[MAX_LINE];
            while (readline_fd(fd, buf, sizeof(buf)) > 0) {
                size_t len = strlen(buf);
                char *s = malloc(len + 1);
                strcpy(s, buf);
                insert_line(cur, s);
                cur++;
            }

            cur = 0;
            printf("%lu\n", nlines);
            close(fd);
        }
        else {
            puts("?");
        }
    }

    return 0;
}
