#ifndef PARENDB_LISP_VALUE_H
#define PARENDB_LISP_VALUE_H

#include <setjmp.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#if defined(__GNUC__)
#define LISP_NORETURN __attribute__((noreturn))
#define LISP_PRINTF(a, b) __attribute__((format(printf, a, b)))
#else
#define LISP_NORETURN
#define LISP_PRINTF(a, b)
#endif

#define LISP_SYM_BUCKETS 2048
#define LISP_ERROR_MAX 512

typedef struct Lisp Lisp;
typedef struct Value Value;
typedef Value *(*BuiltinFn)(Lisp *L, Value *args);
typedef Value *(*FexprFn)(Lisp *L, Value *args, Value *env);
typedef void (*LispThunk)(Lisp *L, void *ud);
typedef void (*ProcHook)(Lisp *L, Value *name, Value *params, Value *body, void *ud);
typedef void (*LispWriteFn)(void *ud, const char *s, size_t n);

typedef enum {
    V_NIL,
    V_INT,
    V_REAL,
    V_STR,
    V_SYM,
    V_CONS,
    V_BUILTIN,
    V_LAMBDA
} ValueType;

struct Value {
    ValueType type;
    bool marked;
    Value *next;
    union {
        int64_t integer;
        double real;
        struct {
            char *chars;
            size_t len;
        } str;
        struct {
            char *name;
            size_t len;
            Value *global;
            Value *chain;
        } sym;
        struct {
            Value *car;
            Value *cdr;
        } cons;
        struct {
            const char *name;
            BuiltinFn fn;
            FexprFn fexpr;
            int min_args;
            int max_args;
        } builtin;
        struct {
            Value *name;
            Value *params;
            Value *body;
            Value *env;
        } lambda;
    } u;
};

struct Lisp {
    Value *objects;
    size_t object_count;
    Value *nil;
    Value *sym_t;
    Value *buckets[LISP_SYM_BUCKETS];
    Value **roots;
    size_t root_count;
    size_t root_cap;
    jmp_buf *catch_buf;
    char error[LISP_ERROR_MAX];
    int eval_depth;
    int pure;
    void *userdata;
    LispWriteFn write_fn;
    void *write_ud;
    ProcHook proc_hook;
    void *proc_hook_ud;
    Value *s_quote;
    Value *s_if;
    Value *s_cond;
    Value *s_else;
    Value *s_define;
    Value *s_defproc;
    Value *s_set;
    Value *s_lambda;
    Value *s_let;
    Value *s_letstar;
    Value *s_begin;
    Value *s_and;
    Value *s_or;
    Value *s_when;
    Value *s_unless;
    Value *s_while;
    Value *s_rest;
};

Lisp *lisp_new(void);
void lisp_free(Lisp *L);
void lisp_gc(Lisp *L);
void lisp_root_push(Lisp *L, Value *v);
void lisp_root_pop(Lisp *L);
Value *lisp_checkpoint(const Lisp *L);
void lisp_rewind(Lisp *L, Value *checkpoint);

Value *lisp_alloc(Lisp *L, ValueType type);
Value *lisp_int(Lisp *L, int64_t i);
Value *lisp_real(Lisp *L, double r);
Value *lisp_str(Lisp *L, const char *s, size_t len);
Value *lisp_intern(Lisp *L, const char *name);
Value *lisp_intern_n(Lisp *L, const char *name, size_t len);
Value *lisp_cons(Lisp *L, Value *car, Value *cdr);
Value *lisp_reverse(Lisp *L, Value *list);
long lisp_list_length(const Lisp *L, const Value *list);
bool lisp_equal(Lisp *L, Value *a, Value *b);
void lisp_def_builtin(Lisp *L, const char *name, BuiltinFn fn, int min_args, int max_args);

LISP_NORETURN void lisp_throw(Lisp *L, const char *fmt, ...) LISP_PRINTF(2, 3);
bool lisp_run(Lisp *L, LispThunk fn, void *ud);

static inline Value *lisp_car(const Value *v) { return v->u.cons.car; }
static inline Value *lisp_cdr(const Value *v) { return v->u.cons.cdr; }
static inline bool lisp_is_cons(const Value *v) { return v->type == V_CONS; }
static inline bool lisp_truthy(const Lisp *L, const Value *v) { return v != L->nil; }

#endif
