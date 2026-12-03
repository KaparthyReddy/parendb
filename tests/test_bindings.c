#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "db/bindings.h"
#include "db/db.h"
#include "harness.h"
#include "lisp/builtins.h"
#include "lisp/eval.h"
#include "lisp/printer.h"
#include "lisp/value.h"

static char path[256];

static void cleanup(void) {
    char journal[300];
    unlink(path);
    snprintf(journal, sizeof journal, "%s-journal", path);
    unlink(journal);
}

static void make_path(const char *name) {
    snprintf(path, sizeof path, "/tmp/parendb_%d_%s.db", (int)getpid(), name);
    cleanup();
}

typedef struct {
    Lisp *L;
    Database *db;
} Env;

static bool env_open(Env *e) {
    char err[256];
    e->L = NULL;
    e->db = db_open(path, 128, err, sizeof err);
    if (!e->db) {
        fprintf(stderr, "  open failed: %s\n", err);
        return false;
    }
    e->L = lisp_new();
    lisp_install_builtins(e->L);
    if (!db_install_bindings(e->L, e->db, err, sizeof err)) {
        fprintf(stderr, "  bindings failed: %s\n", err);
        return false;
    }
    return true;
}

static void env_close(Env *e) {
    if (e->L) {
        lisp_free(e->L);
    }
    if (e->db) {
        db_close(e->db);
    }
}

static bool start(Env *e, const char *name) {
    make_path(name);
    return env_open(e);
}

static void finish(Env *e) {
    env_close(e);
    cleanup();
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

#define PEOPLE_SETUP                                                                   \
    "(create-table people (id int) (name text) (age int))"                             \
    "(insert-all people '((1 \"ann\" 31) (2 \"bob\" 25) (3 \"cy\" 47) (4 \"di\" 25) (5 \"ed\" 38)))"

static void test_create_and_insert(void) {
    Env e;
    if (!start(&e, "b_create")) {
        return;
    }
    Lisp *L = e.L;
    CHECK_EVAL(L, "(create-table people (id int) (name text) (age int))", "people");
    CHECK_EVAL(L, "(tables)", "(people)");
    CHECK_EVAL(L, "(schema people)", "((id int) (name text) (age int))");
    CHECK_EVAL(L, "(insert people 1 \"ann\" 31)", "1");
    CHECK_EVAL(L, "(insert people nil \"bob\" 25)", "2");
    CHECK_EVAL(L, "(insert people 10 \"cy\" nil)", "10");
    CHECK_EVAL(L, "(insert people nil \"di\" 25)", "11");
    CHECK_EVAL(L, "(select people)",
               "((1 \"ann\" 31) (2 \"bob\" 25) (10 \"cy\" nil) (11 \"di\" 25))");
    CHECK_EVAL(L, "(count people)", "4");
    CHECK_EVAL_ERR(L, "(insert people 1 \"dup\" 1)", "duplicate key 1");
    CHECK_EVAL_ERR(L, "(insert people 20 \"x\")", "has 3 columns");
    CHECK_EVAL_ERR(L, "(insert people 20 5 5)", "expects text");
    CHECK_EVAL_ERR(L, "(insert people 20 \"x\" 1.5)", "expects int");
    CHECK_EVAL_ERR(L, "(insert people \"k\" \"x\" 1)", "expects int");
    CHECK_EVAL_ERR(L, "(insert nope 1)", "no such table: nope");
    CHECK_EVAL(L, "(count people)", "4");
    CHECK_EVAL_ERR(L, "(create-table people (id int))", "already exists");
    CHECK_EVAL_ERR(L, "(create-table bad1 (x text))", "primary key");
    CHECK_EVAL_ERR(L, "(create-table bad2 (id int) (id int))", "duplicate column");
    CHECK_EVAL_ERR(L, "(create-table bad3 (id int) (v blob))", "unknown column type");
    CHECK_EVAL_ERR(L, "(create-table bad4)", "usage");
    CHECK_EVAL_ERR(L, "(create-table :x (id int))", "invalid table name");
    CHECK_EVAL_ERR(L, "(create-table bad5 (id int) (:v text))", "invalid column name");
    CHECK_EVAL(L, "(tables)", "(people)");
    CHECK_EVAL(L, "(create-table prices (id int) (amt real))", "prices");
    CHECK_EVAL(L, "(insert prices 1 5)", "1");
    CHECK_EVAL(L, "(insert prices 2 2.5)", "2");
    CHECK_EVAL(L, "(get prices 1)", "(1 5.0)");
    CHECK_EVAL(L, "(select prices :cols (amt) :order amt :desc t)", "((5.0) (2.5))");
    finish(&e);
}

static void test_select_options(void) {
    Env e;
    if (!start(&e, "b_select")) {
        return;
    }
    Lisp *L = e.L;
    CHECK_EVAL(L, PEOPLE_SETUP, "5");
    CHECK_EVAL(L, "(select people :cols (name) :where (> age 30))", "((\"ann\") (\"cy\") (\"ed\"))");
    CHECK_EVAL(L, "(select people :cols (name age) :order age)",
               "((\"bob\" 25) (\"di\" 25) (\"ann\" 31) (\"ed\" 38) (\"cy\" 47))");
    CHECK_EVAL(L, "(select people :cols (name age) :order age :desc t)",
               "((\"cy\" 47) (\"ed\" 38) (\"ann\" 31) (\"bob\" 25) (\"di\" 25))");
    CHECK_EVAL(L, "(select people :cols (id) :limit 2)", "((1) (2))");
    CHECK_EVAL(L, "(select people :cols (id) :limit 2 :offset 1)", "((2) (3))");
    CHECK_EVAL(L, "(select people :cols (name) :order age :limit 2 :offset 1)",
               "((\"di\") (\"ann\"))");
    CHECK_EVAL(L, "(select people :cols (name) :order name :desc t)",
               "((\"ed\") (\"di\") (\"cy\") (\"bob\") (\"ann\"))");
    CHECK_EVAL(L, "(select people :id 3)", "((3 \"cy\" 47))");
    CHECK_EVAL(L, "(select people :id 99)", "nil");
    CHECK_EVAL(L, "(select people :id 3 :where (> age 100))", "nil");
    CHECK_EVAL(L, "(select people :cols (id (* age 2)) :where (= id 2))", "((2 50))");
    CHECK_EVAL(L, "(select people :limit 0)", "nil");
    CHECK_EVAL(L, "(select people :cols (id) :order name :where (> age 30))", "((1) (3) (5))");
    CHECK_EVAL(L, "(select people :cols * :id 1)", "((1 \"ann\" 31))");
    CHECK_EVAL_ERR(L, "(select people :order (if (= id 1) \"x\" 1))", "all numbers or all strings");
    CHECK_EVAL_ERR(L, "(select people :bogus 1)", "unknown");
    CHECK_EVAL_ERR(L, "(select people :where)", "keyword/value pairs");
    CHECK_EVAL_ERR(L, "(select nope)", "no such table: nope");
    finish(&e);
}

static void test_count_and_get(void) {
    Env e;
    if (!start(&e, "b_count")) {
        return;
    }
    Lisp *L = e.L;
    CHECK_EVAL(L, PEOPLE_SETUP, "5");
    CHECK_EVAL(L, "(count people)", "5");
    CHECK_EVAL(L, "(count people :where (= age 25))", "2");
    CHECK_EVAL(L, "(get people 3)", "(3 \"cy\" 47)");
    CHECK_EVAL(L, "(get people 42)", "nil");
    CHECK_EVAL_ERR(L, "(get people \"x\")", "integer");
    finish(&e);
}

static void test_update_and_delete(void) {
    Env e;
    if (!start(&e, "b_update")) {
        return;
    }
    Lisp *L = e.L;
    CHECK_EVAL(L, PEOPLE_SETUP, "5");
    CHECK_EVAL_ERR(L, "(update people :set ((id 9)))", "primary key");
    CHECK_EVAL_ERR(L, "(update people :set ((nope 1)))", "no such column");
    CHECK_EVAL_ERR(L, "(update people :where (= id 2))", ":set is required");
    CHECK_EVAL_ERR(L, "(update people :set ((age \"x\")) :where (= id 2))", "expects int");
    CHECK_EVAL(L, "(get people 2)", "(2 \"bob\" 25)");
    CHECK_EVAL_ERR(L, "(update people :set ((age (/ 1 0))) :where (= id 2))", "division by zero");
    CHECK_EVAL(L, "(get people 2)", "(2 \"bob\" 25)");

    CHECK_EVAL(L, "(update people :set ((age (+ age 1))) :where (= age 25))", "2");
    CHECK_EVAL(L, "(select people :cols (age) :where (< age 27))", "((26) (26))");
    CHECK_EVAL(L, "(update people :set ((name (upcase name)) (age 0)) :where (= id 1))", "1");
    CHECK_EVAL(L, "(get people 1)", "(1 \"ANN\" 0)");
    CHECK_EVAL(L, "(update people :set ((age (+ age 1))))", "5");
    CHECK_EVAL(L, "(get people 1)", "(1 \"ANN\" 1)");
    CHECK_EVAL(L, "(delete people :where (> age 40))", "1");
    CHECK_EVAL(L, "(count people)", "4");
    CHECK_EVAL(L, "(delete people)", "4");
    CHECK_EVAL(L, "(count people)", "0");
    CHECK_EVAL(L, "(select people)", "nil");
    finish(&e);
}

static void test_lexical_scope(void) {
    Env e;
    if (!start(&e, "b_lexical")) {
        return;
    }
    Lisp *L = e.L;
    CHECK_EVAL(L, PEOPLE_SETUP, "5");
    CHECK_EVAL(L, "(define (older-than n) (select people :cols (name) :where (> age n)))", "older-than");
    CHECK_EVAL(L, "(older-than 40)", "((\"cy\"))");
    CHECK_EVAL(L, "(older-than 30)", "((\"ann\") (\"cy\") (\"ed\"))");
    CHECK_EVAL(L,
               "(let ((lo 26) (hi 40)) (select people :cols (id) :where (and (> age lo) (< age hi))))",
               "((1) (5))");
    CHECK_EVAL(L, "(let ((age 100)) (select people :cols (id) :where (> age 40)))", "((3))");
    finish(&e);
}

static void test_nested_queries(void) {
    Env e;
    if (!start(&e, "b_nested")) {
        return;
    }
    Lisp *L = e.L;
    CHECK_EVAL(L, "(create-table users (id int) (name text))", "users");
    CHECK_EVAL(L, "(create-table orders (id int) (user int) (total real))", "orders");
    CHECK_EVAL(L, "(insert-all users '((1 \"a\") (2 \"b\") (3 \"c\")))", "3");
    CHECK_EVAL(L, "(insert-all orders '((1 1 9.5) (2 1 3.0) (3 3 7.25)))", "3");
    CHECK_EVAL(L,
               "(defproc order-total (uid) (reduce + 0.0 (map (lambda (r) (nth r 2)) "
               "(select orders :where (= user uid)))))",
               "order-total");
    CHECK_EVAL(L, "(select users :cols (name (order-total id)))",
               "((\"a\" 12.5) (\"b\" 0.0) (\"c\" 7.25))");
    CHECK_EVAL(L, "(defproc has-orders? (uid) (> (count orders :where (= user uid)) 0))",
               "has-orders?");
    CHECK_EVAL(L, "(select users :cols (name) :where (has-orders? id))", "((\"a\") (\"c\"))");
    finish(&e);
}

static void test_transactions(void) {
    Env e;
    if (!start(&e, "b_txn")) {
        return;
    }
    Lisp *L = e.L;
    CHECK_EVAL(L, "(create-table acct (id int) (bal int))", "acct");
    CHECK_EVAL(L, "(insert-all acct '((1 100) (2 50)))", "2");
    CHECK_EVAL(L, "(txn-begin)", "t");
    CHECK_EVAL(L, "(insert acct 3 10)", "3");
    CHECK_EVAL(L, "(count acct)", "3");
    CHECK_EVAL(L, "(txn-rollback)", "t");
    CHECK_EVAL(L, "(count acct)", "2");
    CHECK_EVAL(L, "(txn-begin)", "t");
    CHECK_EVAL(L, "(insert acct 3 10)", "3");
    CHECK_EVAL(L, "(txn-commit)", "t");
    CHECK_EVAL(L, "(count acct)", "3");
    CHECK_EVAL(L,
               "(transaction (lambda () (update acct :set ((bal (- bal 10))) :where (= id 1)) "
               "(update acct :set ((bal (+ bal 10))) :where (= id 2)) 'ok))",
               "ok");
    CHECK_EVAL(L, "(select acct :cols (bal) :order id)", "((90) (60) (10))");
    CHECK_EVAL_ERR(L, "(transaction (lambda () (insert acct 4 1) (error \"boom\")))", "boom");
    CHECK_EVAL(L, "(count acct)", "3");
    CHECK_EVAL_ERR(L, "(txn-commit)", "no active transaction");
    CHECK_EVAL(L, "(txn-begin)", "t");
    CHECK_EVAL_ERR(L, "(txn-begin)", "already active");
    CHECK_EVAL_ERR(L, "(transaction (lambda () 1))", "already active");
    CHECK_EVAL(L, "(txn-rollback)", "t");
    CHECK_EVAL_ERR(L, "(insert-all acct '((20 1) (21 2) (20 3)))", "duplicate key 20");
    CHECK_EVAL(L, "(count acct)", "3");
    finish(&e);
}

static void test_purity(void) {
    Env e;
    if (!start(&e, "b_pure")) {
        return;
    }
    Lisp *L = e.L;
    CHECK_EVAL(L, PEOPLE_SETUP, "5");
    CHECK_EVAL_ERR(L, "(select people :where (begin (delete people) t))", "side effects");
    CHECK_EVAL_ERR(L, "(select people :where (begin (define zz 1) t))", "side effects");
    CHECK_EVAL(L, "(count people)", "5");
    CHECK_INT(L->pure, 0);
    finish(&e);
}

static void test_persistence(void) {
    Env e;
    if (!start(&e, "b_persist")) {
        return;
    }
    Lisp *L = e.L;
    CHECK_EVAL(L, "(create-table kv (id int) (v text))", "kv");
    CHECK_EVAL(L, "(insert kv nil \"hello\")", "1");
    CHECK_EVAL(L, "(defproc shout (s) (upcase s))", "shout");
    CHECK_EVAL(L, "(defproc shout (s) (str (upcase s) \"!\"))", "shout");
    CHECK_EVAL(L, "(procs)", "(shout)");
    env_close(&e);

    if (!env_open(&e)) {
        env_close(&e);
        cleanup();
        return;
    }
    L = e.L;
    CHECK_EVAL(L, "(tables)", "(kv)");
    CHECK_EVAL(L, "(procs)", "(shout)");
    CHECK_EVAL(L, "(select kv :cols ((shout v)))", "((\"HELLO!\"))");
    CHECK_EVAL(L, "(txn-begin)", "t");
    CHECK_EVAL(L, "(defproc temp1 (x) x)", "temp1");
    CHECK_EVAL(L, "(txn-rollback)", "t");
    CHECK_EVAL(L, "(procs)", "(shout)");
    finish(&e);
}

static void test_scan_memory(void) {
    Env e;
    if (!start(&e, "b_memory")) {
        return;
    }
    Lisp *L = e.L;
    CHECK_EVAL(L, "(create-table big (id int) (n int) (label text))", "big");
    CHECK_EVAL(L, "(insert-all big (map (lambda (i) (list i (* i 2) (str \"row\" i))) (range 1 2001)))",
               "2000");
    lisp_gc(L);
    size_t before = L->object_count;
    CHECK_EVAL(L, "(length (select big :where (> id 1990)))", "10");
    CHECK(L->object_count - before < 2000);
    lisp_gc(L);
    before = L->object_count;
    CHECK_EVAL(L, "(count big :where (> n 100))", "1950");
    CHECK(L->object_count - before < 100);
    finish(&e);
}

static void test_limits_and_drop(void) {
    Env e;
    if (!start(&e, "b_limits")) {
        return;
    }
    Lisp *L = e.L;
    CHECK_EVAL(L, "(create-table docs (id int) (body text))", "docs");
    CHECK_EVAL_ERR(L,
                   "(insert docs 1 (reduce (lambda (a x) (string-append a \"0123456789\")) \"\" (range 200)))",
                   "row too large");
    CHECK_EVAL(L, "(count docs)", "0");
    CHECK_EVAL(L, "(insert docs 1 \"small\")", "1");
    CHECK_EVAL(L, "(create-table tmp (id int))", "tmp");
    CHECK_EVAL(L, "(drop-table tmp)", "tmp");
    CHECK_EVAL_ERR(L, "(select tmp)", "no such table: tmp");
    CHECK_EVAL(L, "(tables)", "(docs)");
    CHECK_EVAL_ERR(L, "(drop-table tmp)", "no such table");
    CHECK_EVAL_ERR(L, "(map select '(1))", "special form");
    finish(&e);
}

int main(void) {
    RUN_TEST(test_create_and_insert);
    RUN_TEST(test_select_options);
    RUN_TEST(test_count_and_get);
    RUN_TEST(test_update_and_delete);
    RUN_TEST(test_lexical_scope);
    RUN_TEST(test_nested_queries);
    RUN_TEST(test_transactions);
    RUN_TEST(test_purity);
    RUN_TEST(test_persistence);
    RUN_TEST(test_scan_memory);
    RUN_TEST(test_limits_and_drop);
    return test_report();
}
