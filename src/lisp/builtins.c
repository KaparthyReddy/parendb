#include "lisp/builtins.h"

#include <ctype.h>
#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "lisp/eval.h"
#include "lisp/printer.h"

#define ARG0(args) ((args)->u.cons.car)
#define ARG1(args) ((args)->u.cons.cdr->u.cons.car)
#define ARG2(args) ((args)->u.cons.cdr->u.cons.cdr->u.cons.car)

enum { CMP_EQ, CMP_LT, CMP_GT, CMP_LE, CMP_GE };

void lisp_write(Lisp *L, const char *s, size_t n) {
    if (L->write_fn) {
        L->write_fn(L->write_ud, s, n);
    } else {
        fwrite(s, 1, n, stdout);
    }
}

static LISP_NORETURN void throw_type(Lisp *L, const char *who, const char *want, Value *got) {
    char *s = lisp_to_string(L, got, true);
    char buf[64];
    snprintf(buf, sizeof buf, "%s", s);
    free(s);
    lisp_throw(L, "%s: expected %s, got %s", who, want, buf);
}

static bool is_num(const Value *v) {
    return v->type == V_INT || v->type == V_REAL;
}

static double as_real(const Value *v) {
    return v->type == V_INT ? (double)v->u.integer : v->u.real;
}

static int64_t wrap_neg(int64_t x) {
    return (int64_t)(0u - (uint64_t)x);
}

static int64_t need_int(Lisp *L, const char *who, Value *v) {
    if (v->type != V_INT) {
        throw_type(L, who, "integer", v);
    }
    return v->u.integer;
}

static Value *need_str(Lisp *L, const char *who, Value *v) {
    if (v->type != V_STR) {
        throw_type(L, who, "string", v);
    }
    return v;
}

static void need_num(Lisp *L, const char *who, Value *v) {
    if (!is_num(v)) {
        throw_type(L, who, "number", v);
    }
}

static void need_list(Lisp *L, const char *who, Value *v) {
    if (lisp_list_length(L, v) < 0) {
        throw_type(L, who, "list", v);
    }
}

static void write_value(Lisp *L, Value *v, bool readable) {
    char *s = lisp_to_string(L, v, readable);
    lisp_write(L, s, strlen(s));
    free(s);
}

static Value *arith(Lisp *L, Value *args, const char *who, char op) {
    bool real = false;
    for (Value *a = args; a->type == V_CONS; a = a->u.cons.cdr) {
        Value *v = a->u.cons.car;
        need_num(L, who, v);
        if (v->type == V_REAL) {
            real = true;
        }
    }
    if (args == L->nil) {
        return lisp_int(L, op == '*' ? 1 : 0);
    }
    Value *first = ARG0(args);
    Value *tail = args->u.cons.cdr;
    if (op == '-' && tail == L->nil) {
        return first->type == V_INT ? lisp_int(L, wrap_neg(first->u.integer))
                                    : lisp_real(L, -first->u.real);
    }
    if (real) {
        double acc = as_real(first);
        for (Value *a = tail; a->type == V_CONS; a = a->u.cons.cdr) {
            double x = as_real(a->u.cons.car);
            acc = op == '+' ? acc + x : op == '-' ? acc - x : acc * x;
        }
        return lisp_real(L, acc);
    }
    uint64_t acc = (uint64_t)first->u.integer;
    for (Value *a = tail; a->type == V_CONS; a = a->u.cons.cdr) {
        uint64_t x = (uint64_t)a->u.cons.car->u.integer;
        acc = op == '+' ? acc + x : op == '-' ? acc - x : acc * x;
    }
    return lisp_int(L, (int64_t)acc);
}

static Value *b_add(Lisp *L, Value *args) { return arith(L, args, "+", '+'); }
static Value *b_sub(Lisp *L, Value *args) { return arith(L, args, "-", '-'); }
static Value *b_mul(Lisp *L, Value *args) { return arith(L, args, "*", '*'); }

static Value *b_div(Lisp *L, Value *args) {
    for (Value *a = args; a->type == V_CONS; a = a->u.cons.cdr) {
        need_num(L, "/", a->u.cons.car);
    }
    Value *first = ARG0(args);
    Value *tail = args->u.cons.cdr;
    if (tail == L->nil) {
        if (as_real(first) == 0.0) {
            lisp_throw(L, "/: division by zero");
        }
        return lisp_real(L, 1.0 / as_real(first));
    }
    bool exact = first->type == V_INT;
    int64_t ai = exact ? first->u.integer : 0;
    double ar = as_real(first);
    for (; tail->type == V_CONS; tail = tail->u.cons.cdr) {
        Value *v = tail->u.cons.car;
        if (as_real(v) == 0.0) {
            lisp_throw(L, "/: division by zero");
        }
        if (exact && v->type == V_INT) {
            int64_t x = v->u.integer;
            if (x == -1) {
                ai = wrap_neg(ai);
            } else if (ai % x == 0) {
                ai /= x;
            } else {
                exact = false;
                ar = (double)ai / (double)x;
            }
        } else {
            if (exact) {
                ar = (double)ai;
                exact = false;
            }
            ar /= as_real(v);
        }
    }
    return exact ? lisp_int(L, ai) : lisp_real(L, ar);
}

static Value *b_mod(Lisp *L, Value *args) {
    int64_t a = need_int(L, "mod", ARG0(args));
    int64_t b = need_int(L, "mod", ARG1(args));
    if (b == 0) {
        lisp_throw(L, "mod: division by zero");
    }
    if (b == -1) {
        return lisp_int(L, 0);
    }
    int64_t r = a % b;
    if (r != 0 && ((r < 0) != (b < 0))) {
        r += b;
    }
    return lisp_int(L, r);
}

static Value *b_quotient(Lisp *L, Value *args) {
    int64_t a = need_int(L, "quotient", ARG0(args));
    int64_t b = need_int(L, "quotient", ARG1(args));
    if (b == 0) {
        lisp_throw(L, "quotient: division by zero");
    }
    if (b == -1) {
        return lisp_int(L, wrap_neg(a));
    }
    return lisp_int(L, a / b);
}

static int compare(Lisp *L, const char *who, Value *a, Value *b) {
    if (is_num(a) && is_num(b)) {
        if (a->type == V_INT && b->type == V_INT) {
            return (a->u.integer > b->u.integer) - (a->u.integer < b->u.integer);
        }
        double x = as_real(a);
        double y = as_real(b);
        return (x > y) - (x < y);
    }
    if (a->type == V_STR && b->type == V_STR) {
        size_t n = a->u.str.len < b->u.str.len ? a->u.str.len : b->u.str.len;
        int c = memcmp(a->u.str.chars, b->u.str.chars, n);
        if (c != 0) {
            return c < 0 ? -1 : 1;
        }
        return (a->u.str.len > b->u.str.len) - (a->u.str.len < b->u.str.len);
    }
    lisp_throw(L, "%s: cannot compare values of these types", who);
}

static bool values_equal(Lisp *L, Value *a, Value *b) {
    if ((is_num(a) && is_num(b)) || (a->type == V_STR && b->type == V_STR)) {
        return compare(L, "=", a, b) == 0;
    }
    return lisp_equal(L, a, b);
}

static Value *cmp_chain(Lisp *L, Value *args, const char *who, int mode) {
    for (Value *a = args; a->u.cons.cdr->type == V_CONS; a = a->u.cons.cdr) {
        Value *x = a->u.cons.car;
        Value *y = a->u.cons.cdr->u.cons.car;
        bool ok = false;
        if (mode == CMP_EQ) {
            ok = values_equal(L, x, y);
        } else {
            int c = compare(L, who, x, y);
            ok = mode == CMP_LT ? c < 0 : mode == CMP_GT ? c > 0 : mode == CMP_LE ? c <= 0 : c >= 0;
        }
        if (!ok) {
            return L->nil;
        }
    }
    return L->sym_t;
}

static Value *b_eq(Lisp *L, Value *args) { return cmp_chain(L, args, "=", CMP_EQ); }
static Value *b_lt(Lisp *L, Value *args) { return cmp_chain(L, args, "<", CMP_LT); }
static Value *b_gt(Lisp *L, Value *args) { return cmp_chain(L, args, ">", CMP_GT); }
static Value *b_le(Lisp *L, Value *args) { return cmp_chain(L, args, "<=", CMP_LE); }
static Value *b_ge(Lisp *L, Value *args) { return cmp_chain(L, args, ">=", CMP_GE); }

static Value *b_not(Lisp *L, Value *args) {
    return ARG0(args) == L->nil ? L->sym_t : L->nil;
}

static Value *b_eqp(Lisp *L, Value *args) {
    Value *a = ARG0(args);
    Value *b = ARG1(args);
    bool same = a == b || (a->type == V_INT && b->type == V_INT && a->u.integer == b->u.integer);
    return same ? L->sym_t : L->nil;
}

static Value *b_equalp(Lisp *L, Value *args) {
    return lisp_equal(L, ARG0(args), ARG1(args)) ? L->sym_t : L->nil;
}

#define DEFINE_PRED(fname, expr)                   \
    static Value *fname(Lisp *L, Value *args) {    \
        Value *v = ARG0(args);                     \
        return (expr) ? L->sym_t : L->nil;         \
    }

DEFINE_PRED(b_nullp, v == L->nil)
DEFINE_PRED(b_pairp, v->type == V_CONS)
DEFINE_PRED(b_listp, lisp_list_length(L, v) >= 0)
DEFINE_PRED(b_numberp, is_num(v))
DEFINE_PRED(b_integerp, v->type == V_INT)
DEFINE_PRED(b_realp, v->type == V_REAL)
DEFINE_PRED(b_stringp, v->type == V_STR)
DEFINE_PRED(b_symbolp, v->type == V_SYM)
DEFINE_PRED(b_functionp, v->type == V_BUILTIN || v->type == V_LAMBDA)

static Value *safe_car(Lisp *L, const char *who, Value *x) {
    if (x == L->nil) {
        return L->nil;
    }
    if (x->type != V_CONS) {
        throw_type(L, who, "list", x);
    }
    return x->u.cons.car;
}

static Value *safe_cdr(Lisp *L, const char *who, Value *x) {
    if (x == L->nil) {
        return L->nil;
    }
    if (x->type != V_CONS) {
        throw_type(L, who, "list", x);
    }
    return x->u.cons.cdr;
}

static Value *b_cons(Lisp *L, Value *args) {
    return lisp_cons(L, ARG0(args), ARG1(args));
}

static Value *b_car(Lisp *L, Value *args) {
    return safe_car(L, "car", ARG0(args));
}

static Value *b_cdr(Lisp *L, Value *args) {
    return safe_cdr(L, "cdr", ARG0(args));
}

static Value *b_cadr(Lisp *L, Value *args) {
    return safe_car(L, "cadr", safe_cdr(L, "cadr", ARG0(args)));
}

static Value *b_list(Lisp *L, Value *args) {
    (void)L;
    return args;
}

static Value *b_length(Lisp *L, Value *args) {
    Value *v = ARG0(args);
    if (v->type == V_STR) {
        return lisp_int(L, (int64_t)v->u.str.len);
    }
    long n = lisp_list_length(L, v);
    if (n < 0) {
        throw_type(L, "length", "list", v);
    }
    return lisp_int(L, n);
}

static Value *b_append(Lisp *L, Value *args) {
    if (args == L->nil) {
        return L->nil;
    }
    Value *rev = L->nil;
    Value *a = args;
    while (a->u.cons.cdr->type == V_CONS) {
        Value *lst = a->u.cons.car;
        need_list(L, "append", lst);
        for (Value *p = lst; p->type == V_CONS; p = p->u.cons.cdr) {
            rev = lisp_cons(L, p->u.cons.car, rev);
        }
        a = a->u.cons.cdr;
    }
    Value *result = a->u.cons.car;
    for (Value *p = rev; p->type == V_CONS; p = p->u.cons.cdr) {
        result = lisp_cons(L, p->u.cons.car, result);
    }
    return result;
}

static Value *b_reverse(Lisp *L, Value *args) {
    need_list(L, "reverse", ARG0(args));
    return lisp_reverse(L, ARG0(args));
}

static Value *b_nth(Lisp *L, Value *args) {
    Value *lst = ARG0(args);
    need_list(L, "nth", lst);
    int64_t i = need_int(L, "nth", ARG1(args));
    if (i < 0) {
        lisp_throw(L, "nth: index out of range");
    }
    Value *p = lst;
    while (p->type == V_CONS && i > 0) {
        p = p->u.cons.cdr;
        i--;
    }
    if (p->type != V_CONS) {
        lisp_throw(L, "nth: index out of range");
    }
    return p->u.cons.car;
}

static Value *b_map(Lisp *L, Value *args) {
    Value *fn = ARG0(args);
    Value *cursors = args->u.cons.cdr;
    for (Value *c = cursors; c->type == V_CONS; c = c->u.cons.cdr) {
        need_list(L, "map", c->u.cons.car);
    }
    Value *rev = L->nil;
    for (;;) {
        Value *call_rev = L->nil;
        Value *next_rev = L->nil;
        bool exhausted = false;
        for (Value *c = cursors; c->type == V_CONS; c = c->u.cons.cdr) {
            Value *lst = c->u.cons.car;
            if (lst->type != V_CONS) {
                exhausted = true;
                break;
            }
            call_rev = lisp_cons(L, lst->u.cons.car, call_rev);
            next_rev = lisp_cons(L, lst->u.cons.cdr, next_rev);
        }
        if (exhausted) {
            break;
        }
        rev = lisp_cons(L, lisp_apply(L, fn, lisp_reverse(L, call_rev)), rev);
        cursors = lisp_reverse(L, next_rev);
    }
    return lisp_reverse(L, rev);
}

static Value *b_filter(Lisp *L, Value *args) {
    Value *fn = ARG0(args);
    Value *lst = ARG1(args);
    need_list(L, "filter", lst);
    Value *rev = L->nil;
    for (Value *p = lst; p->type == V_CONS; p = p->u.cons.cdr) {
        Value *keep = lisp_apply(L, fn, lisp_cons(L, p->u.cons.car, L->nil));
        if (lisp_truthy(L, keep)) {
            rev = lisp_cons(L, p->u.cons.car, rev);
        }
    }
    return lisp_reverse(L, rev);
}

static Value *b_reduce(Lisp *L, Value *args) {
    Value *fn = ARG0(args);
    Value *acc = ARG1(args);
    Value *lst = ARG2(args);
    need_list(L, "reduce", lst);
    for (Value *p = lst; p->type == V_CONS; p = p->u.cons.cdr) {
        acc = lisp_apply(L, fn, lisp_cons(L, acc, lisp_cons(L, p->u.cons.car, L->nil)));
    }
    return acc;
}

static Value *b_for_each(Lisp *L, Value *args) {
    Value *fn = ARG0(args);
    Value *lst = ARG1(args);
    need_list(L, "for-each", lst);
    for (Value *p = lst; p->type == V_CONS; p = p->u.cons.cdr) {
        lisp_apply(L, fn, lisp_cons(L, p->u.cons.car, L->nil));
    }
    return L->nil;
}

static Value *b_range(Lisp *L, Value *args) {
    long n = lisp_list_length(L, args);
    int64_t start = 0;
    int64_t stop = 0;
    int64_t step = 1;
    if (n == 1) {
        stop = need_int(L, "range", ARG0(args));
    } else {
        start = need_int(L, "range", ARG0(args));
        stop = need_int(L, "range", ARG1(args));
        if (n == 3) {
            step = need_int(L, "range", ARG2(args));
        }
    }
    if (step == 0) {
        lisp_throw(L, "range: step must not be zero");
    }
    Value *rev = L->nil;
    int64_t count = 0;
    for (int64_t i = start; step > 0 ? i < stop : i > stop; i += step) {
        if (++count > 10000000) {
            lisp_throw(L, "range: too many elements");
        }
        rev = lisp_cons(L, lisp_int(L, i), rev);
    }
    return lisp_reverse(L, rev);
}

static Value *b_apply(Lisp *L, Value *args) {
    Value *fn = ARG0(args);
    Value *rest = args->u.cons.cdr;
    Value *rev = L->nil;
    while (rest->u.cons.cdr->type == V_CONS) {
        rev = lisp_cons(L, rest->u.cons.car, rev);
        rest = rest->u.cons.cdr;
    }
    Value *list = rest->u.cons.car;
    need_list(L, "apply", list);
    for (Value *p = rev; p->type == V_CONS; p = p->u.cons.cdr) {
        list = lisp_cons(L, p->u.cons.car, list);
    }
    return lisp_apply(L, fn, list);
}

static Value *b_member(Lisp *L, Value *args) {
    Value *item = ARG0(args);
    Value *lst = ARG1(args);
    need_list(L, "member", lst);
    for (Value *p = lst; p->type == V_CONS; p = p->u.cons.cdr) {
        if (lisp_equal(L, item, p->u.cons.car)) {
            return p;
        }
    }
    return L->nil;
}

static Value *b_assoc(Lisp *L, Value *args) {
    Value *key = ARG0(args);
    Value *alist = ARG1(args);
    need_list(L, "assoc", alist);
    for (Value *p = alist; p->type == V_CONS; p = p->u.cons.cdr) {
        Value *entry = p->u.cons.car;
        if (entry->type == V_CONS && lisp_equal(L, key, entry->u.cons.car)) {
            return entry;
        }
    }
    return L->nil;
}

static Value *merge_sorted(Lisp *L, Value *less, Value *a, Value *b) {
    Value *rev = L->nil;
    while (a->type == V_CONS && b->type == V_CONS) {
        Value *pair = lisp_cons(L, b->u.cons.car, lisp_cons(L, a->u.cons.car, L->nil));
        if (lisp_truthy(L, lisp_apply(L, less, pair))) {
            rev = lisp_cons(L, b->u.cons.car, rev);
            b = b->u.cons.cdr;
        } else {
            rev = lisp_cons(L, a->u.cons.car, rev);
            a = a->u.cons.cdr;
        }
    }
    for (; a->type == V_CONS; a = a->u.cons.cdr) {
        rev = lisp_cons(L, a->u.cons.car, rev);
    }
    for (; b->type == V_CONS; b = b->u.cons.cdr) {
        rev = lisp_cons(L, b->u.cons.car, rev);
    }
    return lisp_reverse(L, rev);
}

static Value *sort_list(Lisp *L, Value *less, Value *lst, long n) {
    if (n <= 1) {
        return lst;
    }
    long half = n / 2;
    Value *rev = L->nil;
    Value *p = lst;
    for (long i = 0; i < half; i++) {
        rev = lisp_cons(L, p->u.cons.car, rev);
        p = p->u.cons.cdr;
    }
    Value *left = sort_list(L, less, lisp_reverse(L, rev), half);
    Value *right = sort_list(L, less, p, n - half);
    return merge_sorted(L, less, left, right);
}

static Value *b_sort(Lisp *L, Value *args) {
    Value *lst = ARG0(args);
    need_list(L, "sort", lst);
    return sort_list(L, ARG1(args), lst, lisp_list_length(L, lst));
}

static Value *b_str(Lisp *L, Value *args) {
    StrBuf sb;
    sb_init(&sb);
    for (Value *a = args; a->type == V_CONS; a = a->u.cons.cdr) {
        lisp_print_to(L, a->u.cons.car, &sb, false);
    }
    Value *result = lisp_str(L, sb.data, sb.len);
    sb_free(&sb);
    return result;
}

static Value *b_string_length(Lisp *L, Value *args) {
    Value *s = need_str(L, "string-length", ARG0(args));
    return lisp_int(L, (int64_t)s->u.str.len);
}

static Value *b_string_append(Lisp *L, Value *args) {
    size_t total = 0;
    for (Value *a = args; a->type == V_CONS; a = a->u.cons.cdr) {
        total += need_str(L, "string-append", a->u.cons.car)->u.str.len;
    }
    Value *result = lisp_str(L, NULL, total);
    size_t at = 0;
    for (Value *a = args; a->type == V_CONS; a = a->u.cons.cdr) {
        Value *s = a->u.cons.car;
        memcpy(result->u.str.chars + at, s->u.str.chars, s->u.str.len);
        at += s->u.str.len;
    }
    return result;
}

static Value *b_substring(Lisp *L, Value *args) {
    Value *s = need_str(L, "substring", ARG0(args));
    int64_t start = need_int(L, "substring", ARG1(args));
    int64_t end = (int64_t)s->u.str.len;
    if (lisp_list_length(L, args) == 3) {
        end = need_int(L, "substring", ARG2(args));
    }
    if (start < 0 || end < start || end > (int64_t)s->u.str.len) {
        lisp_throw(L, "substring: range out of bounds");
    }
    return lisp_str(L, s->u.str.chars + start, (size_t)(end - start));
}

static Value *change_case(Lisp *L, Value *args, const char *who, bool upper) {
    Value *s = need_str(L, who, ARG0(args));
    Value *result = lisp_str(L, s->u.str.chars, s->u.str.len);
    for (size_t i = 0; i < result->u.str.len; i++) {
        unsigned char c = (unsigned char)result->u.str.chars[i];
        result->u.str.chars[i] = (char)(upper ? toupper(c) : tolower(c));
    }
    return result;
}

static Value *b_upcase(Lisp *L, Value *args) { return change_case(L, args, "upcase", true); }
static Value *b_downcase(Lisp *L, Value *args) { return change_case(L, args, "downcase", false); }

static Value *b_string_contains(Lisp *L, Value *args) {
    Value *hay = need_str(L, "string-contains", ARG0(args));
    Value *needle = need_str(L, "string-contains", ARG1(args));
    size_t nl = needle->u.str.len;
    if (nl == 0) {
        return L->sym_t;
    }
    for (size_t i = 0; i + nl <= hay->u.str.len; i++) {
        if (memcmp(hay->u.str.chars + i, needle->u.str.chars, nl) == 0) {
            return L->sym_t;
        }
    }
    return L->nil;
}

static Value *b_string_to_number(Lisp *L, Value *args) {
    Value *s = need_str(L, "string->number", ARG0(args));
    const char *p = s->u.str.chars;
    if (s->u.str.len == 0 || strlen(p) != s->u.str.len) {
        return L->nil;
    }
    char *end = NULL;
    errno = 0;
    long long iv = strtoll(p, &end, 10);
    if (end != p && *end == '\0' && errno == 0) {
        return lisp_int(L, (int64_t)iv);
    }
    errno = 0;
    double dv = strtod(p, &end);
    if (end != p && *end == '\0' && errno != ERANGE && isfinite(dv)) {
        return lisp_real(L, dv);
    }
    return L->nil;
}

static Value *b_number_to_string(Lisp *L, Value *args) {
    need_num(L, "number->string", ARG0(args));
    return b_str(L, args);
}

static Value *b_display(Lisp *L, Value *args) {
    write_value(L, ARG0(args), false);
    return L->nil;
}

static Value *b_print(Lisp *L, Value *args) {
    write_value(L, ARG0(args), true);
    lisp_write(L, "\n", 1);
    return L->nil;
}

static Value *b_newline(Lisp *L, Value *args) {
    (void)args;
    lisp_write(L, "\n", 1);
    return L->nil;
}

static Value *b_error(Lisp *L, Value *args) {
    StrBuf sb;
    sb_init(&sb);
    bool first = true;
    for (Value *a = args; a->type == V_CONS; a = a->u.cons.cdr) {
        if (!first) {
            sb_putc(&sb, ' ');
        }
        first = false;
        lisp_print_to(L, a->u.cons.car, &sb, false);
    }
    char msg[LISP_ERROR_MAX];
    snprintf(msg, sizeof msg, "%s", sb.data);
    sb_free(&sb);
    lisp_throw(L, "%s", msg);
}

static Value *b_assert(Lisp *L, Value *args) {
    if (lisp_truthy(L, ARG0(args))) {
        return L->sym_t;
    }
    if (args->u.cons.cdr != L->nil) {
        StrBuf sb;
        sb_init(&sb);
        lisp_print_to(L, ARG1(args), &sb, false);
        char msg[LISP_ERROR_MAX];
        snprintf(msg, sizeof msg, "%s", sb.data);
        sb_free(&sb);
        lisp_throw(L, "%s", msg);
    }
    lisp_throw(L, "assertion failed");
}

static Value *b_exit(Lisp *L, Value *args) {
    int code = 0;
    if (args != L->nil) {
        code = (int)need_int(L, "exit", ARG0(args));
    }
    fflush(stdout);
    exit(code);
}

static Value *b_abs(Lisp *L, Value *args) {
    Value *v = ARG0(args);
    need_num(L, "abs", v);
    if (v->type == V_INT) {
        return v->u.integer < 0 ? lisp_int(L, wrap_neg(v->u.integer)) : v;
    }
    return lisp_real(L, fabs(v->u.real));
}

static Value *extreme(Lisp *L, Value *args, const char *who, bool want_max) {
    Value *best = ARG0(args);
    need_num(L, who, best);
    for (Value *a = args->u.cons.cdr; a->type == V_CONS; a = a->u.cons.cdr) {
        Value *v = a->u.cons.car;
        need_num(L, who, v);
        int c = compare(L, who, v, best);
        if (want_max ? c > 0 : c < 0) {
            best = v;
        }
    }
    return best;
}

static Value *b_min(Lisp *L, Value *args) { return extreme(L, args, "min", false); }
static Value *b_max(Lisp *L, Value *args) { return extreme(L, args, "max", true); }

static Value *real_to_int(Lisp *L, const char *who, double d) {
    if (!(d > -9.2e18 && d < 9.2e18)) {
        lisp_throw(L, "%s: value out of integer range", who);
    }
    return lisp_int(L, (int64_t)d);
}

#define DEFINE_ROUNDING(fname, label, cfn)                          \
    static Value *fname(Lisp *L, Value *args) {                     \
        Value *v = ARG0(args);                                      \
        if (v->type == V_INT) {                                     \
            return v;                                               \
        }                                                           \
        if (v->type != V_REAL) {                                    \
            throw_type(L, label, "number", v);                      \
        }                                                           \
        return real_to_int(L, label, cfn(v->u.real));               \
    }

DEFINE_ROUNDING(b_floor, "floor", floor)
DEFINE_ROUNDING(b_ceil, "ceil", ceil)
DEFINE_ROUNDING(b_round, "round", round)
DEFINE_ROUNDING(b_int, "int", trunc)

static Value *b_float(Lisp *L, Value *args) {
    Value *v = ARG0(args);
    need_num(L, "float", v);
    return v->type == V_REAL ? v : lisp_real(L, (double)v->u.integer);
}

static Value *b_sqrt(Lisp *L, Value *args) {
    Value *v = ARG0(args);
    need_num(L, "sqrt", v);
    double x = as_real(v);
    if (x < 0.0) {
        lisp_throw(L, "sqrt: negative argument");
    }
    return lisp_real(L, sqrt(x));
}

typedef struct {
    const char *name;
    BuiltinFn fn;
    int min;
    int max;
} BuiltinSpec;

static const BuiltinSpec specs[] = {
    {"+", b_add, 0, -1},
    {"-", b_sub, 1, -1},
    {"*", b_mul, 0, -1},
    {"/", b_div, 1, -1},
    {"mod", b_mod, 2, 2},
    {"quotient", b_quotient, 2, 2},
    {"=", b_eq, 2, -1},
    {"<", b_lt, 2, -1},
    {">", b_gt, 2, -1},
    {"<=", b_le, 2, -1},
    {">=", b_ge, 2, -1},
    {"not", b_not, 1, 1},
    {"eq?", b_eqp, 2, 2},
    {"equal?", b_equalp, 2, 2},
    {"null?", b_nullp, 1, 1},
    {"pair?", b_pairp, 1, 1},
    {"list?", b_listp, 1, 1},
    {"number?", b_numberp, 1, 1},
    {"integer?", b_integerp, 1, 1},
    {"real?", b_realp, 1, 1},
    {"string?", b_stringp, 1, 1},
    {"symbol?", b_symbolp, 1, 1},
    {"function?", b_functionp, 1, 1},
    {"cons", b_cons, 2, 2},
    {"car", b_car, 1, 1},
    {"cdr", b_cdr, 1, 1},
    {"cadr", b_cadr, 1, 1},
    {"list", b_list, 0, -1},
    {"length", b_length, 1, 1},
    {"append", b_append, 0, -1},
    {"reverse", b_reverse, 1, 1},
    {"nth", b_nth, 2, 2},
    {"map", b_map, 2, -1},
    {"filter", b_filter, 2, 2},
    {"reduce", b_reduce, 3, 3},
    {"for-each", b_for_each, 2, 2},
    {"range", b_range, 1, 3},
    {"apply", b_apply, 2, -1},
    {"member", b_member, 2, 2},
    {"assoc", b_assoc, 2, 2},
    {"sort", b_sort, 2, 2},
    {"str", b_str, 0, -1},
    {"string-length", b_string_length, 1, 1},
    {"string-append", b_string_append, 0, -1},
    {"substring", b_substring, 2, 3},
    {"upcase", b_upcase, 1, 1},
    {"downcase", b_downcase, 1, 1},
    {"string-contains", b_string_contains, 2, 2},
    {"string->number", b_string_to_number, 1, 1},
    {"number->string", b_number_to_string, 1, 1},
    {"display", b_display, 1, 1},
    {"print", b_print, 1, 1},
    {"newline", b_newline, 0, 0},
    {"error", b_error, 1, -1},
    {"assert", b_assert, 1, 2},
    {"exit", b_exit, 0, 1},
    {"abs", b_abs, 1, 1},
    {"min", b_min, 1, -1},
    {"max", b_max, 1, -1},
    {"floor", b_floor, 1, 1},
    {"ceil", b_ceil, 1, 1},
    {"round", b_round, 1, 1},
    {"int", b_int, 1, 1},
    {"float", b_float, 1, 1},
    {"sqrt", b_sqrt, 1, 1},
};

void lisp_install_builtins(Lisp *L) {
    for (size_t i = 0; i < sizeof specs / sizeof specs[0]; i++) {
        lisp_def_builtin(L, specs[i].name, specs[i].fn, specs[i].min, specs[i].max);
    }
}
