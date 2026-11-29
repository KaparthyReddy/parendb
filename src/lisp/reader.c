#include "lisp/reader.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

#define MAX_DEPTH 512

typedef enum { NUM_NONE, NUM_OK, NUM_OVERFLOW } NumParse;

void reader_init(Reader *r, const char *src, size_t len) {
    r->src = src;
    r->len = len;
    r->pos = 0;
}

static LISP_NORETURN void reader_fail(Lisp *L, const Reader *r, const char *msg) {
    size_t line = 1;
    size_t col = 1;
    for (size_t i = 0; i < r->pos && i < r->len; i++) {
        if (r->src[i] == '\n') {
            line++;
            col = 1;
        } else {
            col++;
        }
    }
    lisp_throw(L, "read error at %zu:%zu: %s", line, col, msg);
}

static void skip_space(Reader *r) {
    while (r->pos < r->len) {
        char c = r->src[r->pos];
        if (c == ';') {
            while (r->pos < r->len && r->src[r->pos] != '\n') {
                r->pos++;
            }
        } else if (isspace((unsigned char)c)) {
            r->pos++;
        } else {
            break;
        }
    }
}

static bool is_delim(char c) {
    return isspace((unsigned char)c) || c == '(' || c == ')' || c == '\'' || c == '"' ||
           c == ';';
}

static NumParse parse_int(const char *s, size_t n, int64_t *out) {
    size_t i = 0;
    bool neg = false;
    if (n > 0 && (s[0] == '+' || s[0] == '-')) {
        neg = s[0] == '-';
        i = 1;
    }
    if (i == n) {
        return NUM_NONE;
    }
    uint64_t limit = neg ? (uint64_t)INT64_MAX + 1u : (uint64_t)INT64_MAX;
    uint64_t acc = 0;
    for (; i < n; i++) {
        if (s[i] < '0' || s[i] > '9') {
            return NUM_NONE;
        }
        uint64_t d = (uint64_t)(s[i] - '0');
        if (acc > (limit - d) / 10u) {
            return NUM_OVERFLOW;
        }
        acc = acc * 10u + d;
    }
    *out = neg ? (int64_t)(0u - acc) : (int64_t)acc;
    return NUM_OK;
}

static bool parse_real(const char *s, size_t n, double *out) {
    char buf[64];
    bool digit = false;
    if (n == 0 || n >= sizeof buf) {
        return false;
    }
    for (size_t i = 0; i < n; i++) {
        char c = s[i];
        if (c >= '0' && c <= '9') {
            digit = true;
        } else if (c != '+' && c != '-' && c != '.' && c != 'e' && c != 'E') {
            return false;
        }
        buf[i] = c;
    }
    if (!digit) {
        return false;
    }
    buf[n] = '\0';
    char *end = NULL;
    double d = strtod(buf, &end);
    if (end != buf + n) {
        return false;
    }
    *out = d;
    return true;
}

static Value *read_form(Lisp *L, Reader *r, int depth);

static Value *read_string(Lisp *L, Reader *r) {
    size_t start = r->pos;
    size_t i = r->pos + 1;
    size_t count = 0;
    while (true) {
        if (i >= r->len) {
            r->pos = start;
            reader_fail(L, r, "unterminated string");
        }
        char c = r->src[i];
        if (c == '"') {
            break;
        }
        if (c == '\\') {
            if (i + 1 >= r->len) {
                r->pos = start;
                reader_fail(L, r, "unterminated string");
            }
            char e = r->src[i + 1];
            if (e != 'n' && e != 't' && e != 'r' && e != '\\' && e != '"') {
                r->pos = i;
                reader_fail(L, r, "unknown escape sequence");
            }
            i += 2;
        } else {
            i++;
        }
        count++;
    }
    Value *v = lisp_str(L, NULL, count);
    size_t k = 0;
    for (size_t j = start + 1; j < i;) {
        char c = r->src[j];
        if (c == '\\') {
            char e = r->src[j + 1];
            char out = e == 'n' ? '\n' : e == 't' ? '\t' : e == 'r' ? '\r' : e;
            v->u.str.chars[k++] = out;
            j += 2;
        } else {
            v->u.str.chars[k++] = c;
            j++;
        }
    }
    r->pos = i + 1;
    return v;
}

static Value *read_atom(Lisp *L, Reader *r) {
    size_t start = r->pos;
    while (r->pos < r->len && !is_delim(r->src[r->pos])) {
        r->pos++;
    }
    const char *s = r->src + start;
    size_t n = r->pos - start;
    int64_t iv = 0;
    switch (parse_int(s, n, &iv)) {
    case NUM_OK:
        return lisp_int(L, iv);
    case NUM_OVERFLOW:
        r->pos = start;
        reader_fail(L, r, "integer literal out of range");
    case NUM_NONE:
        break;
    }
    double dv = 0.0;
    if (parse_real(s, n, &dv)) {
        return lisp_real(L, dv);
    }
    if (n == 3 && memcmp(s, "nil", 3) == 0) {
        return L->nil;
    }
    return lisp_intern_n(L, s, n);
}

static Value *read_list(Lisp *L, Reader *r, int depth) {
    size_t open_pos = r->pos;
    r->pos++;
    Value *rev = L->nil;
    while (true) {
        skip_space(r);
        if (r->pos >= r->len) {
            r->pos = open_pos;
            reader_fail(L, r, "unclosed '('");
        }
        if (r->src[r->pos] == ')') {
            r->pos++;
            break;
        }
        rev = lisp_cons(L, read_form(L, r, depth + 1), rev);
    }
    return lisp_reverse(L, rev);
}

static Value *read_form(Lisp *L, Reader *r, int depth) {
    skip_space(r);
    if (r->pos >= r->len) {
        reader_fail(L, r, "unexpected end of input");
    }
    if (depth > MAX_DEPTH) {
        reader_fail(L, r, "nesting too deep");
    }
    char c = r->src[r->pos];
    if (c == '(') {
        return read_list(L, r, depth);
    }
    if (c == ')') {
        reader_fail(L, r, "unexpected ')'");
    }
    if (c == '\'') {
        r->pos++;
        Value *inner = read_form(L, r, depth + 1);
        return lisp_cons(L, L->s_quote, lisp_cons(L, inner, L->nil));
    }
    if (c == '"') {
        return read_string(L, r);
    }
    return read_atom(L, r);
}

Value *reader_next(Lisp *L, Reader *r) {
    skip_space(r);
    if (r->pos >= r->len) {
        return NULL;
    }
    return read_form(L, r, 0);
}

typedef struct {
    const char *src;
    Value *result;
} ReadJob;

static void read_one_thunk(Lisp *L, void *ud) {
    ReadJob *job = ud;
    Reader r;
    reader_init(&r, job->src, strlen(job->src));
    job->result = reader_next(L, &r);
}

bool lisp_read_one(Lisp *L, const char *src, Value **out) {
    ReadJob job = {src, NULL};
    bool ok = lisp_run(L, read_one_thunk, &job);
    *out = ok ? job.result : NULL;
    return ok;
}
