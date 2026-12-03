#include "db/db.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "storage/bytes.h"

#define DB_MAGIC "PARENDB1"
#define DB_VERSION 1u
#define ENTRY_TABLE 1
#define ENTRY_PROC 2
#define CATALOG_MAX_VALUES (4 + 2 * DB_MAX_COLS)

static bool db_fail(Database *db, const char *fmt, ...) PAGER_PRINTF(2, 3);

static bool db_fail(Database *db, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(db->error, sizeof db->error, fmt, ap);
    va_end(ap);
    return false;
}

const char *db_error(const Database *db) {
    return db->error;
}

const char *col_type_name(ColType type) {
    switch (type) {
    case COL_INT:
        return "int";
    case COL_REAL:
        return "real";
    case COL_TEXT:
        return "text";
    }
    return "unknown";
}

static bool bt_fail(Database *db, BtResult r, const char *what) {
    switch (r) {
    case BT_TOO_LARGE:
        return db_fail(db, "%s failed: row too large", what);
    case BT_NOTFOUND:
        return db_fail(db, "%s failed: row not found", what);
    case BT_DUPLICATE:
        return db_fail(db, "%s failed: duplicate key", what);
    default:
        return db_fail(db, "%s failed: %s", what, pager_error(db->pager));
    }
}

static char *dup_n(const char *s, size_t len) {
    char *p = malloc(len + 1);
    if (!p) {
        return NULL;
    }
    memcpy(p, s, len);
    p[len] = '\0';
    return p;
}

static void free_table(Table *t) {
    for (size_t i = 0; i < t->ncols; i++) {
        free(t->cols[i].name);
    }
    free(t->cols);
    free(t->name);
    memset(t, 0, sizeof *t);
}

static void free_proc(Proc *p) {
    free(p->name);
    free(p->source);
    memset(p, 0, sizeof *p);
}

static void free_catalog(Database *db) {
    for (size_t i = 0; i < db->ntables; i++) {
        free_table(&db->tables[i]);
    }
    free(db->tables);
    db->tables = NULL;
    db->ntables = 0;
    for (size_t i = 0; i < db->nprocs; i++) {
        free_proc(&db->procs[i]);
    }
    free(db->procs);
    db->procs = NULL;
    db->nprocs = 0;
}

static Table *append_table(Database *db) {
    Table *grown = realloc(db->tables, (db->ntables + 1) * sizeof *grown);
    if (!grown) {
        return NULL;
    }
    db->tables = grown;
    Table *t = &db->tables[db->ntables++];
    memset(t, 0, sizeof *t);
    return t;
}

static Proc *append_proc(Database *db) {
    Proc *grown = realloc(db->procs, (db->nprocs + 1) * sizeof *grown);
    if (!grown) {
        return NULL;
    }
    db->procs = grown;
    Proc *p = &db->procs[db->nprocs++];
    memset(p, 0, sizeof *p);
    return p;
}

static bool parse_table_entry(Database *db, int64_t ckey, const RecValue *v, size_t n) {
    if (n < 4 || v[2].type != RV_INT || v[3].type != RV_INT || v[3].i < 1 ||
        v[3].i > DB_MAX_COLS || n != 4 + 2 * (size_t)v[3].i) {
        return db_fail(db, "corrupt catalog entry");
    }
    Table *t = append_table(db);
    if (!t) {
        return db_fail(db, "out of memory");
    }
    size_t nc = (size_t)v[3].i;
    t->name = dup_n(v[1].s, v[1].len);
    t->root = (uint32_t)v[2].i;
    t->catalog_key = ckey;
    t->cols = calloc(nc, sizeof *t->cols);
    if (!t->name || !t->cols) {
        return db_fail(db, "out of memory");
    }
    for (size_t i = 0; i < nc; i++) {
        const RecValue *cn = &v[4 + 2 * i];
        const RecValue *ct = &v[5 + 2 * i];
        if (cn->type != RV_TEXT || ct->type != RV_INT || ct->i < COL_INT || ct->i > COL_TEXT) {
            return db_fail(db, "corrupt catalog entry");
        }
        t->cols[i].name = dup_n(cn->s, cn->len);
        if (!t->cols[i].name) {
            return db_fail(db, "out of memory");
        }
        t->cols[i].type = (ColType)ct->i;
        t->ncols = i + 1;
    }
    return true;
}

static bool parse_proc_entry(Database *db, int64_t ckey, const RecValue *v, size_t n) {
    if (n != 3 || v[2].type != RV_TEXT) {
        return db_fail(db, "corrupt catalog entry");
    }
    Proc *p = append_proc(db);
    if (!p) {
        return db_fail(db, "out of memory");
    }
    p->name = dup_n(v[1].s, v[1].len);
    p->source = dup_n(v[2].s, v[2].len);
    p->catalog_key = ckey;
    if (!p->name || !p->source) {
        return db_fail(db, "out of memory");
    }
    return true;
}

static bool load_catalog(Database *db) {
    free_catalog(db);
    BTCursor c;
    BtResult r = btree_cursor_first(&db->catalog, &c);
    while (r == BT_OK) {
        int64_t key = 0;
        const uint8_t *payload = NULL;
        size_t len = 0;
        r = btree_cursor_get(&c, &key, &payload, &len);
        if (r != BT_OK) {
            break;
        }
        RecValue vals[CATALOG_MAX_VALUES];
        size_t n = 0;
        if (!record_decode(payload, len, vals, CATALOG_MAX_VALUES, &n) || n < 2 ||
            vals[0].type != RV_INT || vals[1].type != RV_TEXT) {
            return db_fail(db, "corrupt catalog entry");
        }
        bool ok = false;
        if (vals[0].i == ENTRY_TABLE) {
            ok = parse_table_entry(db, key, vals, n);
        } else if (vals[0].i == ENTRY_PROC) {
            ok = parse_proc_entry(db, key, vals, n);
        } else {
            ok = db_fail(db, "unknown catalog entry kind %lld", (long long)vals[0].i);
        }
        if (!ok) {
            return false;
        }
        r = btree_cursor_next(&c);
    }
    if (r != BT_NOTFOUND) {
        return bt_fail(db, r, "catalog read");
    }
    return true;
}

static bool next_catalog_key(Database *db, int64_t *key) {
    int64_t last = 0;
    BtResult r = btree_last_key(&db->catalog, &last);
    if (r == BT_NOTFOUND) {
        *key = 1;
        return true;
    }
    if (r != BT_OK) {
        return bt_fail(db, r, "catalog read");
    }
    *key = last + 1;
    return true;
}

static bool valid_name(Database *db, const char *name, const char *what) {
    size_t len = strlen(name);
    bool ok = len > 0 && len <= DB_MAX_NAME && name[0] != ':';
    for (size_t i = 0; ok && i < len; i++) {
        unsigned char c = (unsigned char)name[i];
        if (c <= ' ' || c == '(' || c == ')' || c == '\'' || c == '"' || c == ';') {
            ok = false;
        }
    }
    if (!ok) {
        return db_fail(db, "invalid %s name: %s", what, name);
    }
    return true;
}

static bool encode_table_entry(const char *name, const ColumnSpec *specs, size_t ncols,
                               uint32_t root, uint8_t *buf, size_t cap, size_t *len) {
    RecValue vals[CATALOG_MAX_VALUES];
    memset(vals, 0, sizeof vals);
    size_t n = 0;
    vals[n].type = RV_INT;
    vals[n++].i = ENTRY_TABLE;
    vals[n].type = RV_TEXT;
    vals[n].s = name;
    vals[n++].len = strlen(name);
    vals[n].type = RV_INT;
    vals[n++].i = (int64_t)root;
    vals[n].type = RV_INT;
    vals[n++].i = (int64_t)ncols;
    for (size_t i = 0; i < ncols; i++) {
        vals[n].type = RV_TEXT;
        vals[n].s = specs[i].name;
        vals[n++].len = strlen(specs[i].name);
        vals[n].type = RV_INT;
        vals[n++].i = (int64_t)specs[i].type;
    }
    return record_encode(vals, n, buf, cap, len);
}

static void copy_error(char *err, size_t err_size, const char *msg) {
    if (err && err_size > 0) {
        snprintf(err, err_size, "%s", msg);
    }
}

static bool init_file(Database *db, uint32_t *root) {
    Pager *p = db->pager;
    char msg[256];
    if (!pager_begin(p)) {
        return db_fail(db, "cannot initialise database: %s", pager_error(p));
    }
    pager_new_epoch(p);
    uint32_t header_no = pager_alloc(p);
    uint32_t cat_root = 0;
    if (header_no != 1 || !btree_create(p, &cat_root) || cat_root != 2) {
        snprintf(msg, sizeof msg, "%s", pager_error(p));
        pager_rollback(p);
        return db_fail(db, "cannot initialise database: %s", msg);
    }
    pager_new_epoch(p);
    uint8_t *hdr = pager_get_writable(p, 1);
    if (!hdr) {
        snprintf(msg, sizeof msg, "%s", pager_error(p));
        pager_rollback(p);
        return db_fail(db, "cannot initialise database: %s", msg);
    }
    memset(hdr, 0, PAGE_SIZE);
    memcpy(hdr, DB_MAGIC, 8);
    put_u32(hdr + 8, DB_VERSION);
    put_u32(hdr + 12, cat_root);
    if (!pager_commit(p)) {
        snprintf(msg, sizeof msg, "%s", pager_error(p));
        pager_rollback(p);
        return db_fail(db, "cannot initialise database: %s", msg);
    }
    *root = cat_root;
    return true;
}

static bool read_header(Database *db, uint32_t *root) {
    pager_new_epoch(db->pager);
    const uint8_t *pg = pager_get(db->pager, 1);
    if (!pg) {
        return db_fail(db, "cannot read database header: %s", pager_error(db->pager));
    }
    if (memcmp(pg, DB_MAGIC, 8) != 0) {
        return db_fail(db, "not a parendb database file");
    }
    uint32_t version = get_u32(pg + 8);
    if (version != DB_VERSION) {
        return db_fail(db, "unsupported database version %u", version);
    }
    uint32_t r = get_u32(pg + 12);
    if (r < 2 || r > pager_page_count(db->pager)) {
        return db_fail(db, "corrupt database header");
    }
    *root = r;
    return true;
}

Database *db_open(const char *path, size_t cache_pages, char *err, size_t err_size) {
    Database *db = calloc(1, sizeof *db);
    if (!db) {
        copy_error(err, err_size, "out of memory");
        return NULL;
    }
    db->pager = pager_open(path, cache_pages, err, err_size);
    if (!db->pager) {
        free(db);
        return NULL;
    }
    uint32_t root = 2;
    bool ok = pager_page_count(db->pager) == 0 ? init_file(db, &root) : read_header(db, &root);
    if (ok) {
        btree_init(&db->catalog, db->pager, root);
        ok = load_catalog(db);
    }
    if (!ok) {
        copy_error(err, err_size, db->error);
        free_catalog(db);
        pager_close(db->pager);
        free(db);
        return NULL;
    }
    return db;
}

void db_close(Database *db) {
    if (!db) {
        return;
    }
    free_catalog(db);
    pager_close(db->pager);
    free(db);
}

bool db_begin(Database *db) {
    if (!pager_begin(db->pager)) {
        return db_fail(db, "%s", pager_error(db->pager));
    }
    return true;
}

bool db_commit(Database *db) {
    if (!pager_commit(db->pager)) {
        return db_fail(db, "%s", pager_error(db->pager));
    }
    return true;
}

bool db_rollback(Database *db) {
    if (!pager_rollback(db->pager)) {
        return db_fail(db, "%s", pager_error(db->pager));
    }
    return load_catalog(db);
}

bool db_in_txn(const Database *db) {
    return pager_in_txn(db->pager);
}

Table *db_find_table(Database *db, const char *name) {
    for (size_t i = 0; i < db->ntables; i++) {
        if (strcmp(db->tables[i].name, name) == 0) {
            return &db->tables[i];
        }
    }
    return NULL;
}

void db_table_tree(Database *db, const Table *t, BTree *out) {
    btree_init(out, db->pager, t->root);
}

bool db_create_table(Database *db, const char *name, const ColumnSpec *specs, size_t ncols) {
    if (!valid_name(db, name, "table")) {
        return false;
    }
    if (db_find_table(db, name)) {
        return db_fail(db, "table already exists: %s", name);
    }
    if (ncols == 0 || ncols > DB_MAX_COLS) {
        return db_fail(db, "a table needs between 1 and %d columns", DB_MAX_COLS);
    }
    if (specs[0].type != COL_INT) {
        return db_fail(db, "the first column is the primary key and must be int");
    }
    for (size_t i = 0; i < ncols; i++) {
        if (!valid_name(db, specs[i].name, "column")) {
            return false;
        }
        for (size_t j = 0; j < i; j++) {
            if (strcmp(specs[i].name, specs[j].name) == 0) {
                return db_fail(db, "duplicate column name: %s", specs[i].name);
            }
        }
    }
    uint32_t root = 0;
    if (!btree_create(db->pager, &root)) {
        return db_fail(db, "cannot create table: %s", pager_error(db->pager));
    }
    int64_t ckey = 0;
    if (!next_catalog_key(db, &ckey)) {
        return false;
    }
    uint8_t buf[BT_MAX_PAYLOAD];
    size_t len = 0;
    if (!encode_table_entry(name, specs, ncols, root, buf, sizeof buf, &len)) {
        return db_fail(db, "table definition is too large");
    }
    BtResult r = btree_insert(&db->catalog, ckey, buf, len);
    if (r != BT_OK) {
        return bt_fail(db, r, "catalog insert");
    }
    Table *t = append_table(db);
    if (!t) {
        return db_fail(db, "out of memory");
    }
    t->name = dup_n(name, strlen(name));
    t->cols = calloc(ncols, sizeof *t->cols);
    t->root = root;
    t->catalog_key = ckey;
    if (!t->name || !t->cols) {
        return db_fail(db, "out of memory");
    }
    for (size_t i = 0; i < ncols; i++) {
        t->cols[i].name = dup_n(specs[i].name, strlen(specs[i].name));
        if (!t->cols[i].name) {
            return db_fail(db, "out of memory");
        }
        t->cols[i].type = specs[i].type;
        t->ncols = i + 1;
    }
    return true;
}

bool db_drop_table(Database *db, const char *name) {
    Table *t = db_find_table(db, name);
    if (!t) {
        return db_fail(db, "no such table: %s", name);
    }
    BtResult r = btree_delete(&db->catalog, t->catalog_key);
    if (r != BT_OK) {
        return bt_fail(db, r, "catalog delete");
    }
    size_t idx = (size_t)(t - db->tables);
    free_table(t);
    memmove(&db->tables[idx], &db->tables[idx + 1], (db->ntables - idx - 1) * sizeof *t);
    db->ntables--;
    return true;
}

bool db_decode_row(Database *db, const Table *t, const uint8_t *payload, size_t len, RecValue *vals) {
    size_t n = 0;
    if (!record_decode(payload, len, vals, DB_MAX_COLS, &n) || n != t->ncols) {
        return db_fail(db, "corrupt row in table %s", t->name);
    }
    return true;
}

static bool check_row(Database *db, const Table *t, RecValue *vals, size_t n, bool allow_auto) {
    if (n != t->ncols) {
        return db_fail(db, "table %s has %zu columns, got %zu values", t->name, t->ncols, n);
    }
    for (size_t i = 0; i < n; i++) {
        RecValue *v = &vals[i];
        const Column *c = &t->cols[i];
        if (i == 0) {
            if (v->type == RV_NULL && allow_auto) {
                continue;
            }
            if (v->type != RV_INT) {
                return db_fail(db, "column %s expects int (the primary key%s)", c->name,
                               allow_auto ? ", or nil for automatic" : "");
            }
            continue;
        }
        if (v->type == RV_NULL) {
            continue;
        }
        switch (c->type) {
        case COL_INT:
            if (v->type != RV_INT) {
                return db_fail(db, "column %s expects int", c->name);
            }
            break;
        case COL_REAL:
            if (v->type == RV_INT) {
                v->type = RV_REAL;
                v->r = (double)v->i;
            } else if (v->type != RV_REAL) {
                return db_fail(db, "column %s expects real", c->name);
            }
            break;
        case COL_TEXT:
            if (v->type != RV_TEXT) {
                return db_fail(db, "column %s expects text", c->name);
            }
            break;
        }
    }
    return true;
}

static bool encode_row(Database *db, const RecValue *vals, size_t n, uint8_t *buf, size_t *written) {
    size_t size = record_encoded_size(vals, n);
    if (size > BT_MAX_PAYLOAD) {
        return db_fail(db, "row too large (%zu bytes, max %u)", size, (unsigned)BT_MAX_PAYLOAD);
    }
    if (!record_encode(vals, n, buf, BT_MAX_PAYLOAD, written)) {
        return db_fail(db, "cannot encode row");
    }
    return true;
}

bool db_insert_row(Database *db, Table *t, RecValue *vals, size_t n, int64_t *id_out) {
    if (!check_row(db, t, vals, n, true)) {
        return false;
    }
    BTree tree;
    db_table_tree(db, t, &tree);
    int64_t id = 0;
    if (vals[0].type == RV_NULL) {
        int64_t last = 0;
        BtResult lr = btree_last_key(&tree, &last);
        if (lr == BT_NOTFOUND) {
            id = 1;
        } else if (lr != BT_OK) {
            return bt_fail(db, lr, "insert");
        } else {
            id = last + 1;
        }
        vals[0].type = RV_INT;
        vals[0].i = id;
    } else {
        id = vals[0].i;
    }
    uint8_t buf[BT_MAX_PAYLOAD];
    size_t written = 0;
    if (!encode_row(db, vals, n, buf, &written)) {
        return false;
    }
    BtResult r = btree_insert(&tree, id, buf, written);
    if (r == BT_DUPLICATE) {
        return db_fail(db, "duplicate key %lld in table %s", (long long)id, t->name);
    }
    if (r != BT_OK) {
        return bt_fail(db, r, "insert");
    }
    if (id_out) {
        *id_out = id;
    }
    return true;
}

bool db_update_row(Database *db, Table *t, int64_t key, RecValue *vals, size_t n) {
    if (!check_row(db, t, vals, n, false)) {
        return false;
    }
    if (vals[0].i != key) {
        return db_fail(db, "cannot change the primary key");
    }
    uint8_t buf[BT_MAX_PAYLOAD];
    size_t written = 0;
    if (!encode_row(db, vals, n, buf, &written)) {
        return false;
    }
    BTree tree;
    db_table_tree(db, t, &tree);
    BtResult r = btree_update(&tree, key, buf, written);
    if (r == BT_NOTFOUND) {
        return db_fail(db, "no row with key %lld in table %s", (long long)key, t->name);
    }
    if (r != BT_OK) {
        return bt_fail(db, r, "update");
    }
    return true;
}

bool db_delete_row(Database *db, Table *t, int64_t key) {
    BTree tree;
    db_table_tree(db, t, &tree);
    BtResult r = btree_delete(&tree, key);
    if (r == BT_NOTFOUND) {
        return db_fail(db, "no row with key %lld in table %s", (long long)key, t->name);
    }
    if (r != BT_OK) {
        return bt_fail(db, r, "delete");
    }
    return true;
}

Proc *db_find_proc(Database *db, const char *name) {
    for (size_t i = 0; i < db->nprocs; i++) {
        if (strcmp(db->procs[i].name, name) == 0) {
            return &db->procs[i];
        }
    }
    return NULL;
}

bool db_save_proc(Database *db, const char *name, const char *source) {
    if (!valid_name(db, name, "procedure")) {
        return false;
    }
    RecValue vals[3];
    memset(vals, 0, sizeof vals);
    vals[0].type = RV_INT;
    vals[0].i = ENTRY_PROC;
    vals[1].type = RV_TEXT;
    vals[1].s = name;
    vals[1].len = strlen(name);
    vals[2].type = RV_TEXT;
    vals[2].s = source;
    vals[2].len = strlen(source);
    uint8_t buf[BT_MAX_PAYLOAD];
    size_t written = 0;
    if (record_encoded_size(vals, 3) > BT_MAX_PAYLOAD ||
        !record_encode(vals, 3, buf, sizeof buf, &written)) {
        return db_fail(db, "procedure %s is too large to store (max about %u bytes of source)", name,
                       (unsigned)BT_MAX_PAYLOAD - 60u);
    }
    char *copy = dup_n(source, strlen(source));
    if (!copy) {
        return db_fail(db, "out of memory");
    }
    Proc *existing = db_find_proc(db, name);
    if (existing) {
        BtResult r = btree_update(&db->catalog, existing->catalog_key, buf, written);
        if (r != BT_OK) {
            free(copy);
            return bt_fail(db, r, "procedure update");
        }
        free(existing->source);
        existing->source = copy;
        return true;
    }
    int64_t key = 0;
    if (!next_catalog_key(db, &key)) {
        free(copy);
        return false;
    }
    BtResult r = btree_insert(&db->catalog, key, buf, written);
    if (r != BT_OK) {
        free(copy);
        return bt_fail(db, r, "procedure insert");
    }
    Proc *p = append_proc(db);
    if (!p) {
        free(copy);
        return db_fail(db, "out of memory");
    }
    p->name = dup_n(name, strlen(name));
    p->source = copy;
    p->catalog_key = key;
    if (!p->name) {
        return db_fail(db, "out of memory");
    }
    return true;
}
