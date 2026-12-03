#include "db/bindings.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "lisp/builtins.h"
#include "lisp/eval.h"
#include "lisp/printer.h"
#include "storage/btree.h"
#include "storage/record.h"

#define ARG0(args) ((args)->u.cons.car)
#define ARG1(args) ((args)->u.cons.cdr->u.cons.car)

enum {
    Q_COLS = 1,
    Q_WHERE = 2,
    Q_ORDER = 4,
    Q_DESC = 8,
    Q_LIMIT = 16,
    Q_OFFSET = 32,
    Q_ID = 64,
    Q_SET = 128
};

static Database *get_db(Lisp *L) {
    return L->userdata;
}

static LISP_NORETURN void throw_db(Lisp *L, const Database *db) {
    lisp_throw(L, "%s", db_error(db));
}

static void reject_if_pure(Lisp *L) {
    if (L->pure) {
        lisp_throw(L, "side effects are not allowed here");
    }
}

static const char *name_of(Lisp *L, Value *v, const char *who) {
    if (v->type == V_SYM) {
        return v->u.sym.name;
    }
    if (v->type == V_STR) {
        return v->u.str.chars;
    }
    lisp_throw(L, "%s: expected a name", who);
}

static Table *need_table(Lisp *L, Database *db, Value *namev, const char *who) {
    const char *name = name_of(L, namev, who);
    Table *t = db_find_table(db, name);
    if (!t) {
        lisp_throw(L, "%s: no such table: %s", who, name);
    }
    return t;
}

static void column_syms(Lisp *L, const Table *t, Value **syms) {
    for (size_t i = 0; i < t->ncols; i++) {
        syms[i] = lisp_intern(L, t->cols[i].name);
    }
}

static long column_index(const Table *t, const char *name) {
    for (size_t i = 0; i < t->ncols; i++) {
        if (strcmp(t->cols[i].name, name) == 0) {
            return (long)i;
        }
    }
    return -1;
}

static void lisp_to_rec(Lisp *L, Value *v, RecValue *out) {
    memset(out, 0, sizeof *out);
    switch (v->type) {
    case V_NIL:
        out->type = RV_NULL;
        break;
    case V_INT:
        out->type = RV_INT;
        out->i = v->u.integer;
        break;
    case V_REAL:
        out->type = RV_REAL;
        out->r = v->u.real;
        break;
    case V_STR:
        out->type = RV_TEXT;
        out->s = v->u.str.chars;
        out->len = v->u.str.len;
        break;
    default:
        lisp_throw(L, "cannot store a value of this type in a table");
    }
}

static Value *rec_to_lisp(Lisp *L, const RecValue *r) {
    switch (r->type) {
    case RV_INT:
        return lisp_int(L, r->i);
    case RV_REAL:
        return lisp_real(L, r->r);
    case RV_TEXT:
        return lisp_str(L, r->s, r->len);
    case RV_NULL:
        break;
    }
    return L->nil;
}

static Value *bind_row(Lisp *L, const Table *t, Value *const *syms, const RecValue *vals,
                       Value *base_env, Value **row_out) {
    Value *env = base_env;
    Value *rev = L->nil;
    for (size_t i = 0; i < t->ncols; i++) {
        Value *v = rec_to_lisp(L, &vals[i]);
        env = lisp_cons(L, lisp_cons(L, syms[i], v), env);
        rev = lisp_cons(L, v, rev);
    }
    *row_out = lisp_reverse(L, rev);
    return env;
}

static void run_in_txn(Lisp *L, Database *db, LispThunk fn, void *ud) {
    bool own = !db_in_txn(db);
    if (own && !db_begin(db)) {
        throw_db(L, db);
    }
    bool ok = lisp_run(L, fn, ud);
    char msg[LISP_ERROR_MAX];
    if (!ok) {
        snprintf(msg, sizeof msg, "%s", L->error);
        if (own) {
            db_rollback(db);
        }
        lisp_throw(L, "%s", msg);
    }
    if (own && !db_commit(db)) {
        snprintf(msg, sizeof msg, "%s", db_error(db));
        db_rollback(db);
        lisp_throw(L, "%s", msg);
    }
}

typedef struct {
    Value *cols;
    Value *where;
    Value *order;
    Value *id_expr;
    Value *set;
    int64_t limit;
    int64_t offset;
    bool desc;
} Query;

typedef struct {
    const char *name;
    unsigned bit;
} QueryKey;

static const QueryKey query_keys[] = {
    {":cols", Q_COLS},   {":where", Q_WHERE}, {":order", Q_ORDER}, {":desc", Q_DESC},
    {":limit", Q_LIMIT}, {":offset", Q_OFFSET}, {":id", Q_ID},     {":set", Q_SET},
};

static int64_t eval_count_arg(Lisp *L, Value *form, Value *env, const char *who, const char *opt) {
    Value *v = lisp_eval(L, form, env);
    if (v->type != V_INT || v->u.integer < 0) {
        lisp_throw(L, "%s: %s must be a non-negative integer", who, opt);
    }
    return v->u.integer;
}

static void parse_query(Lisp *L, Value *kv, Value *env, Query *q, const char *who, unsigned allowed) {
    memset(q, 0, sizeof *q);
    q->limit = -1;
    long n = lisp_list_length(L, kv);
    if (n < 0 || n % 2 != 0) {
        lisp_throw(L, "%s: expected keyword/value pairs", who);
    }
    for (Value *p = kv; p->type == V_CONS; p = p->u.cons.cdr->u.cons.cdr) {
        Value *key = p->u.cons.car;
        Value *val = p->u.cons.cdr->u.cons.car;
        unsigned bit = 0;
        if (key->type == V_SYM) {
            for (size_t i = 0; i < sizeof query_keys / sizeof query_keys[0]; i++) {
                if (strcmp(key->u.sym.name, query_keys[i].name) == 0) {
                    bit = query_keys[i].bit;
                }
            }
        }
        if (bit == 0 || (allowed & bit) == 0) {
            lisp_throw(L, "%s: unknown or unsupported option", who);
        }
        switch (bit) {
        case Q_COLS:
            if (val->type == V_SYM && strcmp(val->u.sym.name, "*") == 0) {
                q->cols = NULL;
            } else {
                if (lisp_list_length(L, val) < 0) {
                    lisp_throw(L, "%s: :cols must be a list of expressions or *", who);
                }
                q->cols = val;
            }
            break;
        case Q_WHERE:
            q->where = val;
            break;
        case Q_ORDER:
            q->order = val;
            break;
        case Q_ID:
            q->id_expr = val;
            break;
        case Q_SET:
            q->set = val;
            break;
        case Q_DESC:
            q->desc = lisp_truthy(L, lisp_eval(L, val, env));
            break;
        case Q_LIMIT:
            q->limit = eval_count_arg(L, val, env, who, ":limit");
            break;
        case Q_OFFSET:
            q->offset = eval_count_arg(L, val, env, who, ":offset");
            break;
        default:
            break;
        }
    }
}

typedef struct Scan Scan;
typedef bool (*MatchFn)(Scan *s, void *ud, int64_t key, Value *rowenv, Value *row);

struct Scan {
    Lisp *L;
    Database *db;
    Table *t;
    const Query *q;
    Value *env;
    bool discard;
    Value *syms[DB_MAX_COLS];
};

static void scan_init(Scan *s, Lisp *L, Database *db, Table *t, const Query *q, Value *env) {
    memset(s, 0, sizeof *s);
    s->L = L;
    s->db = db;
    s->t = t;
    s->q = q;
    s->env = env;
    column_syms(L, t, s->syms);
}

static bool scan_row(Scan *s, MatchFn fn, void *ud, int64_t key, const uint8_t *payload, size_t len) {
    Lisp *L = s->L;
    RecValue vals[DB_MAX_COLS];
    if (!db_decode_row(s->db, s->t, payload, len, vals)) {
        throw_db(L, s->db);
    }
    Value *cp = lisp_checkpoint(L);
    Value *row = NULL;
    Value *rowenv = bind_row(L, s->t, s->syms, vals, s->env, &row);
    if (s->q->where) {
        Value *res = lisp_eval(L, s->q->where, rowenv);
        if (!lisp_truthy(L, res)) {
            lisp_rewind(L, cp);
            return true;
        }
    }
    bool more = fn(s, ud, key, rowenv, row);
    if (s->discard) {
        lisp_rewind(L, cp);
    }
    return more;
}

static void scan_table(Scan *s, MatchFn fn, void *ud) {
    Lisp *L = s->L;
    BTree tree;
    db_table_tree(s->db, s->t, &tree);
    int saved_pure = L->pure;
    L->pure = 1;
    const uint8_t *payload = NULL;
    size_t len = 0;
    if (s->q->id_expr) {
        Value *idv = lisp_eval(L, s->q->id_expr, s->env);
        if (idv->type != V_INT) {
            lisp_throw(L, "query: :id must be an integer");
        }
        BtResult r = btree_find(&tree, idv->u.integer, &payload, &len);
        if (r == BT_OK) {
            scan_row(s, fn, ud, idv->u.integer, payload, len);
        } else if (r != BT_NOTFOUND) {
            lisp_throw(L, "lookup failed: %s", pager_error(s->db->pager));
        }
    } else {
        BTCursor c;
        BtResult r = btree_cursor_first(&tree, &c);
        bool more = true;
        while (more && r == BT_OK) {
            int64_t key = 0;
            r = btree_cursor_get(&c, &key, &payload, &len);
            if (r != BT_OK) {
                break;
            }
            more = scan_row(s, fn, ud, key, payload, len);
            if (more) {
                r = btree_cursor_next(&c);
            }
        }
        if (r != BT_OK && r != BT_NOTFOUND) {
            lisp_throw(L, "scan failed: %s", pager_error(s->db->pager));
        }
    }
    L->pure = saved_pure;
}

static Value *project(Lisp *L, Value *exprs, Value *env) {
    Value *rev = L->nil;
    for (Value *p = exprs; p->type == V_CONS; p = p->u.cons.cdr) {
        rev = lisp_cons(L, lisp_eval(L, p->u.cons.car, env), rev);
    }
    return lisp_reverse(L, rev);
}

typedef struct {
    Value *rev;
    int64_t count;
    int64_t skipped;
} SelectCtx;

static bool select_cb(Scan *s, void *ud, int64_t key, Value *rowenv, Value *row) {
    (void)key;
    SelectCtx *c = ud;
    Lisp *L = s->L;
    const Query *q = s->q;
    if (!q->order && c->skipped < q->offset) {
        c->skipped++;
        return true;
    }
    Value *out = q->cols ? project(L, q->cols, rowenv) : row;
    if (q->order) {
        Value *k = lisp_eval(L, q->order, rowenv);
        out = lisp_cons(L, k, out);
    }
    c->rev = lisp_cons(L, out, c->rev);
    c->count++;
    return q->order || q->limit < 0 || c->count < q->limit;
}

static bool count_cb(Scan *s, void *ud, int64_t key, Value *rowenv, Value *row) {
    (void)s;
    (void)key;
    (void)rowenv;
    (void)row;
    (*(int64_t *)ud)++;
    return true;
}

static bool keys_cb(Scan *s, void *ud, int64_t key, Value *rowenv, Value *row) {
    (void)rowenv;
    (void)row;
    Value **rev = ud;
    *rev = lisp_cons(s->L, lisp_int(s->L, key), *rev);
    return true;
}

typedef struct {
    Value *key;
    Value *row;
} SortItem;

static int key_class(const Value *k) {
    if (k->type == V_INT || k->type == V_REAL) {
        return 1;
    }
    return k->type == V_STR ? 2 : 0;
}

static int cmp_keys(const Value *a, const Value *b) {
    if (a->type == V_STR) {
        size_t n = a->u.str.len < b->u.str.len ? a->u.str.len : b->u.str.len;
        int c = memcmp(a->u.str.chars, b->u.str.chars, n);
        if (c != 0) {
            return c < 0 ? -1 : 1;
        }
        return (a->u.str.len > b->u.str.len) - (a->u.str.len < b->u.str.len);
    }
    if (a->type == V_INT && b->type == V_INT) {
        return (a->u.integer > b->u.integer) - (a->u.integer < b->u.integer);
    }
    double x = a->type == V_INT ? (double)a->u.integer : a->u.real;
    double y = b->type == V_INT ? (double)b->u.integer : b->u.real;
    return (x > y) - (x < y);
}

static void merge_sort(SortItem *a, SortItem *tmp, size_t n, bool desc) {
    if (n < 2) {
        return;
    }
    size_t mid = n / 2;
    merge_sort(a, tmp, mid, desc);
    merge_sort(a + mid, tmp + mid, n - mid, desc);
    size_t i = 0;
    size_t j = mid;
    size_t k = 0;
    while (i < mid && j < n) {
        int c = cmp_keys(a[j].key, a[i].key);
        if (desc) {
            c = -c;
        }
        if (c < 0) {
            tmp[k++] = a[j++];
        } else {
            tmp[k++] = a[i++];
        }
    }
    while (i < mid) {
        tmp[k++] = a[i++];
    }
    while (j < n) {
        tmp[k++] = a[j++];
    }
    memcpy(a, tmp, n * sizeof *a);
}

static Value *finish_order(Lisp *L, Value *pairs, const Query *q) {
    long n = lisp_list_length(L, pairs);
    if (n <= 0) {
        return L->nil;
    }
    int cls = key_class(pairs->u.cons.car->u.cons.car);
    for (Value *p = pairs; p->type == V_CONS; p = p->u.cons.cdr) {
        int k = key_class(p->u.cons.car->u.cons.car);
        if (k == 0 || k != cls) {
            lisp_throw(L, "select: :order values must be all numbers or all strings");
        }
    }
    SortItem *items = malloc((size_t)n * sizeof *items);
    SortItem *tmp = malloc((size_t)n * sizeof *tmp);
    if (!items || !tmp) {
        free(items);
        free(tmp);
        lisp_throw(L, "out of memory");
    }
    long i = 0;
    for (Value *p = pairs; p->type == V_CONS; p = p->u.cons.cdr) {
        items[i].key = p->u.cons.car->u.cons.car;
        items[i].row = p->u.cons.car->u.cons.cdr;
        i++;
    }
    merge_sort(items, tmp, (size_t)n, q->desc);
    Value *rev = L->nil;
    int64_t skipped = 0;
    int64_t taken = 0;
    for (long j = 0; j < n; j++) {
        if (skipped < q->offset) {
            skipped++;
            continue;
        }
        if (q->limit >= 0 && taken >= q->limit) {
            break;
        }
        rev = lisp_cons(L, items[j].row, rev);
        taken++;
    }
    free(items);
    free(tmp);
    return lisp_reverse(L, rev);
}

static Value *f_select(Lisp *L, Value *args, Value *env) {
    Database *db = get_db(L);
    if (lisp_list_length(L, args) < 1) {
        lisp_throw(L, "select: usage: (select table [:cols ...] [:where expr] [:order expr] ...)");
    }
    Table *t = need_table(L, db, ARG0(args), "select");
    Query q;
    parse_query(L, args->u.cons.cdr, env, &q, "select",
                Q_COLS | Q_WHERE | Q_ORDER | Q_DESC | Q_LIMIT | Q_OFFSET | Q_ID);
    if (q.limit == 0) {
        return L->nil;
    }
    Scan s;
    scan_init(&s, L, db, t, &q, env);
    SelectCtx c = {L->nil, 0, 0};
    scan_table(&s, select_cb, &c);
    Value *rows = lisp_reverse(L, c.rev);
    if (!q.order) {
        return rows;
    }
    return finish_order(L, rows, &q);
}

static Value *f_count(Lisp *L, Value *args, Value *env) {
    Database *db = get_db(L);
    if (lisp_list_length(L, args) < 1) {
        lisp_throw(L, "count: usage: (count table [:where expr])");
    }
    Table *t = need_table(L, db, ARG0(args), "count");
    Query q;
    parse_query(L, args->u.cons.cdr, env, &q, "count", Q_WHERE);
    Scan s;
    scan_init(&s, L, db, t, &q, env);
    s.discard = true;
    int64_t n = 0;
    scan_table(&s, count_cb, &n);
    return lisp_int(L, n);
}

static Value *f_get(Lisp *L, Value *args, Value *env) {
    Database *db = get_db(L);
    if (lisp_list_length(L, args) != 2) {
        lisp_throw(L, "get: usage: (get table id)");
    }
    Table *t = need_table(L, db, ARG0(args), "get");
    Value *idv = lisp_eval(L, ARG1(args), env);
    if (idv->type != V_INT) {
        lisp_throw(L, "get: id must be an integer");
    }
    BTree tree;
    db_table_tree(db, t, &tree);
    const uint8_t *payload = NULL;
    size_t len = 0;
    BtResult r = btree_find(&tree, idv->u.integer, &payload, &len);
    if (r == BT_NOTFOUND) {
        return L->nil;
    }
    if (r != BT_OK) {
        lisp_throw(L, "get failed: %s", pager_error(db->pager));
    }
    RecValue vals[DB_MAX_COLS];
    if (!db_decode_row(db, t, payload, len, vals)) {
        throw_db(L, db);
    }
    Value *rev = L->nil;
    for (size_t i = 0; i < t->ncols; i++) {
        rev = lisp_cons(L, rec_to_lisp(L, &vals[i]), rev);
    }
    return lisp_reverse(L, rev);
}

typedef struct {
    Database *db;
    Table *t;
    RecValue vals[DB_MAX_COLS];
    int64_t id;
} InsertCtx;

static void insert_thunk(Lisp *L, void *ud) {
    InsertCtx *c = ud;
    if (!db_insert_row(c->db, c->t, c->vals, c->t->ncols, &c->id)) {
        throw_db(L, c->db);
    }
}

static Value *f_insert(Lisp *L, Value *args, Value *env) {
    reject_if_pure(L);
    Database *db = get_db(L);
    long n = lisp_list_length(L, args);
    if (n < 2) {
        lisp_throw(L, "insert: usage: (insert table value ...)");
    }
    Table *t = need_table(L, db, ARG0(args), "insert");
    if ((size_t)(n - 1) != t->ncols) {
        lisp_throw(L, "insert: table %s has %zu columns, got %ld values", t->name, t->ncols, n - 1);
    }
    InsertCtx ctx;
    memset(&ctx, 0, sizeof ctx);
    ctx.db = db;
    ctx.t = t;
    size_t i = 0;
    for (Value *p = args->u.cons.cdr; p->type == V_CONS; p = p->u.cons.cdr) {
        Value *v = lisp_eval(L, p->u.cons.car, env);
        lisp_to_rec(L, v, &ctx.vals[i++]);
    }
    run_in_txn(L, db, insert_thunk, &ctx);
    return lisp_int(L, ctx.id);
}

typedef struct {
    Database *db;
    Table *t;
    Value *rows;
    int64_t count;
} InsertAllCtx;

static void insert_all_thunk(Lisp *L, void *ud) {
    InsertAllCtx *c = ud;
    for (Value *p = c->rows; p->type == V_CONS; p = p->u.cons.cdr) {
        Value *row = p->u.cons.car;
        long n = lisp_list_length(L, row);
        if (n < 0 || (size_t)n != c->t->ncols) {
            lisp_throw(L, "insert-all: row %lld has the wrong number of values",
                       (long long)c->count + 1);
        }
        RecValue vals[DB_MAX_COLS];
        size_t i = 0;
        for (Value *q = row; q->type == V_CONS; q = q->u.cons.cdr) {
            lisp_to_rec(L, q->u.cons.car, &vals[i++]);
        }
        if (!db_insert_row(c->db, c->t, vals, c->t->ncols, NULL)) {
            throw_db(L, c->db);
        }
        c->count++;
    }
}

static Value *f_insert_all(Lisp *L, Value *args, Value *env) {
    reject_if_pure(L);
    Database *db = get_db(L);
    if (lisp_list_length(L, args) != 2) {
        lisp_throw(L, "insert-all: usage: (insert-all table rows)");
    }
    Table *t = need_table(L, db, ARG0(args), "insert-all");
    Value *rows = lisp_eval(L, ARG1(args), env);
    if (lisp_list_length(L, rows) < 0) {
        lisp_throw(L, "insert-all: rows must be a list of lists");
    }
    InsertAllCtx ctx = {db, t, rows, 0};
    run_in_txn(L, db, insert_all_thunk, &ctx);
    return lisp_int(L, ctx.count);
}

typedef struct {
    Database *db;
    Table *t;
    Value *keys;
    Value *env;
    size_t nset;
    size_t set_idx[DB_MAX_COLS];
    Value *set_expr[DB_MAX_COLS];
    int64_t count;
} UpdateCtx;

static void update_thunk(Lisp *L, void *ud) {
    UpdateCtx *u = ud;
    Database *db = u->db;
    Table *t = u->t;
    BTree tree;
    db_table_tree(db, t, &tree);
    Value *syms[DB_MAX_COLS];
    column_syms(L, t, syms);
    int saved_pure = L->pure;
    L->pure = 1;
    for (Value *k = u->keys; k->type == V_CONS; k = k->u.cons.cdr) {
        int64_t key = k->u.cons.car->u.integer;
        const uint8_t *payload = NULL;
        size_t len = 0;
        if (btree_find(&tree, key, &payload, &len) != BT_OK) {
            lisp_throw(L, "update: row %lld disappeared", (long long)key);
        }
        RecValue vals[DB_MAX_COLS];
        if (!db_decode_row(db, t, payload, len, vals)) {
            throw_db(L, db);
        }
        Value *row = NULL;
        Value *rowenv = bind_row(L, t, syms, vals, u->env, &row);
        RecValue newvals[DB_MAX_COLS];
        Value *cell = row;
        for (size_t i = 0; i < t->ncols; i++) {
            lisp_to_rec(L, cell->u.cons.car, &newvals[i]);
            cell = cell->u.cons.cdr;
        }
        for (size_t si = 0; si < u->nset; si++) {
            Value *nv = lisp_eval(L, u->set_expr[si], rowenv);
            lisp_to_rec(L, nv, &newvals[u->set_idx[si]]);
        }
        if (!db_update_row(db, t, key, newvals, t->ncols)) {
            throw_db(L, db);
        }
        u->count++;
    }
    L->pure = saved_pure;
}

static Value *f_update(Lisp *L, Value *args, Value *env) {
    reject_if_pure(L);
    Database *db = get_db(L);
    if (lisp_list_length(L, args) < 1) {
        lisp_throw(L, "update: usage: (update table :set ((col expr) ...) [:where expr])");
    }
    Table *t = need_table(L, db, ARG0(args), "update");
    Query q;
    parse_query(L, args->u.cons.cdr, env, &q, "update", Q_SET | Q_WHERE);
    if (!q.set) {
        lisp_throw(L, "update: :set is required");
    }
    if (lisp_list_length(L, q.set) < 1) {
        lisp_throw(L, "update: :set expects ((column expr) ...)");
    }
    UpdateCtx u;
    memset(&u, 0, sizeof u);
    u.db = db;
    u.t = t;
    u.env = env;
    u.keys = L->nil;
    for (Value *p = q.set; p->type == V_CONS; p = p->u.cons.cdr) {
        Value *pair = p->u.cons.car;
        if (lisp_list_length(L, pair) != 2 || pair->u.cons.car->type != V_SYM) {
            lisp_throw(L, "update: :set expects ((column expr) ...)");
        }
        long idx = column_index(t, pair->u.cons.car->u.sym.name);
        if (idx < 0) {
            lisp_throw(L, "update: no such column: %s", pair->u.cons.car->u.sym.name);
        }
        if (idx == 0) {
            lisp_throw(L, "update: cannot change the primary key");
        }
        if (u.nset >= DB_MAX_COLS) {
            lisp_throw(L, "update: too many columns in :set");
        }
        u.set_idx[u.nset] = (size_t)idx;
        u.set_expr[u.nset] = pair->u.cons.cdr->u.cons.car;
        u.nset++;
    }
    Scan s;
    scan_init(&s, L, db, t, &q, env);
    scan_table(&s, keys_cb, &u.keys);
    run_in_txn(L, db, update_thunk, &u);
    return lisp_int(L, u.count);
}

typedef struct {
    Database *db;
    Table *t;
    Value *keys;
    int64_t count;
} DeleteCtx;

static void delete_thunk(Lisp *L, void *ud) {
    DeleteCtx *d = ud;
    for (Value *k = d->keys; k->type == V_CONS; k = k->u.cons.cdr) {
        if (!db_delete_row(d->db, d->t, k->u.cons.car->u.integer)) {
            throw_db(L, d->db);
        }
        d->count++;
    }
}

static Value *f_delete(Lisp *L, Value *args, Value *env) {
    reject_if_pure(L);
    Database *db = get_db(L);
    if (lisp_list_length(L, args) < 1) {
        lisp_throw(L, "delete: usage: (delete table [:where expr])");
    }
    Table *t = need_table(L, db, ARG0(args), "delete");
    Query q;
    parse_query(L, args->u.cons.cdr, env, &q, "delete", Q_WHERE);
    DeleteCtx d = {db, t, L->nil, 0};
    Scan s;
    scan_init(&s, L, db, t, &q, env);
    scan_table(&s, keys_cb, &d.keys);
    run_in_txn(L, db, delete_thunk, &d);
    return lisp_int(L, d.count);
}

typedef struct {
    Database *db;
    const char *name;
    ColumnSpec cols[DB_MAX_COLS];
    size_t ncols;
} CreateCtx;

static void create_thunk(Lisp *L, void *ud) {
    CreateCtx *c = ud;
    if (!db_create_table(c->db, c->name, c->cols, c->ncols)) {
        throw_db(L, c->db);
    }
}

static Value *f_create_table(Lisp *L, Value *args, Value *env) {
    (void)env;
    reject_if_pure(L);
    Database *db = get_db(L);
    if (lisp_list_length(L, args) < 2) {
        lisp_throw(L, "create-table: usage: (create-table name (column type) ...)");
    }
    CreateCtx ctx;
    memset(&ctx, 0, sizeof ctx);
    ctx.db = db;
    ctx.name = name_of(L, ARG0(args), "create-table");
    for (Value *p = args->u.cons.cdr; p->type == V_CONS; p = p->u.cons.cdr) {
        Value *spec = p->u.cons.car;
        if (lisp_list_length(L, spec) != 2 || spec->u.cons.car->type != V_SYM ||
            spec->u.cons.cdr->u.cons.car->type != V_SYM) {
            lisp_throw(L, "create-table: each column must be (name type)");
        }
        if (ctx.ncols >= DB_MAX_COLS) {
            lisp_throw(L, "create-table: at most %d columns", DB_MAX_COLS);
        }
        const char *type_name = spec->u.cons.cdr->u.cons.car->u.sym.name;
        ColType type = COL_INT;
        if (strcmp(type_name, "int") == 0) {
            type = COL_INT;
        } else if (strcmp(type_name, "real") == 0) {
            type = COL_REAL;
        } else if (strcmp(type_name, "text") == 0) {
            type = COL_TEXT;
        } else {
            lisp_throw(L, "create-table: unknown column type: %s (use int, real or text)", type_name);
        }
        ctx.cols[ctx.ncols].name = spec->u.cons.car->u.sym.name;
        ctx.cols[ctx.ncols].type = type;
        ctx.ncols++;
    }
    run_in_txn(L, db, create_thunk, &ctx);
    return ARG0(args);
}

typedef struct {
    Database *db;
    const char *name;
} NameCtx;

static void drop_thunk(Lisp *L, void *ud) {
    NameCtx *c = ud;
    if (!db_drop_table(c->db, c->name)) {
        throw_db(L, c->db);
    }
}

static Value *f_drop_table(Lisp *L, Value *args, Value *env) {
    (void)env;
    reject_if_pure(L);
    if (lisp_list_length(L, args) != 1) {
        lisp_throw(L, "drop-table: usage: (drop-table name)");
    }
    NameCtx ctx = {get_db(L), name_of(L, ARG0(args), "drop-table")};
    run_in_txn(L, ctx.db, drop_thunk, &ctx);
    return ARG0(args);
}

static Value *f_schema(Lisp *L, Value *args, Value *env) {
    (void)env;
    Database *db = get_db(L);
    if (lisp_list_length(L, args) != 1) {
        lisp_throw(L, "schema: usage: (schema table)");
    }
    Table *t = need_table(L, db, ARG0(args), "schema");
    Value *rev = L->nil;
    for (size_t i = 0; i < t->ncols; i++) {
        Value *type_sym = lisp_intern(L, col_type_name(t->cols[i].type));
        Value *entry = lisp_cons(L, lisp_intern(L, t->cols[i].name), lisp_cons(L, type_sym, L->nil));
        rev = lisp_cons(L, entry, rev);
    }
    return lisp_reverse(L, rev);
}

static Value *b_tables(Lisp *L, Value *args) {
    (void)args;
    Database *db = get_db(L);
    Value *rev = L->nil;
    for (size_t i = 0; i < db->ntables; i++) {
        rev = lisp_cons(L, lisp_intern(L, db->tables[i].name), rev);
    }
    return lisp_reverse(L, rev);
}

static Value *b_procs(Lisp *L, Value *args) {
    (void)args;
    Database *db = get_db(L);
    Value *rev = L->nil;
    for (size_t i = 0; i < db->nprocs; i++) {
        rev = lisp_cons(L, lisp_intern(L, db->procs[i].name), rev);
    }
    return lisp_reverse(L, rev);
}

static Value *b_txn_begin(Lisp *L, Value *args) {
    (void)args;
    reject_if_pure(L);
    if (!db_begin(get_db(L))) {
        throw_db(L, get_db(L));
    }
    return L->sym_t;
}

static Value *b_txn_commit(Lisp *L, Value *args) {
    (void)args;
    reject_if_pure(L);
    if (!db_commit(get_db(L))) {
        throw_db(L, get_db(L));
    }
    return L->sym_t;
}

static Value *b_txn_rollback(Lisp *L, Value *args) {
    (void)args;
    reject_if_pure(L);
    if (!db_rollback(get_db(L))) {
        throw_db(L, get_db(L));
    }
    return L->sym_t;
}

typedef struct {
    Value *fn;
    Value *result;
} TxnCtx;

static void txn_thunk(Lisp *L, void *ud) {
    TxnCtx *c = ud;
    c->result = lisp_apply(L, c->fn, L->nil);
}

static Value *b_transaction(Lisp *L, Value *args) {
    reject_if_pure(L);
    Database *db = get_db(L);
    if (db_in_txn(db)) {
        lisp_throw(L, "transaction: a transaction is already active");
    }
    TxnCtx ctx = {ARG0(args), L->nil};
    run_in_txn(L, db, txn_thunk, &ctx);
    return ctx.result;
}

typedef struct {
    Database *db;
    const char *name;
    const char *source;
} SaveProcCtx;

static void save_proc_thunk(Lisp *L, void *ud) {
    SaveProcCtx *c = ud;
    if (!db_save_proc(c->db, c->name, c->source)) {
        throw_db(L, c->db);
    }
}

static void on_defproc(Lisp *L, Value *name, Value *params, Value *body, void *ud) {
    Database *db = ud;
    Value *form = lisp_cons(L, L->s_defproc, lisp_cons(L, name, lisp_cons(L, params, body)));
    char *text = lisp_to_string(L, form, true);
    Value *holder = lisp_str(L, text, strlen(text));
    free(text);
    SaveProcCtx ctx = {db, name->u.sym.name, holder->u.str.chars};
    run_in_txn(L, db, save_proc_thunk, &ctx);
}

static void def_fexpr(Lisp *L, const char *name, FexprFn fn) {
    Value *sym = lisp_intern(L, name);
    Value *b = lisp_alloc(L, V_BUILTIN);
    b->u.builtin.name = sym->u.sym.name;
    b->u.builtin.fn = NULL;
    b->u.builtin.fexpr = fn;
    b->u.builtin.min_args = 0;
    b->u.builtin.max_args = -1;
    sym->u.sym.global = b;
}

bool db_install_bindings(Lisp *L, Database *db, char *err, size_t err_size) {
    L->userdata = db;
    def_fexpr(L, "create-table", f_create_table);
    def_fexpr(L, "drop-table", f_drop_table);
    def_fexpr(L, "insert", f_insert);
    def_fexpr(L, "insert-all", f_insert_all);
    def_fexpr(L, "select", f_select);
    def_fexpr(L, "count", f_count);
    def_fexpr(L, "get", f_get);
    def_fexpr(L, "update", f_update);
    def_fexpr(L, "delete", f_delete);
    def_fexpr(L, "schema", f_schema);
    lisp_def_builtin(L, "tables", b_tables, 0, 0);
    lisp_def_builtin(L, "procs", b_procs, 0, 0);
    lisp_def_builtin(L, "txn-begin", b_txn_begin, 0, 0);
    lisp_def_builtin(L, "txn-commit", b_txn_commit, 0, 0);
    lisp_def_builtin(L, "txn-rollback", b_txn_rollback, 0, 0);
    lisp_def_builtin(L, "transaction", b_transaction, 1, 1);

    L->proc_hook = NULL;
    bool ok = true;
    for (size_t i = 0; i < db->nprocs && ok; i++) {
        Value *out = NULL;
        if (!lisp_eval_string(L, db->procs[i].source, &out)) {
            if (err && err_size > 0) {
                snprintf(err, err_size, "could not load procedure %s: %s", db->procs[i].name,
                         L->error);
            }
            ok = false;
        }
    }
    L->proc_hook = on_defproc;
    L->proc_hook_ud = db;
    return ok;
}
