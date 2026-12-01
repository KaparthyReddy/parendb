#include "lisp/value.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void *xcalloc(size_t n, size_t size) {
    void *p = calloc(n ? n : 1, size ? size : 1);
    if (!p) {
        fputs("parendb: out of memory\n", stderr);
        abort();
    }
    return p;
}

static char *dup_n(const char *s, size_t len) {
    char *p = xcalloc(len + 1, 1);
    if (s && len) {
        memcpy(p, s, len);
    }
    return p;
}

static uint32_t hash_name(const char *s, size_t len) {
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < len; i++) {
        h ^= (unsigned char)s[i];
        h *= 16777619u;
    }
    return h;
}

Lisp *lisp_new(void) {
    Lisp *L = xcalloc(1, sizeof *L);
    Value *nil = xcalloc(1, sizeof *nil);
    nil->type = V_NIL;
    L->nil = nil;
    L->sym_t = lisp_intern(L, "t");
    L->sym_t->u.sym.global = L->sym_t;
    L->s_quote = lisp_intern(L, "quote");
    L->s_if = lisp_intern(L, "if");
    L->s_cond = lisp_intern(L, "cond");
    L->s_else = lisp_intern(L, "else");
    L->s_define = lisp_intern(L, "define");
    L->s_defproc = lisp_intern(L, "defproc");
    L->s_set = lisp_intern(L, "set!");
    L->s_lambda = lisp_intern(L, "lambda");
    L->s_let = lisp_intern(L, "let");
    L->s_letstar = lisp_intern(L, "let*");
    L->s_begin = lisp_intern(L, "begin");
    L->s_and = lisp_intern(L, "and");
    L->s_or = lisp_intern(L, "or");
    L->s_when = lisp_intern(L, "when");
    L->s_unless = lisp_intern(L, "unless");
    L->s_while = lisp_intern(L, "while");
    L->s_rest = lisp_intern(L, "&rest");
    return L;
}

static void free_value(Value *v) {
    if (v->type == V_STR) {
        free(v->u.str.chars);
    }
    free(v);
}

void lisp_free(Lisp *L) {
    Value *v = L->objects;
    while (v) {
        Value *next = v->next;
        free_value(v);
        v = next;
    }
    for (size_t i = 0; i < LISP_SYM_BUCKETS; i++) {
        Value *s = L->buckets[i];
        while (s) {
            Value *next = s->u.sym.chain;
            free(s->u.sym.name);
            free(s);
            s = next;
        }
    }
    free(L->nil);
    free(L->roots);
    free(L);
}

static void mark(Value *v) {
    while (v && !v->marked) {
        v->marked = true;
        switch (v->type) {
        case V_CONS:
            mark(v->u.cons.car);
            v = v->u.cons.cdr;
            break;
        case V_LAMBDA:
            mark(v->u.lambda.params);
            mark(v->u.lambda.body);
            v = v->u.lambda.env;
            break;
        default:
            return;
        }
    }
}

void lisp_gc(Lisp *L) {
    for (size_t i = 0; i < LISP_SYM_BUCKETS; i++) {
        for (Value *s = L->buckets[i]; s; s = s->u.sym.chain) {
            mark(s->u.sym.global);
        }
    }
    for (size_t i = 0; i < L->root_count; i++) {
        mark(L->roots[i]);
    }
    Value **pp = &L->objects;
    while (*pp) {
        Value *v = *pp;
        if (v->marked) {
            v->marked = false;
            pp = &v->next;
        } else {
            *pp = v->next;
            free_value(v);
            L->object_count--;
        }
    }
}

Value *lisp_checkpoint(const Lisp *L) {
    return L->objects;
}

void lisp_rewind(Lisp *L, Value *checkpoint) {
    while (L->objects && L->objects != checkpoint) {
        Value *v = L->objects;
        L->objects = v->next;
        free_value(v);
        L->object_count--;
    }
}

void lisp_root_push(Lisp *L, Value *v) {
    if (L->root_count == L->root_cap) {
        size_t cap = L->root_cap ? L->root_cap * 2 : 16;
        Value **p = realloc(L->roots, cap * sizeof *p);
        if (!p) {
            fputs("parendb: out of memory\n", stderr);
            abort();
        }
        L->roots = p;
        L->root_cap = cap;
    }
    L->roots[L->root_count++] = v;
}

void lisp_root_pop(Lisp *L) {
    if (L->root_count > 0) {
        L->root_count--;
    }
}

Value *lisp_alloc(Lisp *L, ValueType type) {
    Value *v = xcalloc(1, sizeof *v);
    v->type = type;
    v->next = L->objects;
    L->objects = v;
    L->object_count++;
    return v;
}

Value *lisp_int(Lisp *L, int64_t i) {
    Value *v = lisp_alloc(L, V_INT);
    v->u.integer = i;
    return v;
}

Value *lisp_real(Lisp *L, double r) {
    Value *v = lisp_alloc(L, V_REAL);
    v->u.real = r;
    return v;
}

Value *lisp_str(Lisp *L, const char *s, size_t len) {
    Value *v = lisp_alloc(L, V_STR);
    v->u.str.chars = dup_n(s, len);
    v->u.str.len = len;
    return v;
}

Value *lisp_intern_n(Lisp *L, const char *name, size_t len) {
    uint32_t h = hash_name(name, len) % LISP_SYM_BUCKETS;
    for (Value *s = L->buckets[h]; s; s = s->u.sym.chain) {
        if (s->u.sym.len == len && memcmp(s->u.sym.name, name, len) == 0) {
            return s;
        }
    }
    Value *s = xcalloc(1, sizeof *s);
    s->type = V_SYM;
    s->u.sym.name = dup_n(name, len);
    s->u.sym.len = len;
    s->u.sym.global = NULL;
    s->u.sym.chain = L->buckets[h];
    L->buckets[h] = s;
    return s;
}

Value *lisp_intern(Lisp *L, const char *name) {
    return lisp_intern_n(L, name, strlen(name));
}

Value *lisp_cons(Lisp *L, Value *car, Value *cdr) {
    Value *v = lisp_alloc(L, V_CONS);
    v->u.cons.car = car;
    v->u.cons.cdr = cdr;
    return v;
}

Value *lisp_reverse(Lisp *L, Value *list) {
    Value *out = L->nil;
    while (list->type == V_CONS) {
        out = lisp_cons(L, list->u.cons.car, out);
        list = list->u.cons.cdr;
    }
    return out;
}

long lisp_list_length(const Lisp *L, const Value *list) {
    long n = 0;
    while (list->type == V_CONS) {
        n++;
        list = list->u.cons.cdr;
    }
    return list == L->nil ? n : -1;
}

bool lisp_equal(Lisp *L, Value *a, Value *b) {
    for (;;) {
        if (a == b) {
            return true;
        }
        if (a->type != b->type) {
            return false;
        }
        switch (a->type) {
        case V_INT:
            return a->u.integer == b->u.integer;
        case V_REAL:
            return a->u.real == b->u.real;
        case V_STR:
            return a->u.str.len == b->u.str.len &&
                   memcmp(a->u.str.chars, b->u.str.chars, a->u.str.len) == 0;
        case V_CONS:
            if (!lisp_equal(L, a->u.cons.car, b->u.cons.car)) {
                return false;
            }
            a = a->u.cons.cdr;
            b = b->u.cons.cdr;
            continue;
        default:
            return false;
        }
    }
}

void lisp_def_builtin(Lisp *L, const char *name, BuiltinFn fn, int min_args, int max_args) {
    Value *sym = lisp_intern(L, name);
    Value *b = lisp_alloc(L, V_BUILTIN);
    b->u.builtin.name = sym->u.sym.name;
    b->u.builtin.fn = fn;
    b->u.builtin.min_args = min_args;
    b->u.builtin.max_args = max_args;
    sym->u.sym.global = b;
}

void lisp_throw(Lisp *L, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(L->error, sizeof L->error, fmt, ap);
    va_end(ap);
    if (!L->catch_buf) {
        fprintf(stderr, "parendb: fatal: %s\n", L->error);
        abort();
    }
    longjmp(*L->catch_buf, 1);
}

bool lisp_run(Lisp *L, LispThunk fn, void *ud) {
    jmp_buf buf;
    jmp_buf *volatile prev = L->catch_buf;
    volatile size_t roots = L->root_count;
    volatile int depth = L->eval_depth;
    volatile int pure = L->pure;
    bool ok;
    L->error[0] = '\0';
    L->catch_buf = &buf;
    if (setjmp(buf) == 0) {
        fn(L, ud);
        ok = true;
    } else {
        L->root_count = roots;
        L->eval_depth = depth;
        L->pure = pure;
        ok = false;
    }
    L->catch_buf = prev;
    return ok;
}
