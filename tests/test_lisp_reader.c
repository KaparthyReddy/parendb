#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "harness.h"
#include "lisp/printer.h"
#include "lisp/reader.h"
#include "lisp/value.h"

static char *copy(const char *s) {
    size_t n = strlen(s);
    char *p = malloc(n + 1);
    memcpy(p, s, n + 1);
    return p;
}

static char *read_print(Lisp *L, const char *src, bool readable) {
    Value *v = NULL;
    if (!lisp_read_one(L, src, &v)) {
        char buf[LISP_ERROR_MAX + 8];
        snprintf(buf, sizeof buf, "ERR: %s", L->error);
        return copy(buf);
    }
    if (!v) {
        return copy("EOF");
    }
    return lisp_to_string(L, v, readable);
}

#define CHECK_READ(L, src, expected)                                \
    do {                                                            \
        char *s_ = read_print((L), (src), true);                    \
        CHECK_STR(s_, (expected));                                  \
        free(s_);                                                   \
    } while (0)

#define CHECK_READ_ERR(L, src, needle)                              \
    do {                                                            \
        Value *v_ = NULL;                                           \
        bool ok_ = lisp_read_one((L), (src), &v_);                  \
        CHECK(!ok_);                                                \
        CHECK(strstr((L)->error, (needle)) != NULL);                \
    } while (0)

static void test_atoms(void) {
    Lisp *L = lisp_new();
    CHECK_READ(L, "42", "42");
    CHECK_READ(L, "-7", "-7");
    CHECK_READ(L, "+5", "5");
    CHECK_READ(L, "0", "0");
    CHECK_READ(L, "9223372036854775807", "9223372036854775807");
    CHECK_READ(L, "-9223372036854775808", "-9223372036854775808");
    CHECK_READ(L, "3.14", "3.14");
    CHECK_READ(L, "-0.5", "-0.5");
    CHECK_READ(L, ".5", "0.5");
    CHECK_READ(L, "2.", "2.0");
    CHECK_READ(L, "1e3", "1000.0");
    CHECK_READ(L, "1e100", "1e+100");
    CHECK_READ(L, "0.1", "0.1");
    CHECK_READ(L, "foo", "foo");
    CHECK_READ(L, "+", "+");
    CHECK_READ(L, "-", "-");
    CHECK_READ(L, "1+", "1+");
    CHECK_READ(L, "->", "->");
    CHECK_READ(L, "...", "...");
    CHECK_READ(L, ":from", ":from");
    CHECK_READ(L, "nil", "nil");
    CHECK_READ(L, "()", "nil");
    lisp_free(L);
}

static void test_strings(void) {
    Lisp *L = lisp_new();
    CHECK_READ(L, "\"hi\"", "\"hi\"");
    CHECK_READ(L, "\"\"", "\"\"");
    CHECK_READ(L, "\"a\\nb\"", "\"a\\nb\"");
    CHECK_READ(L, "\"say \\\"x\\\"\"", "\"say \\\"x\\\"\"");
    CHECK_READ(L, "\"back\\\\slash\"", "\"back\\\\slash\"");
    CHECK_READ(L, "\"(not a list)\"", "\"(not a list)\"");
    CHECK_READ(L, "\"tab\\there\"", "\"tab\\there\"");
    char *s = read_print(L, "\"a\\nb\"", false);
    CHECK_STR(s, "a\nb");
    free(s);
    lisp_free(L);
}

static void test_lists_and_quote(void) {
    Lisp *L = lisp_new();
    CHECK_READ(L, "(1 2 3)", "(1 2 3)");
    CHECK_READ(L, "(a (b c) d)", "(a (b c) d)");
    CHECK_READ(L, "(())", "(nil)");
    CHECK_READ(L, "(1 \"two\" 3.5 four)", "(1 \"two\" 3.5 four)");
    CHECK_READ(L, "(+ 1 (* 2 3))", "(+ 1 (* 2 3))");
    CHECK_READ(L, "(select (name age) :from users)", "(select (name age) :from users)");
    CHECK_READ(L, "((1 2) (3 4))", "((1 2) (3 4))");
    CHECK_READ(L, "'x", "'x");
    CHECK_READ(L, "'(1 2)", "'(1 2)");
    CHECK_READ(L, "(quote x)", "'x");
    CHECK_READ(L, "''x", "''x");
    CHECK_READ(L, "(quote x y)", "(quote x y)");
    CHECK_READ(L, "(a 'b c)", "(a 'b c)");
    char *s = read_print(L, "'x", false);
    CHECK_STR(s, "(quote x)");
    free(s);
    lisp_free(L);
}

static void test_whitespace_and_comments(void) {
    Lisp *L = lisp_new();
    CHECK_READ(L, "  \t\n ( 1   2 ) ", "(1 2)");
    CHECK_READ(L, "; hi\n(1 ; two\n 2)", "(1 2)");
    CHECK_READ(L, "; only a comment", "EOF");
    CHECK_READ(L, "", "EOF");
    CHECK_READ(L, "   \n  ", "EOF");
    CHECK_READ(L, "foo;bar", "foo");
    lisp_free(L);
}

static void test_errors(void) {
    Lisp *L = lisp_new();
    CHECK_READ_ERR(L, "(1 2", "unclosed");
    CHECK_READ_ERR(L, ")", "unexpected");
    CHECK_READ_ERR(L, "'", "unexpected end");
    CHECK_READ_ERR(L, "\"abc", "unterminated");
    CHECK_READ_ERR(L, "\"\\q\"", "escape");
    CHECK_READ_ERR(L, "9223372036854775808", "out of range");
    CHECK_READ_ERR(L, "(1\n 2", "1:1");
    CHECK_READ_ERR(L, "\n\n)", "3:1");
    char *deep = malloc(601);
    memset(deep, '(', 600);
    deep[600] = '\0';
    CHECK_READ_ERR(L, deep, "too deep");
    free(deep);
    CHECK_READ(L, "(still works)", "(still works)");
    lisp_free(L);
}

static void test_multiple_forms(void) {
    Lisp *L = lisp_new();
    const char *src = "1 foo (3) ; trailing\n";
    Reader r;
    reader_init(&r, src, strlen(src));
    Value *v = reader_next(L, &r);
    CHECK(v && v->type == V_INT && v->u.integer == 1);
    v = reader_next(L, &r);
    CHECK(v == lisp_intern(L, "foo"));
    v = reader_next(L, &r);
    CHECK(v && v->type == V_CONS);
    CHECK(reader_next(L, &r) == NULL);
    lisp_free(L);
}

static void test_interning(void) {
    Lisp *L = lisp_new();
    CHECK(lisp_intern(L, "foo") == lisp_intern(L, "foo"));
    CHECK(lisp_intern(L, "foo") != lisp_intern(L, "Foo"));
    Value *a = NULL;
    Value *b = NULL;
    CHECK(lisp_read_one(L, "foo", &a));
    CHECK(lisp_read_one(L, "foo", &b));
    CHECK(a == b);
    CHECK(lisp_intern(L, "quote") == L->s_quote);
    lisp_free(L);
}

static void test_equal(void) {
    Lisp *L = lisp_new();
    Value *a = NULL;
    Value *b = NULL;
    Value *c = NULL;
    CHECK(lisp_read_one(L, "(1 \"x\" (y 2.5))", &a));
    CHECK(lisp_read_one(L, "(1 \"x\" (y 2.5))", &b));
    CHECK(lisp_read_one(L, "(1 \"x\" (y 2.6))", &c));
    CHECK(a != b);
    CHECK(lisp_equal(L, a, b));
    CHECK(!lisp_equal(L, a, c));
    CHECK(lisp_read_one(L, "1", &a));
    CHECK(lisp_read_one(L, "1.0", &b));
    CHECK(!lisp_equal(L, a, b));
    CHECK(lisp_read_one(L, "1", &c));
    CHECK(lisp_equal(L, a, c));
    lisp_free(L);
}

static void test_list_length(void) {
    Lisp *L = lisp_new();
    Value *v = NULL;
    CHECK(lisp_read_one(L, "(a b c)", &v));
    CHECK_INT(lisp_list_length(L, v), 3);
    CHECK_INT(lisp_list_length(L, L->nil), 0);
    Value *improper = lisp_cons(L, lisp_int(L, 1), lisp_int(L, 2));
    CHECK_INT(lisp_list_length(L, improper), -1);
    char *s = lisp_to_string(L, improper, true);
    CHECK_STR(s, "(1 . 2)");
    free(s);
    lisp_free(L);
}

static void test_gc(void) {
    Lisp *L = lisp_new();
    Value *v = NULL;
    CHECK(lisp_read_one(L, "(1 2 (3 4) \"five\" 6.5)", &v));
    CHECK(L->object_count > 0);
    lisp_gc(L);
    CHECK_INT(L->object_count, 0);

    CHECK(lisp_read_one(L, "(1 2 (3 4) \"five\" 6.5)", &v));
    lisp_root_push(L, v);
    lisp_gc(L);
    CHECK(L->object_count > 0);
    char *s = lisp_to_string(L, v, true);
    CHECK_STR(s, "(1 2 (3 4) \"five\" 6.5)");
    free(s);
    lisp_root_pop(L);
    lisp_gc(L);
    CHECK_INT(L->object_count, 0);

    CHECK(lisp_read_one(L, "(a b c)", &v));
    lisp_intern(L, "saved")->u.sym.global = v;
    lisp_gc(L);
    s = lisp_to_string(L, lisp_intern(L, "saved")->u.sym.global, true);
    CHECK_STR(s, "(a b c)");
    free(s);
    lisp_free(L);
}

static void thunk_throw(Lisp *L, void *ud) {
    (void)ud;
    lisp_throw(L, "boom %d", 42);
}

static void thunk_push_then_throw(Lisp *L, void *ud) {
    (void)ud;
    lisp_root_push(L, L->nil);
    lisp_root_push(L, L->nil);
    lisp_throw(L, "after pushes");
}

static void thunk_ok(Lisp *L, void *ud) {
    (void)L;
    *(int *)ud = 7;
}

static void test_run_and_throw(void) {
    Lisp *L = lisp_new();
    int out = 0;
    CHECK(lisp_run(L, thunk_ok, &out));
    CHECK_INT(out, 7);
    CHECK(!lisp_run(L, thunk_throw, NULL));
    CHECK_STR(L->error, "boom 42");
    lisp_root_push(L, L->nil);
    CHECK(!lisp_run(L, thunk_push_then_throw, NULL));
    CHECK_INT(L->root_count, 1);
    CHECK(lisp_run(L, thunk_ok, &out));
    CHECK_STR(L->error, "");
    lisp_free(L);
}

int main(void) {
    RUN_TEST(test_atoms);
    RUN_TEST(test_strings);
    RUN_TEST(test_lists_and_quote);
    RUN_TEST(test_whitespace_and_comments);
    RUN_TEST(test_errors);
    RUN_TEST(test_multiple_forms);
    RUN_TEST(test_interning);
    RUN_TEST(test_equal);
    RUN_TEST(test_list_length);
    RUN_TEST(test_gc);
    RUN_TEST(test_run_and_throw);
    return test_report();
}
