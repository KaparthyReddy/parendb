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
    Value *pair = lookup_pair(env, sym);
    if (pair) {
        return pair->u.cons.cdr;
    }
    if (sym->u.sym.global) {
        return sym->u.sym.global;
    }
    lisp_throw(L, "unbound variable: %s", sym->u.sym.name);
}

static void check_params(Lisp *L, Value *params) {
    Value *p = params;
    while (p->type == V_CONS) {
        Value *name = p->u.cons.car;
        if (name->type != V_SYM) {
            lisp_throw(L, "lambda: parameter must be a symbol");
        }
        if (name == L->s_rest) {
            Value *after = p->u.cons.cdr;
            if (after->type != V_CONS || after->u.cons.car->type != V_SYM ||
                after->u.cons.cdr != L->nil) {
                lisp_throw(L, "lambda: &rest must be followed by exactly one symbol");
            }
            return;
        }
        p = p->u.cons.cdr;
    }
    if (p != L->nil) {
        lisp_throw(L, "lambda: malformed parameter list");
    }
}

static Value *make_lambda(Lisp *L, Value *name, Value *params, Value *body, Value *env) {
    check_params(L, params);
    Value *f = lisp_alloc(L, V_LAMBDA);
    f->u.lambda.name = name;
    f->u.lambda.params = params;
    f->u.lambda.body = body;
    f->u.lambda.env = env;
    return f;
}

static LISP_NORETURN void arity_error(Lisp *L, Value *fn) {
    const char *name = fn->u.lambda.name ? fn->u.lambda.name->u.sym.name : "lambda";
    lisp_throw(L, "%s: wrong number of arguments", name);
}

static Value *bind_params(Lisp *L, Value *fn, Value *args) {
    Value *env = fn->u.lambda.env;
    Value *p = fn->u.lambda.params;
    Value *a = args;
    while (p->type == V_CONS) {
        Value *name = p->u.cons.car;
        if (name == L->s_rest) {
            Value *rest_name = p->u.cons.cdr->u.cons.car;
            env = push_binding(L, env, rest_name, a);
            a = L->nil;
            break;
        }
        if (a->type != V_CONS) {
            arity_error(L, fn);
        }
        env = push_binding(L, env, name, a->u.cons.car);
        a = a->u.cons.cdr;
        p = p->u.cons.cdr;
    }
    if (a != L->nil) {
        arity_error(L, fn);
    }
    return env;
}

static Value *eval_seq_prefix(Lisp *L, Value *body, Value *env) {
    if (body->type != V_CONS) {
        return L->nil;
    }
    while (body->u.cons.cdr->type == V_CONS) {
        lisp_eval(L, body->u.cons.car, env);
        body = body->u.cons.cdr;
    }
    return body->u.cons.car;
}

static Value *eval_args(Lisp *L, Value *args, Value *env) {
    Value *rev = L->nil;
    while (args->type == V_CONS) {
        rev = lisp_cons(L, lisp_eval(L, args->u.cons.car, env), rev);
        args = args->u.cons.cdr;
    }
    if (args != L->nil) {
        lisp_throw(L, "malformed argument list");
    }
    return lisp_reverse(L, rev);
}

static Value *call_function(Lisp *L, Value *fn, Value *args) {
    if (fn->type == V_BUILTIN) {
        if (fn->u.builtin.fexpr) {
            lisp_throw(L, "%s: special form cannot be used as a value", fn->u.builtin.name);
        }
        long n = lisp_list_length(L, args);
        if (n < fn->u.builtin.min_args ||
            (fn->u.builtin.max_args >= 0 && n > fn->u.builtin.max_args)) {
            lisp_throw(L, "%s: wrong number of arguments (got %ld)", fn->u.builtin.name, n);
        }
        return fn->u.builtin.fn(L, args);
    }
    throw_value(L, "not a function", fn);
}

static bool is_special(const Lisp *L, const Value *s) {
    return s == L->s_quote || s == L->s_if || s == L->s_cond || s == L->s_define ||
           s == L->s_defproc || s == L->s_set || s == L->s_lambda || s == L->s_let ||
           s == L->s_letstar || s == L->s_begin || s == L->s_and || s == L->s_or ||
           s == L->s_when || s == L->s_unless || s == L->s_while;
}

static Value *eval_special(Lisp *L, Value *head, Value *form, Value **pexpr, Value **penv) {
    Value *env = *penv;
    Value *rest = form->u.cons.cdr;

    if (head == L->s_quote) {
        syntax_check(L, form, 1, 1);
        return rest->u.cons.car;
    }

    if (head == L->s_if) {
        syntax_check(L, form, 2, 3);
        Value *test = lisp_eval(L, rest->u.cons.car, env);
        Value *branches = rest->u.cons.cdr;
        if (lisp_truthy(L, test)) {
            *pexpr = branches->u.cons.car;
            return NULL;
        }
        if (branches->u.cons.cdr == L->nil) {
            return L->nil;
        }
        *pexpr = branches->u.cons.cdr->u.cons.car;
        return NULL;
    }

    if (head == L->s_cond) {
        for (Value *clauses = rest; clauses->type == V_CONS; clauses = clauses->u.cons.cdr) {
            Value *clause = clauses->u.cons.car;
            if (clause->type != V_CONS) {
                lisp_throw(L, "cond: clause must be a list");
            }
            Value *cond_test = clause->u.cons.car;
            Value *val = cond_test == L->s_else ? L->sym_t : lisp_eval(L, cond_test, env);
            if (!lisp_truthy(L, val)) {
                continue;
            }
            Value *clause_body = clause->u.cons.cdr;
            if (clause_body == L->nil) {
                return val;
            }
            *pexpr = eval_seq_prefix(L, clause_body, env);
            return NULL;
        }
        return L->nil;
    }

    if (head == L->s_define) {
        syntax_check(L, form, 2, -1);
        reject_if_pure(L);
        Value *target = rest->u.cons.car;
        Value *name = NULL;
        Value *value = NULL;
        if (target->type == V_CONS) {
            name = target->u.cons.car;
            if (name->type != V_SYM) {
                lisp_throw(L, "define: name must be a symbol");
            }
            value = make_lambda(L, name, target->u.cons.cdr, rest->u.cons.cdr, env);
        } else {
            if (target->type != V_SYM) {
                lisp_throw(L, "define: name must be a symbol");
            }
            if (rest->u.cons.cdr->u.cons.cdr != L->nil) {
                lisp_throw(L, "bad syntax in define");
            }
            name = target;
            value = lisp_eval(L, rest->u.cons.cdr->u.cons.car, env);
            if (value->type == V_LAMBDA && value->u.lambda.name == NULL) {
                value->u.lambda.name = name;
            }
        }
        name->u.sym.global = value;
        return name;
    }

    if (head == L->s_defproc) {
        syntax_check(L, form, 3, -1);
        reject_if_pure(L);
        Value *name = rest->u.cons.car;
        if (name->type != V_SYM) {
            lisp_throw(L, "defproc: name must be a symbol");
        }
        Value *params = rest->u.cons.cdr->u.cons.car;
        Value *body = rest->u.cons.cdr->u.cons.cdr;
        Value *value = make_lambda(L, name, params, body, env);
        name->u.sym.global = value;
        if (L->proc_hook) {
            L->proc_hook(L, name, params, body, L->proc_hook_ud);
        }
        return name;
    }

    if (head == L->s_set) {
        syntax_check(L, form, 2, 2);
        reject_if_pure(L);
        Value *sym = rest->u.cons.car;
        if (sym->type != V_SYM) {
            lisp_throw(L, "set!: target must be a symbol");
        }
        Value *val = lisp_eval(L, rest->u.cons.cdr->u.cons.car, env);
        Value *pair = lookup_pair(env, sym);
        if (pair) {
            pair->u.cons.cdr = val;
        } else if (sym->u.sym.global) {
            sym->u.sym.global = val;
        } else {
            lisp_throw(L, "set!: unbound variable: %s", sym->u.sym.name);
        }
        return val;
    }

    if (head == L->s_lambda) {
        syntax_check(L, form, 2, -1);
        return make_lambda(L, NULL, rest->u.cons.car, rest->u.cons.cdr, env);
    }

    if (head == L->s_let || head == L->s_letstar) {
        syntax_check(L, form, 2, -1);
        bool sequential = head == L->s_letstar;
        Value *bindings = rest->u.cons.car;
        if (bindings != L->nil && bindings->type != V_CONS) {
            lisp_throw(L, "let: malformed binding list");
        }
        Value *new_env = env;
        for (Value *bl = bindings; bl->type == V_CONS; bl = bl->u.cons.cdr) {
            Value *binding = bl->u.cons.car;
            if (binding->type != V_CONS || binding->u.cons.car->type != V_SYM ||
                binding->u.cons.cdr->type != V_CONS || binding->u.cons.cdr->u.cons.cdr != L->nil) {
                lisp_throw(L, "let: malformed binding");
            }
            Value *val = lisp_eval(L, binding->u.cons.cdr->u.cons.car, sequential ? new_env : env);
            new_env = push_binding(L, new_env, binding->u.cons.car, val);
        }
        *penv = new_env;
        *pexpr = eval_seq_prefix(L, rest->u.cons.cdr, new_env);
        return NULL;
    }

    if (head == L->s_begin) {
        syntax_check(L, form, 0, -1);
        *pexpr = eval_seq_prefix(L, rest, env);
        return NULL;
    }

    if (head == L->s_and) {
        syntax_check(L, form, 0, -1);
        if (rest == L->nil) {
            return L->sym_t;
        }
        Value *forms = rest;
        while (forms->u.cons.cdr->type == V_CONS) {
            Value *v = lisp_eval(L, forms->u.cons.car, env);
            if (!lisp_truthy(L, v)) {
                return v;
            }
            forms = forms->u.cons.cdr;
        }
        *pexpr = forms->u.cons.car;
        return NULL;
    }

    if (head == L->s_or) {
        syntax_check(L, form, 0, -1);
        if (rest == L->nil) {
            return L->nil;
        }
        Value *forms = rest;
        while (forms->u.cons.cdr->type == V_CONS) {
            Value *v = lisp_eval(L, forms->u.cons.car, env);
            if (lisp_truthy(L, v)) {
                return v;
            }
            forms = forms->u.cons.cdr;
        }
        *pexpr = forms->u.cons.car;
        return NULL;
    }

    if (head == L->s_when || head == L->s_unless) {
        syntax_check(L, form, 1, -1);
        Value *test = lisp_eval(L, rest->u.cons.car, env);
        bool run = lisp_truthy(L, test);
        if (head == L->s_unless) {
            run = !run;
        }
        if (!run) {
            return L->nil;
        }
        *pexpr = eval_seq_prefix(L, rest->u.cons.cdr, env);
        return NULL;
    }

    if (head == L->s_while) {
        syntax_check(L, form, 1, -1);
        while (lisp_truthy(L, lisp_eval(L, rest->u.cons.car, env))) {
            for (Value *b = rest->u.cons.cdr; b->type == V_CONS; b = b->u.cons.cdr) {
                lisp_eval(L, b->u.cons.car, env);
            }
        }
        return L->nil;
    }

    lisp_throw(L, "unknown special form: %s", head->u.sym.name);
}

static Value *eval_inner(Lisp *L, Value *expr, Value *env) {
    for (;;) {
        if (expr->type == V_SYM) {
            return eval_symbol(L, expr, env);
        }
        if (expr->type != V_CONS) {
            return expr;
        }
        Value *head = expr->u.cons.car;
        Value *rest = expr->u.cons.cdr;
        if (head->type == V_SYM && is_special(L, head)) {
            Value *result = eval_special(L, head, expr, &expr, &env);
            if (result) {
                return result;
            }
            continue;
        }
        Value *fn = lisp_eval(L, head, env);
        if (fn->type == V_BUILTIN && fn->u.builtin.fexpr) {
            return fn->u.builtin.fexpr(L, rest, env);
        }
        Value *args = eval_args(L, rest, env);
        if (fn->type == V_LAMBDA) {
            env = bind_params(L, fn, args);
            expr = eval_seq_prefix(L, fn->u.lambda.body, env);
            continue;
        }
        return call_function(L, fn, args);
    }
}

Value *lisp_eval(Lisp *L, Value *expr, Value *env) {
    if (L->eval_depth >= LISP_MAX_DEPTH) {
        lisp_throw(L, "recursion too deep (limit %d)", LISP_MAX_DEPTH);
    }
    L->eval_depth++;
    Value *result = eval_inner(L, expr, env);
    L->eval_depth--;
    return result;
}

Value *lisp_apply(Lisp *L, Value *fn, Value *args) {
    if (fn->type == V_LAMBDA) {
        Value *env = bind_params(L, fn, args);
        Value *last = eval_seq_prefix(L, fn->u.lambda.body, env);
        return lisp_eval(L, last, env);
    }
    return call_function(L, fn, args);
}

typedef struct {
    const char *src;
    Value *result;
} EvalJob;

static void eval_string_thunk(Lisp *L, void *ud) {
    EvalJob *job = ud;
    Reader r;
    reader_init(&r, job->src, strlen(job->src));
    Value *result = L->nil;
    Value *form = NULL;
    while ((form = reader_next(L, &r)) != NULL) {
        result = lisp_eval(L, form, L->nil);
    }
    job->result = result;
}

bool lisp_eval_string(Lisp *L, const char *src, Value **out) {
    EvalJob job = {src, L->nil};
    bool ok = lisp_run(L, eval_string_thunk, &job);
    *out = ok ? job.result : NULL;
    return ok;
}
