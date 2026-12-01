#include "lisp/eval.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "lisp/printer.h"
#include "lisp/reader.h"

#ifndef LISP_MAX_DEPTH
#define LISP_MAX_DEPTH 5000
#endif

static LISP_NORETURN void throw_value(Lisp *L, const char *prefix, Value *v) {
    char *s = lisp_to_string(L, v, true);
    char buf[96];
    snprintf(buf, sizeof buf, "%s", s);
    free(s);
    lisp_throw(L, "%s: %s", prefix, buf);
}

static void reject_if_pure(Lisp *L) {
    if (L->pure) {
        lisp_throw(L, "side effects are not allowed here");
    }
}

static void syntax_check(Lisp *L, Value *form, long min, long max) {
    long n = lisp_list_length(L, form->u.cons.cdr);
    if (n < 0 || n < min || (max >= 0 && n > max)) {
        lisp_throw(L, "bad syntax in %s", form->u.cons.car->u.sym.name);
    }
}

static Value *push_binding(Lisp *L, Value *env, Value *sym, Value *val) {
    return lisp_cons(L, lisp_cons(L, sym, val), env);
}

static Value *lookup_pair(Value *env, Value *sym) {
    for (; env->type == V_CONS; env = env->u.cons.cdr) {
        Value *pair = env->u.cons.car;
        if (pair->u.cons.car == sym) {
            return pair;
        }
    }
    return NULL;
}

static Value *eval_symbol(Lisp *L, Value *sym, Value *env) {
    if (sym->u.sym.len > 0 && sym->u.sym.name[0] == ':') {
        return sym;
    }
    Value *pair = lookup
