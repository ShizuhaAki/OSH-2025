// Shell: Tcl-like Semantics (Everything is a command)

#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>
#include <ctype.h>
#include "mymalloc.h"
#include "hashtable.h"

// --- Definitions ---

#define EXEC 1
#define REDIR 2
#define PIPE 3
#define LIST 4
#define BACK 5

#define MAXARGS 10
#define NBUCKETS 65536

typedef struct {
    char *value;
    int exported;
} Var;

HashTable *vars;

struct cmd {
    int type;
};

struct execcmd {
    int type;
    char *argv[MAXARGS];
    char *eargv[MAXARGS];
};

struct redircmd {
    int type;
    struct cmd *cmd;
    char *file;
    char *efile;
    int mode;
    int fd;
};

struct pipecmd {
    int type;
    struct cmd *left;
    struct cmd *right;
};

struct listcmd {
    int type;
    struct cmd *left;
    struct cmd *right;
};

struct backcmd {
    int type;
    struct cmd *cmd;
};

// --- Prototypes ---

int fork1(void);
struct cmd *parsecmd(char *);
void runcmd(struct cmd *);
int runcmd_shell(struct cmd *);
void PANIC(char *);
char *expand_vars(const char *s);

// --- Memory Management ---

void PANIC(char *s) {
    fprintf(stderr, "PANIC: %s\n", s);
    exit(1);
}

// This function takes a raw string (a block), parses it,
// and executes it. It returns the exit status.
// This allows commands to run other commands.
int eval_script(char *script) {
    // parsecmd mutates its input; copy so callers can reuse blocks
    char *script_copy = Strdup(script);
    struct cmd *cmd = parsecmd(script_copy);
    int status = runcmd_shell(cmd);
    printf("%d", status);
    return status;
}

// --- Built-in Commands ---

typedef int (*builtin_func)(int argc, char **argv);

// usage: exec { command ... }
int builtin_exec(int argc, char **argv) {
    if (argc < 2) return 1;
    return eval_script(argv[1]);
}

// usage: if { condition } { body }
int builtin_if(int argc, char **argv) {
    if (argc < 3) {
        fprintf(stderr, "usage: if {cond} {body}\n");
        return 1;
    }
    
    // 1. Evaluate condition block
    int result = eval_script(argv[1]);
    
    // 2. If exit code 0 (success), evaluate body block
    if (result == 0) {
        return eval_script(argv[2]);
    }
    return 0; 
}

// usage: while { condition } { body }
int builtin_while(int argc, char **argv) {
    if (argc < 3) {
        fprintf(stderr, "usage: while {cond} {body}\n");
        return 1;
    }
    
    while (1) {
        // 1. Check condition
        int result = eval_script(argv[1]);
        if (result != 0) break;
        
        // 2. Run body
        eval_script(argv[2]);
    }
    return 0;
}

int builtin_set(int argc, char** argv) {
    if (argc != 3) {
        fprintf(stderr, "set: must be set varName value\n");
        return 127;
    }

    // Deep-copy into heap storage so it survives reuse of the input buffer.
    char *k = Malloc(strlen(argv[1]) + 1);
    strcpy(k, argv[1]);

    char *v = Malloc(strlen(argv[2]) + 1);
    strcpy(v, argv[2]);
    hash_set(vars, k, v);
    return 0;
}


int builtin_exit(int argc, char **argv) {
    (void)argc;
    (void)argv;
    exit(0);
}

struct {
    char *name;
    builtin_func func;
} builtins[] = {
    {"exec", builtin_exec},
    {"if", builtin_if},
    {"while", builtin_while},
    {"set", builtin_set},
    {"exit", builtin_exit},
    {0, 0}
};

// --- Execution ---

void runcmd(struct cmd *cmd) {
    int p[2];
    struct backcmd *bcmd;
    struct execcmd *ecmd;
    struct listcmd *lcmd;
    struct pipecmd *pcmd;
    struct redircmd *rcmd;

    if (cmd == 0) exit(0);

    switch (cmd->type) {
    default: PANIC("runcmd");

    case EXEC:
        ecmd = (struct execcmd *)cmd;
        if (ecmd->argv[0] == 0) exit(0);

        for (int i = 0; ecmd->argv[i]; i++) {
            ecmd->argv[i] = expand_vars(ecmd->argv[i]);
        }

        // 1. Check for Built-ins
        for (int i = 0; builtins[i].name; i++) {
            if (strcmp(ecmd->argv[0], builtins[i].name) == 0) {
                // Determine argc
                int argc = 0;
                while(ecmd->argv[argc]) argc++;
                
                // Run builtin and exit with its return code
                exit(builtins[i].func(argc, ecmd->argv));
            }
        }

        // 2. Fallback to Execv
        execv(ecmd->argv[0], ecmd->argv);
        fprintf(stderr, "exec %s failed\n", ecmd->argv[0]);
        break;

    case REDIR:
        rcmd = (struct redircmd *)cmd;
        close(rcmd->fd);
        if (open(rcmd->file, rcmd->mode) < 0) {
            fprintf(stderr, "open %s failed\n", rcmd->file);
            exit(1);
        }
        runcmd(rcmd->cmd);
        break;

    case LIST:
        lcmd = (struct listcmd *)cmd;
        if (fork1() == 0)
            runcmd(lcmd->left);
        wait(NULL);
        runcmd(lcmd->right);
        break;

    case PIPE:
        pcmd = (struct pipecmd *)cmd;
        if (pipe(p) < 0) PANIC("pipe");
        if (fork1() == 0) {
            close(1); dup(p[1]); close(p[0]); close(p[1]);
            runcmd(pcmd->left);
        }
        if (fork1() == 0) {
            close(0); dup(p[0]); close(p[0]); close(p[1]);
            runcmd(pcmd->right);
        }
        close(p[0]); close(p[1]);
        wait(NULL); wait(NULL);
        break;

    case BACK:
        bcmd = (struct backcmd *)cmd;
        if (fork1() == 0)
            runcmd(bcmd->cmd);
        break;
    }
    exit(0);
}

static int wait_status(int pid) {
    int status = 0;
    if (waitpid(pid, &status, 0) < 0) return 1;
    if (WIFEXITED(status)) return WEXITSTATUS(status);
    return 1;
}

static int run_exec_builtin(struct execcmd *ecmd) {
    if (ecmd->argv[0] == 0) return 0;
    for (int i = 0; builtins[i].name; i++) {
        if (strcmp(ecmd->argv[0], builtins[i].name) == 0) {
            int argc = 0;
            while (ecmd->argv[argc]) argc++;
            return builtins[i].func(argc, ecmd->argv);
        }
    }
    return -1;
}

int runcmd_shell(struct cmd *cmd) {
    int p[2];
    struct backcmd *bcmd;
    struct execcmd *ecmd;
    struct listcmd *lcmd;
    struct pipecmd *pcmd;
    struct redircmd *rcmd;

    if (cmd == 0) return 0;

    switch (cmd->type) {
    default:
        PANIC("runcmd_shell");
        return 1;

    case EXEC: {
        ecmd = (struct execcmd *)cmd;
        for (int i = 0; ecmd->argv[i]; i++) {
            ecmd->argv[i] = expand_vars(ecmd->argv[i]);
        }
        int builtin_status = run_exec_builtin(ecmd);
        if (builtin_status >= 0) return builtin_status;

        int pid = fork1();
        if (pid == 0) {
            execv(ecmd->argv[0], ecmd->argv);
            fprintf(stderr, "exec %s failed\n", ecmd->argv[0]);
            exit(1);
        }
        return wait_status(pid);
    }

    case REDIR: {
        rcmd = (struct redircmd *)cmd;
        int saved = dup(rcmd->fd);
        if (saved < 0) return 1;
        close(rcmd->fd);
        if (open(rcmd->file, rcmd->mode) < 0) {
            fprintf(stderr, "open %s failed\n", rcmd->file);
            close(saved);
            return 1;
        }
        int status = runcmd_shell(rcmd->cmd);
        close(rcmd->fd);
        dup(saved);
        close(saved);
        return status;
    }

    case LIST:
        lcmd = (struct listcmd *)cmd;
        runcmd_shell(lcmd->left);
        return runcmd_shell(lcmd->right);

    case PIPE: {
        pcmd = (struct pipecmd *)cmd;
        if (pipe(p) < 0) PANIC("pipe");
        if (fork1() == 0) {
            close(1); dup(p[1]); close(p[0]); close(p[1]);
            runcmd(pcmd->left);
        }
        if (fork1() == 0) {
            close(0); dup(p[0]); close(p[0]); close(p[1]);
            runcmd(pcmd->right);
        }
        close(p[0]); close(p[1]);
        wait(NULL); wait(NULL);
        return 0;
    }

    case BACK:
        bcmd = (struct backcmd *)cmd;
        if (fork1() == 0)
            runcmd(bcmd->cmd);
        return 0;
    }
}

// --- Parsing ---

char whitespace[] = " \t\r\n\v";
char symbols[] = "<|>&;";

// New tokenizer that supports { blocks }
int gettoken(char **ps, char *es, char **q, char **eq) {
    char *s;
    int ret;

    s = *ps;
    while (s < es && strchr(whitespace, *s)) s++;
    if (q) *q = s;
    ret = *s;
    
    switch (*s) {
    case 0: break;
    case '|': case ';': case '&': case '<':
        s++; break;
    case '>':
        s++;
        if (*s == '>') { ret = '+'; s++; }
        break;
    
    // Support for Tcl-style blocks { ... }
    case '{':
        if (q) *q = s + 1; // Start of content (skip {)
        int depth = 1;
        s++;
        while (s < es && depth > 0) {
            if (*s == '{') depth++;
            if (*s == '}') depth--;
            if (depth > 0) s++;
        }
        // At this point s points to the closing }
        if (eq) *eq = s; 
        if (s < es) s++; // Eat the closing }
        ret = 'a'; // Treat as alphanumeric argument
        break;

    default:
        ret = 'a';
        while (s < es && !strchr(whitespace, *s) && !strchr(symbols, *s))
            s++;
        break;
    }
    
    if (eq && ret != 'a') *eq = s; // Only set eq here if not block/alpha
    if (eq && ret == 'a' && *(*ps) != '{') *eq = s; // Standard word

    while (s < es && strchr(whitespace, *s)) s++;
    *ps = s;
    return ret;
}

int peek(char **ps, char *es, char *toks) {
    char *s = *ps;
    while (s < es && strchr(whitespace, *s)) s++;
    *ps = s;
    return *s && strchr(toks, *s);
}

char *expand_vars(const char *s) {
    size_t i = 0;
    size_t out_len = 0;

    while (s[i]) {
        if (s[i] != '$') {
            out_len++;
            i++;
            continue;
        }
        size_t name_start = i + 1;
        size_t name_len = 0;
        while (s[name_start + name_len] &&
               (isalnum((unsigned char)s[name_start + name_len]) ||
                s[name_start + name_len] == '_')) {
            name_len++;
        }

        if (name_len == 0) {
            out_len++;
            i++;
            continue;
        }

        char *name = Malloc(name_len + 1);
        memcpy(name, s + name_start, name_len);
        name[name_len] = 0;
        Entry *e = hash_get(vars, name);
        if (e && e->value) out_len += strlen((char *)e->value);
        else {
            fprintf(stderr, "variable substitution failed");
            exit(1);
        }
        i = name_start + name_len;
    }
    char *out = Malloc(out_len + 1);
    size_t oi = 0;
    i = 0;
    while (s[i]) {
        if (s[i] != '$') {
            out[oi++] = s[i++];
            continue;
        }
        out[oi] = 0;

        size_t name_start = i + 1;
        size_t name_len = 0;
        while (s[name_start + name_len] &&
               (isalnum((unsigned char)s[name_start + name_len]) ||
                s[name_start + name_len] == '_')) {
            name_len++;
        }

        if (name_len == 0) {
            out[oi++] = s[i++];
            continue;
        }

        char *name = Malloc(name_len + 1);
        memcpy(name, s + name_start, name_len);
        name[name_len] = 0;
        Entry *e = hash_get(vars, name);
        const char *val = e && e->value ? (char *)e->value : "";
        size_t vlen = strlen(val);
        memcpy(out + oi, val, vlen);
        oi += vlen;
        i = name_start + name_len;
    }
    out[oi] = 0;
    return out;
}

// Struct Constructors (Unchanged)
struct cmd *execcmd(void) {
    struct execcmd *cmd = Malloc(sizeof(*cmd));
    memset(cmd, 0, sizeof(*cmd));
    cmd->type = EXEC;
    return (struct cmd *)cmd;
}
struct cmd *redircmd(struct cmd *subcmd, char *file, char *efile, int mode, int fd) {
    struct redircmd *cmd = Malloc(sizeof(*cmd));
    memset(cmd, 0, sizeof(*cmd));
    cmd->type = REDIR; cmd->cmd = subcmd; cmd->file = file; cmd->efile = efile;
    cmd->mode = mode; cmd->fd = fd;
    return (struct cmd *)cmd;
}
struct cmd *pipecmd(struct cmd *left, struct cmd *right) {
    struct pipecmd *cmd = Malloc(sizeof(*cmd));
    memset(cmd, 0, sizeof(*cmd));
    cmd->type = PIPE; cmd->left = left; cmd->right = right;
    return (struct cmd *)cmd;
}
struct cmd *listcmd(struct cmd *left, struct cmd *right) {
    struct listcmd *cmd = Malloc(sizeof(*cmd));
    memset(cmd, 0, sizeof(*cmd));
    cmd->type = LIST; cmd->left = left; cmd->right = right;
    return (struct cmd *)cmd;
}
struct cmd *backcmd(struct cmd *subcmd) {
    struct backcmd *cmd = Malloc(sizeof(*cmd));
    memset(cmd, 0, sizeof(*cmd));
    cmd->type = BACK; cmd->cmd = subcmd;
    return (struct cmd *)cmd;
}

// Recursive Descent Parsers
struct cmd *parseline(char **, char *);
struct cmd *parsepipe(char **, char *);
struct cmd *parseexec(char **, char *);
struct cmd *nulterminate(struct cmd *);

struct cmd *parsecmd(char *s) {
    char *es = s + strlen(s);
    struct cmd *cmd = parseline(&s, es);
    peek(&s, es, "");
    if (s != es) PANIC("syntax leftovers");
    nulterminate(cmd);
    return cmd;
}

struct cmd *parseline(char **ps, char *es) {
    struct cmd *cmd = parsepipe(ps, es);
    while (peek(ps, es, "&")) {
        gettoken(ps, es, 0, 0);
        cmd = backcmd(cmd);
    }
    if (peek(ps, es, ";")) {
        gettoken(ps, es, 0, 0);
        cmd = listcmd(cmd, parseline(ps, es));
    }
    return cmd;
}

struct cmd *parsepipe(char **ps, char *es) {
    struct cmd *cmd = parseexec(ps, es);
    if (peek(ps, es, "|")) {
        gettoken(ps, es, 0, 0);
        cmd = pipecmd(cmd, parsepipe(ps, es));
    }
    return cmd;
}

struct cmd *parseredirs(struct cmd *cmd, char **ps, char *es) {
    int tok; char *q, *eq;
    while (peek(ps, es, "<>")) {
        tok = gettoken(ps, es, 0, 0);
        if (gettoken(ps, es, &q, &eq) != 'a') PANIC("missing file");
        switch (tok) {
        case '<': cmd = redircmd(cmd, q, eq, O_RDONLY, 0); break;
        case '>': cmd = redircmd(cmd, q, eq, O_WRONLY | O_CREAT, 1); break;
        case '+': cmd = redircmd(cmd, q, eq, O_WRONLY | O_CREAT, 1); break;
        }
    }
    return cmd;
}

struct cmd *parseexec(char **ps, char *es) {
    char *q, *eq;
    int tok, argc = 0;
    struct execcmd *cmd;
    struct cmd *ret = execcmd();
    cmd = (struct execcmd *)ret;

    ret = parseredirs(ret, ps, es);
    while (!peek(ps, es, "|)&;")) {
        if ((tok = gettoken(ps, es, &q, &eq)) == 0) break;
        if (tok != 'a') PANIC("syntax");
        cmd->argv[argc] = q;
        cmd->eargv[argc] = eq;
        argc++;
        if (argc >= MAXARGS) PANIC("too many args");
        ret = parseredirs(ret, ps, es);
    }
    cmd->argv[argc] = 0;
    cmd->eargv[argc] = 0;
    return ret;
}

struct cmd *nulterminate(struct cmd *cmd) {
    int i;
    struct backcmd *bcmd;
    struct execcmd *ecmd;
    struct listcmd *lcmd;
    struct pipecmd *pcmd;
    struct redircmd *rcmd;

    if (cmd == 0) return 0;

    switch (cmd->type) {
    case EXEC:
        ecmd = (struct execcmd *)cmd;
        for (i = 0; ecmd->argv[i]; i++) *ecmd->eargv[i] = 0;
        break;
    case REDIR:
        rcmd = (struct redircmd *)cmd;
        nulterminate(rcmd->cmd);
        *rcmd->efile = 0;
        break;
    case PIPE:
        pcmd = (struct pipecmd *)cmd;
        nulterminate(pcmd->left);
        nulterminate(pcmd->right);
        break;
    case LIST:
        lcmd = (struct listcmd *)cmd;
        nulterminate(lcmd->left);
        nulterminate(lcmd->right);
        break;
    case BACK:
        bcmd = (struct backcmd *)cmd;
        nulterminate(bcmd->cmd);
        break;
    }
    return cmd;
}

int fork1(void) {
    int pid = fork();
    if (pid == -1) PANIC("fork");
    return pid;
}

int main(void) {
    vars = hash_init(NBUCKETS);
    static char buf[100];
    int fd;
    while ((fd = open("console", O_RDWR)) >= 0) {
        if (fd >= 3) { close(fd); break; }
    }
    
    // Read and run input commands.
    while (1) {
        fprintf(stderr, "$ ");
        memset(buf, 0, sizeof(buf));
        if (fgets(buf, sizeof(buf), stdin) == 0) break;
        if (buf[0] == 'c' && buf[1] == 'd' && buf[2] == ' ') {
            buf[strlen(buf) - 1] = 0; 
            if (chdir(buf + 3) < 0) fprintf(stderr, "cannot cd %s\n", buf + 3);
            continue;
        }
        runcmd_shell(parsecmd(buf));
    }
}
