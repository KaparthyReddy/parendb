#include "lisp/printer.h"

#include <math.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

#define PRINT_MAX_DEPTH 10000

void sb_init(StrBuf *sb) {
    sb->cap = 64;
    sb->len = 0;
    sb->data = malloc(sb->cap);
    if (!sb->data) {
        abort();
    }
    sb->data[0] = '\0';
}

void sb_free(StrBuf *sb) {
    free(sb->data);
    sb->data = NULL;
    sb->len = 0;
    sb->cap = 0;
}

static void sb_reserve(StrBuf *sb, size_t extra) {
    size_t need = sb->len + extra + 1;
    if (need <= sb->cap) {
        return;
    }
    size_t cap = sb->cap;
    while (cap < need) {
        cap *= 2;
    }
    char *p = realloc(sb->data, cap);
    if (!p) {
        abort();
    }
    sb->data = p;
    sb->cap = cap;
}

void sb_append(StrBuf *sb, const char *s, size_t n) {
    sb_reserve(sb, n);
    memcpy(sb->data + sb->len, s, n);
    sb->len += n;
    sb->data[sb->len] = '\0';
}

void sb_puts(StrBuf *sb, const char *s) {
    sb_append(sb, s, strlen(s));
}

void sb_putc(StrBuf *sb, char c) {
    sb_append(sb, &c, 1);
}

void sb_printf(StrBuf *sb, const char *fmt, ...) {
    va_list ap;
    va_list ap2;
    va_start(ap, fmt);
    va_copy(ap2, ap);
    int n = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    if (n > 0) {
        sb_reserve(sb, (size_t)n);
        vsnprintf(sb->data + sb->len, (size_t)n + 1, fmt, ap2);
        sb->len += (size_t)n;
    }
    va_end(ap2);
}

static void print_real(StrBuf *sb, double r) {
    char buf[48];
    if (isnan(r)) {
        sb_puts(sb, "nan");
        return;
    }
    if (isinf(r)) {
        sb_puts(sb, r < 0 ? "-inf" : "inf");
        return;
    }
    for (int prec = 15; prec <= 17; prec++) {
        snprintf(buf, sizeof buf, "%.*g", prec, r);
        if (strtod(buf, NULL) == r) {
            break;
        }
    }
    sb_puts(sb, buf);
    if (!strpbrk(buf, ".eE")) {
        sb_puts(sb, ".0");
    }
}

static void print_quoted(StrBuf *sb, const Value *v) {
    sb_putc(sb, '"');
    for (size_t i = 0; i < v->u.str.len; i++) {
        char c = v->u.str.chars[i];
        switch (c) {
        case '"':
            sb_puts(sb, "\\\"");
            break;
        case '\\':
            sb_puts(sb, "\\\\");
            break;
        case '\n':
            sb_puts(sb, "\\n");
            break;
        case '\t':
            sb_puts(sb, "\\t");
            break;
        case '\r':
            sb_puts(sb, "\\r");
            break;
        default:
            sb_putc(sb, c);
        }
    }
    sb_putc(sb, '"');
}

static void print_value(Lisp *L, Value *v, StrBuf *sb, bool readable, int depth);

static void print_list(Lisp *L, Value *v, StrBuf *sb, bool readable, int depth) {
    Value *rest = v->u.cons.cdr;
    if (readable && v->u.cons.car == L->s_quote && rest->type == V_CONS &&
        rest->u.cons.cdr == L->nil) {
        sb_putc(sb, '\'');
        print_value(L, rest->u.cons.car, sb, readable, depth + 1);
        return;
    }
    sb_putc(sb, '(');
    bool first = true;
    while (v->type == V_CONS) {
        if (!first) {
            sb_putc(sb, ' ');
        }
        first = false;
        print_value(L, v->u.cons.car, sb, readable, depth + 1);
        v = v->u.cons.cdr;
    }
    if (v != L->nil) {
        sb_puts(sb, " . ");
        print_value(L, v, sb, readable, depth + 1);
    }
    sb_putc(sb, ')');
}

static void print_value(Lisp *L, Value *v, StrBuf *sb, bool readable, int depth) {
    if (depth > PRINT_MAX_DEPTH) {
        sb_puts(sb, "...");
        return;
    }
    switch (v->type) {
    case V_NIL:
        sb_puts(sb, "nil");
        break;
    case V_INT:
        sb_printf(sb, "%lld", (long long)v->u.integer);
        break;
    case V_REAL:
        print_real(sb, v->u.real);
        break;
    case V_STR:
        if (readable) {
            print_quoted(sb, v);
        } else {
            sb_append(sb, v->u.str.chars, v->u.str.len);
        }
        break;
    case V_SYM:
        sb_append(sb, v->u.sym.name, v->u.sym.len);
        break;
    case V_BUILTIN:
        sb_printf(sb, "#<builtin %s>", v->u.builtin.name);
        break;
    case V_LAMBDA:
        if (v->u.lambda.name) {
            sb_printf(sb, "#<lambda %s>", v->u.lambda.name->u.sym.name);
        } else {
            sb_puts(sb, "#<lambda>");
        }
        break;
    case V_CONS:
        print_list(L, v, sb, readable, depth);
        break;
    }
}

void lisp_print_to(Lisp *L, Value *v, StrBuf *sb, bool readable) {
    print_value(L, v, sb, readable, 0);
}

char *lisp_to_string(Lisp *L, Value *v, bool readable) {
    StrBuf sb;
    sb_init(&sb);
    print_value(L, v, &sb, readable, 0);
    return sb.data;
}

void lisp_print(Lisp *L, Value *v, FILE *out, bool readable) {
    char *s = lisp_to_string(L, v, readable);
    fputs(s, out);
    free(s);
}
