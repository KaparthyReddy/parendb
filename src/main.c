#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "lisp/builtins.h"
#include "lisp/eval.h"
#include "lisp/printer.h"
#include "lisp/reader.h"
#include "lisp/value.h"

#define PARENDB_VERSION "0.1.0"

typedef struct {
    Reader *reader;
    Value *form;
} ReadJob;

typedef struct {
    Value *form;
    Value *result;
} EvalJob;

typedef struct {
    const char *src;
    size_t len;
} ParseJob;

static void read_thunk(Lisp *L, void *ud) {
    ReadJob *job = ud;
    job->form = reader_next(L, job->reader);
}

static void eval_thunk(Lisp *L, void *ud) {
    EvalJob *job = ud;
    job->result = lisp_eval(L, job->form, L->nil);
}

static void parse_all_thunk(Lisp *L, void *ud) {
    ParseJob *job = ud;
    Reader r;
    reader_init(&r, job->src, job->len);
    while (reader_next(L, &r) != NULL) {
    }
}

static bool is_incomplete(Lisp *L, const char *src, size_t len) {
    ParseJob job = {src, len};
    if (lisp_run(L, parse_all_thunk, &job)) {
        return false;
    }
    return strstr(L->error, "unclosed") != NULL || strstr(L->error, "unexpected end") != NULL ||
           strstr(L->error, "unterminated") != NULL;
}

static int run_source(Lisp *L, const char *src, size_t len, bool print_results, const char *label) {
    Reader r;
    reader_init(&r, src, len);
    int form_no = 0;
    for (;;) {
        ReadJob rj = {&r, NULL};
        if (!lisp_run(L, read_thunk, &rj)) {
            fprintf(stderr, "%s: %s\n", label, L->error);
            return 1;
        }
        if (!rj.form) {
            break;
        }
        form_no++;
        EvalJob ej = {rj.form, L->nil};
        if (!lisp_run(L, eval_thunk, &ej)) {
            fprintf(stderr, "%s: error in form %d: %s\n", label, form_no, L->error);
            lisp_gc(L);
            return 1;
        }
        if (print_results && ej.result != L->nil) {
            lisp_print(L, ej.result, stdout, true);
            putchar('\n');
        }
        lisp_gc(L);
    }
    return 0;
}

static char *read_file(const char *path, size_t *len_out) {
    FILE *f = fopen(path, "rb");
    if (!f) {
        return NULL;
    }
    size_t cap = 4096;
    size_t len = 0;
    char *buf = malloc(cap);
    if (!buf) {
        fclose(f);
        return NULL;
    }
    size_t n = 0;
    while ((n = fread(buf + len, 1, cap - len - 1, f)) > 0) {
        len += n;
        if (cap - len < 2) {
            cap *= 2;
            char *grown = realloc(buf, cap);
            if (!grown) {
                free(buf);
                fclose(f);
                return NULL;
            }
            buf = grown;
        }
    }
    fclose(f);
    buf[len] = '\0';
    *len_out = len;
    return buf;
}

static int run_file(Lisp *L, const char *path) {
    size_t len = 0;
    char *src = read_file(path, &len);
    if (!src) {
        fprintf(stderr, "parendb: cannot read %s\n", path);
        return 1;
    }
    int rc = run_source(L, src, len, false, path);
    free(src);
    return rc;
}

static int repl(Lisp *L) {
    bool tty = isatty(STDIN_FILENO) != 0;
    char *buf = NULL;
    size_t len = 0;
    size_t cap = 0;
    char line[4096];
    if (tty) {
        printf("parendb %s - type (exit) to quit\n", PARENDB_VERSION);
    }
    for (;;) {
        if (tty) {
            fputs(len == 0 ? "parendb> " : "      .. ", stdout);
            fflush(stdout);
        }
        if (!fgets(line, sizeof line, stdin)) {
            break;
        }
        size_t n = strlen(line);
        if (len + n + 1 > cap) {
            cap = (len + n + 1) * 2;
            char *grown = realloc(buf, cap);
            if (!grown) {
                free(buf);
                return 1;
            }
            buf = grown;
        }
        memcpy(buf + len, line, n + 1);
        len += n;
        if (is_incomplete(L, buf, len)) {
            continue;
        }
        run_source(L, buf, len, true, "repl");
        len = 0;
    }
    if (len > 0) {
        run_source(L, buf, len, true, "repl");
    }
    free(buf);
    if (tty) {
        putchar('\n');
    }
    return 0;
}

static void usage(void) {
    fputs("usage: parendb [file.lisp | -e EXPR | --version | --help]\n", stderr);
}

int main(int argc, char **argv) {
    Lisp *L = lisp_new();
    lisp_install_builtins(L);
    int rc = 0;
    if (argc == 1) {
        rc = repl(L);
    } else if (strcmp(argv[1], "--version") == 0) {
        printf("parendb %s\n", PARENDB_VERSION);
    } else if (strcmp(argv[1], "--help") == 0) {
        usage();
    } else if (strcmp(argv[1], "-e") == 0 && argc >= 3) {
        rc = run_source(L, argv[2], strlen(argv[2]), true, "-e");
    } else if (argv[1][0] != '-') {
        rc = run_file(L, argv[1]);
    } else {
        usage();
        rc = 2;
    }
    lisp_free(L);
    return rc;
}
