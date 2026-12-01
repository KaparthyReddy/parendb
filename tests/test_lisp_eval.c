#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "harness.h"
#include "lisp/builtins.h"
#include "lisp/eval.h"
#include "lisp/printer.h"
#include "lisp/value.h"

static Lisp *new_lisp(void) {
    Lisp *L = lisp_new();
    lisp_install_builtins(L);
    return L;
}

static char *copy(const char *s) {
    size_t n = strlen(s);
    char *p = malloc(n + 1);
    memcpy(p, s, n + 1);
    return p;
}

static char *ev(Lisp *L, const char *src) {
    Value *v = NULL;
    if (!lisp_eval_string(L, src, &v)) {
        char buf[LISP_ERROR_MAX + 8];
        snprintf(buf, sizeof buf, "ERR: %s", L->error);
        return copy(buf);
    }
    return lisp_to_string(L, v, true);
}

#define CHECK_EVAL(L, src, expected)                \
    do {                                            \
        char *s_ = ev((L), (src));                  \
        CHECK_STR(s_, (expected));                  \
        free(s_);                                   \
    } while (0)

#define CHECK_EVAL_ERR(L, src, needle)                          \
    do {                                                        \
        char *s_ = ev((L), (src));                              \
        CHECK(strncmp(s_, "ERR: ", 5) == 0);                    \
        CHECK(strstr(s_, (needle)) != NULL);                    \
        if (strstr(s_, (needle)) == NULL) {                     \
            fprintf(stderr, "    got: %s\n", s_);               \
        }                                                       \
        free(s_);                                               \
    } while (0)

static void capture(void *ud, const char *s, size_t n) {
    sb_append((StrBuf *)ud, s, n);
}

static void test_arithmetic(void) {
    Lisp *L = new_lisp();
    CHECK_EVAL(L, "(+ 1 2 3)", "6");
    CHECK_EVAL(L, "(+)", "0");
    CHECK_EVAL(L, "(*)", "1");
    CHECK_EVAL(L, "(+ 5)", "5");
    CHECK_EVAL(L, "(- 10 3 2)", "5");
    CHECK_EVAL(L, "(- 5)", "-5");
    CHECK_EVAL(L, "(- 5.5)", "-5.5");
    CHECK_EVAL(L, "(* 2 3.5)", "7.0");
    CHECK_EVAL(L, "(+ 1 2.5)", "3.5");
    CHECK_EVAL(L, "(/ 10 2)", "5");
    CHECK_EVAL(L, "(/ 7 2)", "3.5");
    CHECK_EVAL(L, "(/ 1 4)", "0.25");
    CHECK_EVAL(L, "(/ 4)", "0.25");
    CHECK_EVAL(L, "(/ 100 5 2)", "10");
    CHECK_EVAL(L, "(/ 9 3 2)", "1.5");
    CHECK_EVAL(L, "(mod 7 3)", "1");
    CHECK_EVAL(L, "(mod -7 3)", "2");
    CHECK_EVAL(L, "(mod 7 -3)", "-2");
    CHECK_EVAL(L, "(quotient 7 2)", "3");
    CHECK_EVAL(L, "(quotient -7 2)", "-3");
    CHECK_EVAL(L, "(+ 9223372036854775807 1)", "-9223372036854775808");
    CHECK_EVAL(L, "(abs -4)", "4");
    CHECK_EVAL(L, "(abs -4.5)", "4.5");
    CHECK_EVAL(L, "(min 3 1 2)", "1");
    CHECK_EVAL(L, "(max 3 1 2)", "3");
    CHECK_EVAL(L, "(max 1 2.5)", "2.5");
    CHECK_EVAL(L, "(floor 3.7)", "3");
    CHECK_EVAL(L, "(floor -3.2)", "-4");
    CHECK_EVAL(L, "(ceil 3.2)", "4");
    CHECK_EVAL(L, "(round 2.5)", "3");
    CHECK_EVAL(L, "(round 2.4)", "2");
    CHECK_EVAL(L, "(floor 5)", "5");
    CHECK_EVAL(L, "(sqrt 16)", "4.0");
    CHECK_EVAL(L, "(int 3.9)", "3");
    CHECK_EVAL(L, "(int -3.9)", "-3");
    CHECK_EVAL(L, "(float 3)", "3.0");
    CHECK_EVAL_ERR(L, "(/ 1 0)", "division by zero");
    CHECK_EVAL_ERR(L, "(/ 1.0 0)", "division by zero");
    CHECK_EVAL_ERR(L, "(mod 1 0)", "division by zero");
    CHECK_EVAL_ERR(L, "(+ 1 \"a\")", "expected number");
    CHECK_EVAL_ERR(L, "(sqrt -1)", "negative");
    lisp_free(L);
}

static void test_comparison(void) {
    Lisp *L = new_lisp();
    CHECK_EVAL(L, "(= 1 1)", "t");
    CHECK_EVAL(L, "(= 1 2)", "nil");
    CHECK_EVAL(L, "(= 1 1.0)", "t");
    CHECK_EVAL(L, "(< 1 2 3)", "t");
    CHECK_EVAL(L, "(< 1 3 2)", "nil");
    CHECK_EVAL(L, "(>= 3 3)", "t");
    CHECK_EVAL(L, "(<= 3 2)", "nil");
    CHECK_EVAL(L, "(> 3 2)", "t");
    CHECK_EVAL(L, "(= \"a\" \"a\")", "t");
    CHECK_EVAL(L, "(< \"a\" \"b\")", "t");
    CHECK_EVAL(L, "(> \"abc\" \"ab\")", "t");
    CHECK_EVAL(L, "(= 'x 'x)", "t");
    CHECK_EVAL(L, "(= 1 \"1\")", "nil");
    CHECK_EVAL(L, "(not nil)", "t");
    CHECK_EVAL(L, "(not 0)", "nil");
    CHECK_EVAL(L, "(equal? '(1 2) '(1 2))", "t");
    CHECK_EVAL(L, "(eq? 'a 'a)", "t");
    CHECK_EVAL(L, "(eq? '(1) '(1))", "nil");
    CHECK_EVAL(L, "(eq? 1 1)", "t");
    CHECK_EVAL_ERR(L, "(< 1 \"a\")", "cannot compare");
    lisp_free(L);
}

static void test_special_forms(void) {
    Lisp *L = new_lisp();
    CHECK_EVAL(L, "(quote x)", "x");
    CHECK_EVAL(L, "'(1 2)", "(1 2)");
    CHECK_EVAL(L, ":from", ":from");
    CHECK_EVAL(L, "(if t 1 2)", "1");
    CHECK_EVAL(L, "(if nil 1 2)", "2");
    CHECK_EVAL(L, "(if nil 1)", "nil");
    CHECK_EVAL(L, "(if 0 'yes 'no)", "yes");
    CHECK_EVAL(L, "(cond (nil 1) (t 2))", "2");
    CHECK_EVAL(L, "(cond (nil 1))", "nil");
    CHECK_EVAL(L, "(cond ((= 1 2) 'a) (else 'b))", "b");
    CHECK_EVAL(L, "(cond (5))", "5");
    CHECK_EVAL(L, "(begin 1 2 3)", "3");
    CHECK_EVAL(L, "(begin)", "nil");
    CHECK_EVAL(L, "(and)", "t");
    CHECK_EVAL(L, "(and 1 2)", "2");
    CHECK_EVAL(L, "(and 1 nil 3)", "nil");
    CHECK_EVAL(L, "(or)", "nil");
    CHECK_EVAL(L, "(or nil 2)", "2");
    CHECK_EVAL(L, "(or nil nil)", "nil");
    CHECK_EVAL(L, "(when t 1 2)", "2");
    CHECK_EVAL(L, "(when nil 1)", "nil");
    CHECK_EVAL(L, "(unless nil 5)", "5");
    CHECK_EVAL(L, "(unless t 5)", "nil");
    CHECK_EVAL(L, "(let ((a 1) (b 2)) (+ a b))", "3");
    CHECK_EVAL(L, "(let ((a 1)) (let ((a 2)) a))", "2");
    CHECK_EVAL(L, "(let* ((a 1) (b (+ a 1))) (* a b))", "2");
    CHECK_EVAL(L, "(let () 7)", "7");
    CHECK_EVAL_ERR(L, "(let ((a 1) (b a)) b)", "unbound variable: a");
    CHECK_EVAL_ERR(L, "(let ((a)) a)", "malformed");
    CHECK_EVAL_ERR(L, "(if)", "bad syntax");
    CHECK_EVAL_ERR(L, "(define)", "bad syntax");
    CHECK_EVAL_ERR(L, "(quote)", "bad syntax");
    lisp_free(L);
}

static void test_define_and_lambda(void) {
    Lisp *L = new_lisp();
    CHECK_EVAL(L, "(define x 10)", "x");
    CHECK_EVAL(L, "x", "10");
    CHECK_EVAL(L, "(define (sq n) (* n n))", "sq");
    CHECK_EVAL(L, "(sq 7)", "49");
    CHECK_EVAL(L, "sq", "#<lambda sq>");
    CHECK_EVAL(L, "(define f (lambda (a) a))", "f");
    CHECK_EVAL(L, "f", "#<lambda f>");
    CHECK_EVAL(L, "(lambda (x) x)", "#<lambda>");
    CHECK_EVAL(L, "+", "#<builtin +>");
    CHECK_EVAL(L, "((lambda (a b) (+ a b)) 1 2)", "3");
    CHECK_EVAL(L, "(define (adder n) (lambda (x) (+ x n)))", "adder");
    CHECK_EVAL(L, "(define add5 (adder 5))", "add5");
    CHECK_EVAL(L, "(add5 3)", "8");
    CHECK_EVAL(L, "((lambda (a &rest r) r) 1 2 3)", "(2 3)");
    CHECK_EVAL(L, "((lambda (&rest r) r))", "nil");
    CHECK_EVAL(L, "(define (count-args &rest xs) (length xs))", "count-args");
    CHECK_EVAL(L, "(count-args 1 2 3)", "3");
    CHECK_EVAL_ERR(L, "((lambda (x) x))", "wrong number");
    CHECK_EVAL_ERR(L, "((lambda (x) x) 1 2)", "wrong number");
    CHECK_EVAL_ERR(L, "(sq 1 2)", "sq: wrong number");
    CHECK_EVAL_ERR(L, "(car 1 2)", "wrong number");
    CHECK_EVAL_ERR(L, "(lambda (1) 1)", "parameter");
    CHECK_EVAL_ERR(L, "(undefined-fn 1)", "unbound variable");
    CHECK_EVAL_ERR(L, "(1 2)", "not a function");
    lisp_free(L);
}

static void test_set_and_while(void) {
    Lisp *L = new_lisp();
    CHECK_EVAL(L, "(define n 1)", "n");
    CHECK_EVAL(L, "(set! n 5)", "5");
    CHECK_EVAL(L, "n", "5");
    CHECK_EVAL(L, "(let ((c 0)) (set! c (+ c 1)) (set! c (+ c 1)) c)", "2");
    CHECK_EVAL(L, "(define (make-counter) (let ((c 0)) (lambda () (set! c (+ c 1)) c)))",
               "make-counter");
    CHECK_EVAL(L, "(define c1 (make-counter))", "c1");
    CHECK_EVAL(L, "(c1)", "1");
    CHECK_EVAL(L, "(c1)", "2");
    CHECK_EVAL(L, "(let ((i 0) (s 0)) (while (< i 5) (set! s (+ s i)) (set! i (+ i 1))) s)", "10");
    CHECK_EVAL_ERR(L, "(set! nope 1)", "unbound variable");
    lisp_free(L);
}

static void test_recursion(void) {
    Lisp *L = new_lisp();
    CHECK_EVAL(L, "(define (fact n) (if (= n 0) 1 (* n (fact (- n 1)))))", "fact");
    CHECK_EVAL(L, "(fact 10)", "3628800");
    CHECK_EVAL(L, "(fact 20)", "2432902008176640000");
    CHECK_EVAL(L, "(define (loop n acc) (if (= n 0) acc (loop (- n 1) (+ acc 1))))", "loop");
    CHECK_EVAL(L, "(loop 50000 0)", "50000");
    CHECK_EVAL(L, "(define (inf n) (+ 1 (inf n)))", "inf");
    CHECK_EVAL_ERR(L, "(inf 1)", "too deep");
    CHECK_INT(L->eval_depth, 0);
    CHECK_EVAL(L, "(+ 1 1)", "2");
    lisp_free(L);
}

static void test_lists(void) {
    Lisp *L = new_lisp();
    CHECK_EVAL(L, "(list 1 2 3)", "(1 2 3)");
    CHECK_EVAL(L, "(cons 1 '(2 3))", "(1 2 3)");
    CHECK_EVAL(L, "(cons 1 2)", "(1 . 2)");
    CHECK_EVAL(L, "(car '(1 2))", "1");
    CHECK_EVAL(L, "(cdr '(1 2))", "(2)");
    CHECK_EVAL(L, "(car nil)", "nil");
    CHECK_EVAL(L, "(cadr '(1 2 3))", "2");
    CHECK_EVAL(L, "(length '(1 2 3))", "3");
    CHECK_EVAL(L, "(length nil)", "0");
    CHECK_EVAL(L, "(append '(1 2) '(3) '(4 5))", "(1 2 3 4 5)");
    CHECK_EVAL(L, "(append)", "nil");
    CHECK_EVAL(L, "(append '(1) 2)", "(1 . 2)");
    CHECK_EVAL(L, "(reverse '(1 2 3))", "(3 2 1)");
    CHECK_EVAL(L, "(nth '(a b c) 1)", "b");
    CHECK_EVAL(L, "(map (lambda (x) (* x x)) '(1 2 3))", "(1 4 9)");
    CHECK_EVAL(L, "(map + '(1 2 3) '(10 20 30))", "(11 22 33)");
    CHECK_EVAL(L, "(map + '(1 2 3) '(10 20))", "(11 22)");
    CHECK_EVAL(L, "(filter (lambda (x) (> x 1)) '(1 2 3))", "(2 3)");
    CHECK_EVAL(L, "(reduce + 0 '(1 2 3 4))", "10");
    CHECK_EVAL(L, "(range 4)", "(0 1 2 3)");
    CHECK_EVAL(L, "(range 2 5)", "(2 3 4)");
    CHECK_EVAL(L, "(range 0 10 3)", "(0 3 6 9)");
    CHECK_EVAL(L, "(range 3 0 -1)", "(3 2 1)");
    CHECK_EVAL(L, "(range 0)", "nil");
    CHECK_EVAL(L, "(apply + '(1 2 3))", "6");
    CHECK_EVAL(L, "(apply + 1 2 '(3))", "6");
    CHECK_EVAL(L, "(member 2 '(1 2 3))", "(2 3)");
    CHECK_EVAL(L, "(member 9 '(1 2))", "nil");
    CHECK_EVAL(L, "(assoc 'b '((a 1) (b 2)))", "(b 2)");
    CHECK_EVAL(L, "(assoc 'z '((a 1)))", "nil");
    CHECK_EVAL(L, "(null? nil)", "t");
    CHECK_EVAL(L, "(null? '(1))", "nil");
    CHECK_EVAL(L, "(pair? '(1))", "t");
    CHECK_EVAL(L, "(list? '(1 2))", "t");
    CHECK_EVAL(L, "(list? 5)", "nil");
    CHECK_EVAL(L, "(number? 1)", "t");
    CHECK_EVAL(L, "(integer? 1.5)", "nil");
    CHECK_EVAL(L, "(real? 1.5)", "t");
    CHECK_EVAL(L, "(string? \"x\")", "t");
    CHECK_EVAL(L, "(symbol? 'a)", "t");
    CHECK_EVAL(L, "(function? car)", "t");
    CHECK_EVAL(L, "(function? (lambda () 1))", "t");
    CHECK_EVAL_ERR(L, "(nth '(a b) 5)", "out of range");
    CHECK_EVAL_ERR(L, "(car 5)", "expected list");
    CHECK_EVAL_ERR(L, "(length 5)", "expected list");
    CHECK_EVAL_ERR(L, "(range 1 5 0)", "step");
    lisp_free(L);
}

static void test_sort(void) {
    Lisp *L = new_lisp();
    CHECK_EVAL(L, "(sort '(3 1 2) <)", "(1 2 3)");
    CHECK_EVAL(L, "(sort '(3 1 2) >)", "(3 2 1)");
    CHECK_EVAL(L, "(sort '(\"b\" \"a\" \"c\") <)", "(\"a\" \"b\" \"c\")");
    CHECK_EVAL(L, "(sort '() <)", "nil");
    CHECK_EVAL(L, "(sort '(1) <)", "(1)");
    CHECK_EVAL(L,
               "(sort '((1 a) (0 b) (1 c) (0 d)) (lambda (x y) (< (car x) (car y))))",
               "((0 b) (0 d) (1 a) (1 c))");
    CHECK_EVAL(L, "(nth (sort (range 100 0 -1) <) 0)", "1");
    CHECK_EVAL(L, "(length (sort (range 100 0 -1) <))", "100");
    lisp_free(L);
}

static void test_strings(void) {
    Lisp *L = new_lisp();
    CHECK_EVAL(L, "(str \"a\" 1 'b 2.5)", "\"a1b2.5\"");
    CHECK_EVAL(L, "(str)", "\"\"");
    CHECK_EVAL(L, "(string-length \"hello\")", "5");
    CHECK_EVAL(L, "(string-append \"a\" \"b\" \"c\")", "\"abc\"");
    CHECK_EVAL(L, "(string-append)", "\"\"");
    CHECK_EVAL(L, "(substring \"hello\" 1 3)", "\"el\"");
    CHECK_EVAL(L, "(substring \"hello\" 2)", "\"llo\"");
    CHECK_EVAL(L, "(upcase \"abC\")", "\"ABC\"");
    CHECK_EVAL(L, "(downcase \"AbC\")", "\"abc\"");
    CHECK_EVAL(L, "(string-contains \"hello\" \"ell\")", "t");
    CHECK_EVAL(L, "(string-contains \"hello\" \"xyz\")", "nil");
    CHECK_EVAL(L, "(string-contains \"hello\" \"\")", "t");
    CHECK_EVAL(L, "(string->number \"42\")", "42");
    CHECK_EVAL(L, "(string->number \"3.5\")", "3.5");
    CHECK_EVAL(L, "(string->number \"abc\")", "nil");
    CHECK_EVAL(L, "(number->string 12)", "\"12\"");
    CHECK_EVAL_ERR(L, "(substring \"abc\" 2 9)", "range");
    CHECK_EVAL_ERR(L, "(string-length 5)", "expected string");
    lisp_free(L);
}

static void test_io_and_errors(void) {
    Lisp *L = new_lisp();
    StrBuf out;
    sb_init(&out);
    L->write_fn = capture;
    L->write_ud = &out;
    CHECK_EVAL(L, "(display \"hi\")", "nil");
    CHECK_EVAL(L, "(display 42)", "nil");
    CHECK_EVAL(L, "(newline)", "nil");
    CHECK_EVAL(L, "(print \"q\")", "nil");
    CHECK_EVAL(L, "(print '(1 \"a\"))", "nil");
    CHECK_EVAL(L, "(for-each display '(1 2))", "nil");
    CHECK_STR(out.data, "hi42\n\"q\"\n(1 \"a\")\n12");
    sb_free(&out);
    L->write_fn = NULL;
    L->write_ud = NULL;
    CHECK_EVAL_ERR(L, "(error \"bad thing\" 42)", "bad thing 42");
    CHECK_EVAL_ERR(L, "(assert (= 1 2))", "assertion failed");
    CHECK_EVAL_ERR(L, "(assert (= 1 2) \"math broke\")", "math broke");
    CHECK_EVAL(L, "(assert t)", "t");
    lisp_free(L);
}

static void test_purity(void) {
    Lisp *L = new_lisp();
    L->pure = 1;
    CHECK_EVAL_ERR(L, "(define z 1)", "side effects");
    CHECK_EVAL_ERR(L, "(let ((a 1)) (set! a 2))", "side effects");
    CHECK_EVAL_ERR(L, "(defproc p (x) x)", "side effects");
    CHECK_EVAL(L, "(+ 1 2)", "3");
    CHECK_INT(L->pure, 1);
    L->pure = 0;
    CHECK_EVAL(L, "(define z 1)", "z");
    lisp_free(L);
}

static void test_checkpoint_rewind(void) {
    Lisp *L = new_lisp();
    size_t before = L->object_count;
    Value *cp = lisp_checkpoint(L);
    char *s = ev(L, "(map (lambda (x) (* x x)) (range 20))");
    CHECK_STR(s, "(0 1 4 9 16 25 36 49 64 81 100 121 144 169 196 225 256 289 324 361)");
    free(s);
    CHECK(L->object_count > before);
    lisp_rewind(L, cp);
    CHECK_INT(L->object_count, before);
    CHECK_EVAL(L, "(+ 1 1)", "2");
    lisp_free(L);
}

typedef struct {
    char name[32];
    long nparams;
    long nbody;
    int calls;
} HookState;

static void proc_hook(Lisp *L, Value *name, Value *params, Value *body, void *ud) {
    HookState *h = ud;
    h->calls++;
    snprintf(h->name, sizeof h->name, "%s", name->u.sym.name);
    h->nparams = lisp_list_length(L, params);
    h->nbody = lisp_list_length(L, body);
}

static void test_defproc_hook(void) {
    Lisp *L = new_lisp();
    HookState h;
    memset(&h, 0, sizeof h);
    L->proc_hook = proc_hook;
    L->proc_hook_ud = &h;
    CHECK_EVAL(L, "(defproc add (a b) (+ a b))", "add");
    CHECK_EVAL(L, "(add 2 3)", "5");
    CHECK_STR(h.name, "add");
    CHECK_INT(h.nparams, 2);
    CHECK_INT(h.nbody, 1);
    CHECK_INT(h.calls, 1);
    CHECK_EVAL(L, "(define (f x) x)", "f");
    CHECK_INT(h.calls, 1);
    lisp_free(L);
}

static void test_gc_with_eval(void) {
    Lisp *L = new_lisp();
    CHECK_EVAL(L, "(define (adder n) (lambda (x) (+ x n)))", "adder");
    CHECK_EVAL(L, "(define add2 (adder 2))", "add2");
    CHECK_EVAL(L, "(length (map (lambda (x) (* x 2)) (range 1000)))", "1000");
    size_t before = L->object_count;
    lisp_gc(L);
    CHECK(L->object_count < before);
    CHECK_EVAL(L, "(add2 5)", "7");
    CHECK_EVAL(L, "(adder 10)", "#<lambda>");
    lisp_free(L);
}

int main(void) {
    RUN_TEST(test_arithmetic);
    RUN_TEST(test_comparison);
    RUN_TEST(test_special_forms);
    RUN_TEST(test_define_and_lambda);
    RUN_TEST(test_set_and_while);
    RUN_TEST(test_recursion);
    RUN_TEST(test_lists);
    RUN_TEST(test_sort);
    RUN_TEST(test_strings);
    RUN_TEST(test_io_and_errors);
    RUN_TEST(test_purity);
    RUN_TEST(test_checkpoint_rewind);
    RUN_TEST(test_defproc_hook);
    RUN_TEST(test_gc_with_eval);
    return test_report();
}
