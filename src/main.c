#include <ctype.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "db/bindings.h"
#include "db/db.h"
#include "lisp/builtins.h"
#include "lisp/eval.h"
#include "lisp/printer.h"
#include "lisp/reader.h"
#include "lisp/value.h"

#define PARENDB_VERSION "0.2.0"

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

static Database *g_db = NULL;
static char g_tmp[64] = "";

static void cleanup(void) {
    if (g_db) {
        db_close(g_db);
        g_db = NULL;
    }
    if (g_tmp[0] != '\0') {
        char journal[80];
        unlink(g_tmp);
        snprintf(journal, sizeof journal, "%s-journal", g_tmp);
        unlink(journal);
        g_tmp[0] = '\0';
    }
}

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

static bool is_exit_command(const char *buf, size_t len) {
    size_t start = 0;
    while (start < len && isspace((unsigned char)buf[start])) {
        start++;
    }
    size_t end = len;
    while (end > start && isspace((unsigned char)buf[end - 1])) {
        end--;
    }
    const char *p = buf + start;
    size_t n = end - start;
    return (n == 4 && (memcmp(p, "exit", 4) == 0 || memcmp(p, "quit", 4) == 0)) ||
           (n == 5 && (memcmp(p, ".exit", 5) == 0 || memcmp(p, ".quit", 5) == 0));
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

static int repl(Lisp *L, const char *db_label) {
    bool tty = isatty(STDIN_FILENO) != 0;
    char *buf = NULL;
    size_t len = 0;
    size_t cap = 0;
    char line[4096];
    if (tty) {
        printf("parendb %s - database: %s - type (exit), exit or Ctrl-D to quit\n",
               PARENDB_VERSION, db_label);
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
        bool fresh = len == 0;
        memcpy(buf + len, line, n + 1);
        len += n;
        if (fresh && is_exit_command(buf, len)) {
            len = 0;
            break;
        }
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

static void usage(FILE *out) {
    fputs("usage: parendb [--db FILE] [-e EXPR] [script.lisp]\n"
          "       parendb --version | --help\n",
          out);
}

int main(int argc, char **argv) {
    const char *db_path = NULL;
    const char *expr = NULL;
    const char *script = NULL;
    for (int i = 1; i < argc; i++) {
        const char *arg = argv[i];
        if (strcmp(arg, "--version") == 0) {
            printf("parendb %s\n", PARENDB_VERSION);
            return 0;
        }
        if (strcmp(arg, "--help") == 0 || strcmp(arg, "-h") == 0) {
            usage(stdout);
            return 0;
        }
        if (strcmp(arg, "--db") == 0 && i + 1 < argc) {
            db_path = argv[++i];
            continue;
        }
        if (strcmp(arg, "-e") == 0 && i + 1 < argc) {
            expr = argv[++i];
            continue;
        }
        if (arg[0] == '-' && arg[1] != '\0') {
            usage(stderr);
            return 2;
        }
        if (script) {
            usage(stderr);
            return 2;
        }
        script = arg;
    }

    atexit(cleanup);
    bool temporary = db_path == NULL;
    if (temporary) {
        snprintf(g_tmp, sizeof g_tmp, "/tmp/parendb-XXXXXX");
        int fd = mkstemp(g_tmp);
        if (fd < 0) {
            fprintf(stderr, "parendb: cannot create a temporary database\n");
            g_tmp[0] = '\0';
            return 1;
        }
        close(fd);
        db_path = g_tmp;
    }

    char err[256];
    g_db = db_open(db_path, 0, err, sizeof err);
    if (!g_db) {
        fprintf(stderr, "parendb: %s\n", err);
        return 1;
    }

    Lisp *L = lisp_new();
    lisp_install_builtins(L);
    lisp_intern(L, "quit")->u.sym.global = lisp_intern(L, "exit")->u.sym.global;
    if (!db_install_bindings(L, g_db, err, sizeof err)) {
        fprintf(stderr, "parendb: warning: %s\n", err);
    }
    lisp_gc(L);

    int rc = 0;
    if (script) {
        rc = run_file(L, script);
    }
    if (expr && rc == 0) {
        rc = run_source(L, expr, strlen(expr), true, "-e");
    }
    if (!script && !expr) {
        rc = repl(L, temporary ? "(temporary)" : db_path);
    }
    lisp_free(L);
    cleanup();
    return rc;
}
