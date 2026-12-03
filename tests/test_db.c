#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "db/db.h"
#include "harness.h"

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

static Database *open_db(void) {
    char err[256];
    Database *db = db_open(path, 64, err, sizeof err);
    if (!db) {
        fprintf(stderr, "  open failed: %s\n", err);
    }
    return db;
}

static const ColumnSpec USERS[] = {{"id", COL_INT}, {"name", COL_TEXT}, {"score", COL_REAL}};

static void set_row(RecValue *v, int64_t id, const char *name, double score) {
    memset(v, 0, 3 * sizeof *v);
    if (id < 0) {
        v[0].type = RV_NULL;
    } else {
        v[0].type = RV_INT;
        v[0].i = id;
    }
    v[1].type = RV_TEXT;
    v[1].s = name;
    v[1].len = strlen(name);
    v[2].type = RV_REAL;
    v[2].r = score;
}

static long scan_count(Database *db, Table *t) {
    BTree tree;
    db_table_tree(db, t, &tree);
    BTCursor c;
    BtResult r = btree_cursor_first(&tree, &c);
    long n = 0;
    while (r == BT_OK) {
        n++;
        r = btree_cursor_next(&c);
    }
    return r == BT_NOTFOUND ? n : -1;
}

static bool row_name_is(Database *db, Table *t, int64_t key, const char *name) {
    BTree tree;
    db_table_tree(db, t, &tree);
    const uint8_t *payload = NULL;
    size_t len = 0;
    if (btree_find(&tree, key, &payload, &len) != BT_OK) {
        return false;
    }
    RecValue vals[DB_MAX_COLS];
    if (!db_decode_row(db, t, payload, len, vals)) {
        return false;
    }
    return vals[1].type == RV_TEXT && vals[1].len == strlen(name) &&
           memcmp(vals[1].s, name, vals[1].len) == 0;
}

static void test_create_and_reopen(void) {
    make_path("create");
    Database *db = open_db();
    CHECK(db != NULL);
    if (!db) {
        return;
    }
    CHECK_INT(db->ntables, 0);
    CHECK(db_begin(db));
    CHECK(db_create_table(db, "users", USERS, 3));
    Table *t = db_find_table(db, "users");
    CHECK(t != NULL);
    if (!t) {
        db_close(db);
        return;
    }
    CHECK_INT(t->ncols, 3);
    CHECK_STR(t->cols[1].name, "name");
    CHECK_INT(t->cols[2].type, COL_REAL);
    RecValue v[3];
    int64_t id = 0;
    set_row(v, -1, "ann", 1.5);
    CHECK(db_insert_row(db, t, v, 3, &id));
    CHECK_INT(id, 1);
    set_row(v, -1, "bob", 2.5);
    CHECK(db_insert_row(db, t, v, 3, &id));
    CHECK_INT(id, 2);
    set_row(v, 10, "cy", 3.5);
    CHECK(db_insert_row(db, t, v, 3, &id));
    CHECK_INT(id, 10);
    set_row(v, -1, "di", 4.5);
    CHECK(db_insert_row(db, t, v, 3, &id));
    CHECK_INT(id, 11);
    CHECK(db_commit(db));
    db_close(db);

    db = open_db();
    CHECK(db != NULL);
    if (!db) {
        return;
    }
    CHECK_INT(db->ntables, 1);
    t = db_find_table(db, "users");
    CHECK(t != NULL);
    if (t) {
        CHECK_INT(scan_count(db, t), 4);
        CHECK(row_name_is(db, t, 10, "cy"));
        CHECK(!row_name_is(db, t, 10, "zz"));
    }
    db_close(db);
    cleanup();
}

static void test_rollback_reverts_catalog(void) {
    make_path("rollback");
    Database *db = open_db();
    CHECK(db != NULL);
    if (!db) {
        return;
    }
    CHECK(db_begin(db));
    CHECK(db_create_table(db, "users", USERS, 3));
    CHECK(db_find_table(db, "users") != NULL);
    CHECK(db_rollback(db));
    CHECK(db_find_table(db, "users") == NULL);
    CHECK_INT(db->ntables, 0);
    CHECK(db_begin(db));
    CHECK(db_create_table(db, "users", USERS, 3));
    CHECK(db_commit(db));
    db_close(db);

    db = open_db();
    CHECK(db != NULL);
    if (db) {
        CHECK_INT(db->ntables, 1);
        db_close(db);
    }
    cleanup();
}

static void test_validation(void) {
    make_path("validation");
    Database *db = open_db();
    CHECK(db != NULL);
    if (!db) {
        return;
    }
    CHECK(db_begin(db));
    CHECK(!db_create_table(db, "", USERS, 3));
    CHECK(!db_create_table(db, "a b", USERS, 3));
    CHECK(!db_create_table(db, ":x", USERS, 3));
    CHECK(!db_create_table(db, "users", USERS, 0));
    const ColumnSpec bad_pk[] = {{"name", COL_TEXT}, {"id", COL_INT}};
    CHECK(!db_create_table(db, "t1", bad_pk, 2));
    CHECK(strstr(db_error(db), "primary key") != NULL);
    const ColumnSpec dup[] = {{"id", COL_INT}, {"id", COL_INT}};
    CHECK(!db_create_table(db, "t2", dup, 2));
    CHECK(strstr(db_error(db), "duplicate column") != NULL);

    char names[17][8];
    ColumnSpec many[17];
    for (int i = 0; i < 17; i++) {
        snprintf(names[i], sizeof names[i], "c%d", i);
        many[i].name = names[i];
        many[i].type = COL_INT;
    }
    CHECK(!db_create_table(db, "wide", many, 17));
    CHECK(strstr(db_error(db), "between 1 and 16") != NULL);
    CHECK(db_create_table(db, "wide", many, 16));

    CHECK(db_create_table(db, "users", USERS, 3));
    CHECK(!db_create_table(db, "users", USERS, 3));
    CHECK(strstr(db_error(db), "already exists") != NULL);

    Table *t = db_find_table(db, "users");
    CHECK(t != NULL);
    if (t) {
        RecValue v[3];
        set_row(v, 1, "ann", 1.0);
        CHECK(!db_insert_row(db, t, v, 2, NULL));
        CHECK(strstr(db_error(db), "has 3 columns") != NULL);
        set_row(v, 1, "ann", 1.0);
        v[1].type = RV_INT;
        v[1].i = 5;
        CHECK(!db_insert_row(db, t, v, 3, NULL));
        CHECK(strstr(db_error(db), "expects text") != NULL);
        set_row(v, 1, "ann", 1.0);
        v[2].type = RV_TEXT;
        v[2].s = "x";
        v[2].len = 1;
        CHECK(!db_insert_row(db, t, v, 3, NULL));
        CHECK(strstr(db_error(db), "expects real") != NULL);
        set_row(v, 1, "ann", 1.0);
        v[0].type = RV_REAL;
        v[0].r = 1.0;
        CHECK(!db_insert_row(db, t, v, 3, NULL));
        CHECK(strstr(db_error(db), "expects int") != NULL);
        set_row(v, 1, "ann", 1.0);
        v[2].type = RV_INT;
        v[2].i = 3;
        CHECK(db_insert_row(db, t, v, 3, NULL));
    }
    CHECK(db_rollback(db));
    db_close(db);
    cleanup();
}

static void test_row_operations(void) {
    make_path("rows");
    Database *db = open_db();
    CHECK(db != NULL);
    if (!db) {
        return;
    }
    CHECK(db_begin(db));
    CHECK(db_create_table(db, "users", USERS, 3));
    Table *t = db_find_table(db, "users");
    CHECK(t != NULL);
    if (!t) {
        db_close(db);
        return;
    }
    RecValue v[3];
    int64_t id = 0;
    for (int i = 1; i <= 3; i++) {
        set_row(v, i, "row", 0.5);
        CHECK(db_insert_row(db, t, v, 3, &id));
    }
    set_row(v, 2, "dup", 0.5);
    CHECK(!db_insert_row(db, t, v, 3, NULL));
    CHECK(strstr(db_error(db), "duplicate key 2") != NULL);

    set_row(v, 2, "changed", 9.5);
    CHECK(db_update_row(db, t, 2, v, 3));
    CHECK(row_name_is(db, t, 2, "changed"));
    set_row(v, 7, "x", 1.0);
    CHECK(!db_update_row(db, t, 2, v, 3));
    CHECK(strstr(db_error(db), "primary key") != NULL);
    set_row(v, 99, "x", 1.0);
    CHECK(!db_update_row(db, t, 99, v, 3));

    CHECK(db_delete_row(db, t, 1));
    CHECK(!db_delete_row(db, t, 1));

    char big[2001];
    memset(big, 'x', 2000);
    big[2000] = '\0';
    set_row(v, 50, big, 1.0);
    CHECK(!db_insert_row(db, t, v, 3, NULL));
    CHECK(strstr(db_error(db), "too large") != NULL);

    CHECK(db_commit(db));
    CHECK_INT(scan_count(db, t), 2);
    db_close(db);
    cleanup();
}

static void test_procs(void) {
    make_path("procs");
    Database *db = open_db();
    CHECK(db != NULL);
    if (!db) {
        return;
    }
    CHECK(db_begin(db));
    CHECK(db_save_proc(db, "p1", "(defproc p1 (x) x)"));
    CHECK(db_save_proc(db, "p1", "(defproc p1 (x) (+ x 1))"));
    CHECK(db_save_proc(db, "p2", "(defproc p2 () 2)"));
    CHECK(!db_save_proc(db, "bad name", "x"));
    CHECK(db_commit(db));
    CHECK_INT(db->nprocs, 2);
    db_close(db);

    db = open_db();
    CHECK(db != NULL);
    if (!db) {
        return;
    }
    CHECK_INT(db->nprocs, 2);
    Proc *p = db_find_proc(db, "p1");
    CHECK(p != NULL);
    if (p) {
        CHECK_STR(p->source, "(defproc p1 (x) (+ x 1))");
    }
    CHECK(db_begin(db));
    CHECK(db_save_proc(db, "p3", "(defproc p3 () 3)"));
    CHECK_INT(db->nprocs, 3);
    CHECK(db_rollback(db));
    CHECK_INT(db->nprocs, 2);
    CHECK(db_find_proc(db, "p3") == NULL);
    db_close(db);
    cleanup();
}

static void test_drop_table(void) {
    make_path("drop");
    Database *db = open_db();
    CHECK(db != NULL);
    if (!db) {
        return;
    }
    CHECK(db_begin(db));
    CHECK(db_create_table(db, "one", USERS, 3));
    CHECK(db_create_table(db, "two", USERS, 3));
    CHECK(db_commit(db));
    CHECK(db_begin(db));
    CHECK(db_drop_table(db, "one"));
    CHECK(!db_drop_table(db, "one"));
    CHECK(db_commit(db));
    CHECK_INT(db->ntables, 1);
    db_close(db);

    db = open_db();
    CHECK(db != NULL);
    if (db) {
        CHECK_INT(db->ntables, 1);
        CHECK(db_find_table(db, "two") != NULL);
        CHECK(db_find_table(db, "one") == NULL);
        db_close(db);
    }
    cleanup();
}

static void test_foreign_file(void) {
    make_path("foreign");
    FILE *f = fopen(path, "wb");
    CHECK(f != NULL);
    if (!f) {
        return;
    }
    char block[PAGE_SIZE];
    memset(block, 'x', sizeof block);
    fwrite(block, 1, sizeof block, f);
    fclose(f);
    char err[256];
    Database *db = db_open(path, 16, err, sizeof err);
    CHECK(db == NULL);
    CHECK(strstr(err, "not a parendb") != NULL);
    cleanup();
}

int main(void) {
    RUN_TEST(test_create_and_reopen);
    RUN_TEST(test_rollback_reverts_catalog);
    RUN_TEST(test_validation);
    RUN_TEST(test_row_operations);
    RUN_TEST(test_procs);
    RUN_TEST(test_drop_table);
    RUN_TEST(test_foreign_file);
    return test_report();
}
