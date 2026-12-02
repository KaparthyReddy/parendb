#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "harness.h"
#include "storage/btree.h"
#include "storage/bytes.h"
#include "storage/pager.h"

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
    Pager *pager;
    BTree tree;
} Fixture;

static bool fixture_open(Fixture *f, const char *name, size_t cache) {
    make_path(name);
    char err[256];
    f->pager = pager_open(path, cache, err, sizeof err);
    if (!f->pager) {
        return false;
    }
    uint32_t root = 0;
    if (!pager_begin(f->pager) || !btree_create(f->pager, &root)) {
        return false;
    }
    btree_init(&f->tree, f->pager, root);
    return true;
}

static void fixture_close(Fixture *f) {
    pager_close(f->pager);
    cleanup();
}

static void make_payload(uint8_t *buf, int64_t key, size_t len) {
    put_i64(buf, key);
    for (size_t i = 8; i < len; i++) {
        buf[i] = (uint8_t)(key + (int64_t)i);
    }
}

static bool payload_ok(const uint8_t *buf, size_t len, int64_t key) {
    if (len < 8 || get_i64(buf) != key) {
        return false;
    }
    for (size_t i = 8; i < len; i++) {
        if (buf[i] != (uint8_t)(key + (int64_t)i)) {
            return false;
        }
    }
    return true;
}

static BtResult put(BTree *t, int64_t key, size_t len) {
    uint8_t buf[BT_MAX_PAYLOAD + 8];
    make_payload(buf, key, len);
    return btree_insert(t, key, buf, len);
}

static bool has(BTree *t, int64_t key) {
    const uint8_t *pl = NULL;
    size_t len = 0;
    return btree_find(t, key, &pl, &len) == BT_OK && payload_ok(pl, len, key);
}

static bool missing(BTree *t, int64_t key) {
    return btree_find(t, key, NULL, NULL) == BT_NOTFOUND;
}

static long scan(BTree *t) {
    BTCursor c;
    BtResult r = btree_cursor_first(t, &c);
    if (r == BT_NOTFOUND) {
        return 0;
    }
    if (r != BT_OK) {
        return -1;
    }
    long count = 0;
    int64_t prev = 0;
    bool first = true;
    for (;;) {
        int64_t key = 0;
        const uint8_t *pl = NULL;
        size_t len = 0;
        if (btree_cursor_get(&c, &key, &pl, &len) != BT_OK) {
            return -1;
        }
        if (!first && key <= prev) {
            return -2;
        }
        if (!payload_ok(pl, len, key)) {
            return -3;
        }
        prev = key;
        first = false;
        count++;
        r = btree_cursor_next(&c);
        if (r == BT_NOTFOUND) {
            break;
        }
        if (r != BT_OK) {
            return -1;
        }
    }
    return count;
}

static void test_basic(void) {
    Fixture f;
    CHECK(fixture_open(&f, "basic", 256));
    BTree *t = &f.tree;
    CHECK(put(t, 5, 16) == BT_OK);
    CHECK(put(t, 3, 16) == BT_OK);
    CHECK(put(t, 9, 16) == BT_OK);
    CHECK(has(t, 3));
    CHECK(has(t, 5));
    CHECK(has(t, 9));
    CHECK(missing(t, 4));
    CHECK(put(t, 5, 16) == BT_DUPLICATE);
    CHECK(put(t, 6, BT_MAX_PAYLOAD + 1) == BT_TOO_LARGE);
    CHECK(put(t, 6, BT_MAX_PAYLOAD) == BT_OK);
    CHECK(btree_insert(t, 100, NULL, 0) == BT_OK);
    const uint8_t *pl = NULL;
    size_t len = 99;
    CHECK(btree_find(t, 100, &pl, &len) == BT_OK);
    CHECK_INT(len, 0);
    CHECK(btree_insert(t, -7, (const uint8_t *)"neg", 3) == BT_OK);
    CHECK(btree_find(t, -7, &pl, &len) == BT_OK);
    CHECK_INT(len, 3);
    CHECK(memcmp(pl, "neg", 3) == 0);
    fixture_close(&f);
}

static void test_ascending(void) {
    Fixture f;
    CHECK(fixture_open(&f, "ascending", 256));
    BTree *t = &f.tree;
    bool ok = true;
    for (int64_t i = 1; i <= 5000; i++) {
        ok = ok && put(t, i, 40) == BT_OK;
    }
    CHECK(ok);
    ok = true;
    for (int64_t i = 1; i <= 5000; i++) {
        ok = ok && has(t, i);
    }
    CHECK(ok);
    CHECK(missing(t, 0));
    CHECK(missing(t, 5001));
    CHECK_INT(scan(t), 5000);
    fixture_close(&f);
}

static void test_descending(void) {
    Fixture f;
    CHECK(fixture_open(&f, "descending", 256));
    BTree *t = &f.tree;
    bool ok = true;
    for (int64_t i = 5000; i >= 1; i--) {
        ok = ok && put(t, i, 40) == BT_OK;
    }
    CHECK(ok);
    CHECK_INT(scan(t), 5000);
    fixture_close(&f);
}

static void test_random_order(void) {
    Fixture f;
    CHECK(fixture_open(&f, "random", 256));
    BTree *t = &f.tree;
    bool ok = true;
    for (int64_t i = 1; i <= 5000; i++) {
        ok = ok && put(t, (i * 7919) % 10007, 40) == BT_OK;
    }
    CHECK(ok);
    ok = true;
    for (int64_t i = 1; i <= 5000; i++) {
        ok = ok && has(t, (i * 7919) % 10007);
    }
    CHECK(ok);
    CHECK_INT(scan(t), 5000);
    fixture_close(&f);
}

static void test_variable_sizes(void) {
    Fixture f;
    CHECK(fixture_open(&f, "variable", 256));
    BTree *t = &f.tree;
    bool ok = true;
    for (int64_t i = 1; i <= 3000; i++) {
        int64_t key = (i * 7919) % 10007;
        ok = ok && put(t, key, 8 + (size_t)((key * 37) % 1000)) == BT_OK;
    }
    CHECK(ok);
    ok = true;
    for (int64_t i = 1; i <= 3000; i++) {
        int64_t key = (i * 7919) % 10007;
        const uint8_t *pl = NULL;
        size_t len = 0;
        ok = ok && btree_find(t, key, &pl, &len) == BT_OK;
        ok = ok && len == 8 + (size_t)((key * 37) % 1000) && payload_ok(pl, len, key);
    }
    CHECK(ok);
    CHECK_INT(scan(t), 3000);
    fixture_close(&f);
}

static void test_delete(void) {
    Fixture f;
    CHECK(fixture_open(&f, "delete", 256));
    BTree *t = &f.tree;
    bool ok = true;
    for (int64_t i = 1; i <= 4000; i++) {
        ok = ok && put(t, i, 24) == BT_OK;
    }
    CHECK(ok);
    for (int64_t i = 2; i <= 4000; i += 2) {
        ok = ok && btree_delete(t, i) == BT_OK;
    }
    CHECK(ok);
    ok = true;
    for (int64_t i = 1; i <= 4000; i++) {
        ok = ok && (i % 2 == 1 ? has(t, i) : missing(t, i));
    }
    CHECK(ok);
    CHECK_INT(scan(t), 2000);
    CHECK(btree_delete(t, 2) == BT_NOTFOUND);
    for (int64_t i = 1; i <= 4000; i += 2) {
        ok = ok && btree_delete(t, i) == BT_OK;
    }
    CHECK(ok);
    CHECK_INT(scan(t), 0);
    for (int64_t i = 1; i <= 100; i++) {
        ok = ok && put(t, i, 24) == BT_OK;
    }
    CHECK(ok);
    CHECK_INT(scan(t), 100);
    fixture_close(&f);
}

static void test_update(void) {
    Fixture f;
    CHECK(fixture_open(&f, "update", 256));
    BTree *t = &f.tree;
    bool ok = true;
    for (int64_t i = 1; i <= 500; i++) {
        ok = ok && put(t, i, 20) == BT_OK;
    }
    CHECK(ok);
    uint8_t buf[200];
    make_payload(buf, 250, 200);
    CHECK(btree_update(t, 250, buf, 200) == BT_OK);
    const uint8_t *pl = NULL;
    size_t len = 0;
    CHECK(btree_find(t, 250, &pl, &len) == BT_OK);
    CHECK_INT(len, 200);
    CHECK(payload_ok(pl, len, 250));
    CHECK(btree_update(t, 9999, buf, 20) == BT_NOTFOUND);
    CHECK(btree_update(t, 250, buf, BT_MAX_PAYLOAD + 1) == BT_TOO_LARGE);
    CHECK_INT(scan(t), 500);
    fixture_close(&f);
}

static void test_seek(void) {
    Fixture f;
    CHECK(fixture_open(&f, "seek", 256));
    BTree *t = &f.tree;
    for (int64_t k = 1; k <= 100; k++) {
        put(t, k * 10, 16);
    }
    BTCursor c;
    int64_t key = 0;
    CHECK(btree_cursor_seek(t, &c, 15) == BT_OK);
    CHECK(btree_cursor_get(&c, &key, NULL, NULL) == BT_OK);
    CHECK_INT(key, 20);
    CHECK(btree_cursor_seek(t, &c, 10) == BT_OK);
    CHECK(btree_cursor_get(&c, &key, NULL, NULL) == BT_OK);
    CHECK_INT(key, 10);
    CHECK(btree_cursor_seek(t, &c, -5) == BT_OK);
    CHECK(btree_cursor_get(&c, &key, NULL, NULL) == BT_OK);
    CHECK_INT(key, 10);
    CHECK(btree_cursor_seek(t, &c, 1000) == BT_OK);
    CHECK(btree_cursor_get(&c, &key, NULL, NULL) == BT_OK);
    CHECK_INT(key, 1000);
    CHECK(btree_cursor_seek(t, &c, 1001) == BT_NOTFOUND);
    CHECK(btree_cursor_seek(t, &c, 985) == BT_OK);
    CHECK(btree_cursor_get(&c, &key, NULL, NULL) == BT_OK);
    CHECK_INT(key, 990);
    CHECK(btree_cursor_next(&c) == BT_OK);
    CHECK(btree_cursor_get(&c, &key, NULL, NULL) == BT_OK);
    CHECK_INT(key, 1000);
    CHECK(btree_cursor_next(&c) == BT_NOTFOUND);
    fixture_close(&f);
}

static void test_last_key(void) {
    Fixture f;
    CHECK(fixture_open(&f, "lastkey", 256));
    BTree *t = &f.tree;
    int64_t key = 0;
    CHECK(btree_last_key(t, &key) == BT_NOTFOUND);
    bool ok = true;
    for (int64_t i = 1; i <= 1000; i++) {
        ok = ok && put(t, i, 30) == BT_OK;
    }
    CHECK(ok);
    CHECK(btree_last_key(t, &key) == BT_OK);
    CHECK_INT(key, 1000);
    CHECK(btree_delete(t, 1000) == BT_OK);
    CHECK(btree_last_key(t, &key) == BT_OK);
    CHECK_INT(key, 999);
    for (int64_t i = 500; i <= 999; i++) {
        ok = ok && btree_delete(t, i) == BT_OK;
    }
    CHECK(ok);
    CHECK(btree_last_key(t, &key) == BT_OK);
    CHECK_INT(key, 499);
    fixture_close(&f);
}

static void test_requires_transaction(void) {
    Fixture f;
    CHECK(fixture_open(&f, "notxn", 256));
    BTree *t = &f.tree;
    CHECK(put(t, 1, 16) == BT_OK);
    CHECK(pager_commit(f.pager));
    CHECK(put(t, 2, 16) == BT_ERROR);
    CHECK(strstr(pager_error(f.pager), "transaction") != NULL);
    CHECK(btree_delete(t, 1) == BT_ERROR);
    CHECK(has(t, 1));
    fixture_close(&f);
}

static void test_persistence(void) {
    Fixture f;
    CHECK(fixture_open(&f, "persist", 256));
    bool ok = true;
    for (int64_t i = 1; i <= 2000; i++) {
        ok = ok && put(&f.tree, i, 30) == BT_OK;
    }
    CHECK(ok);
    CHECK(pager_commit(f.pager));
    uint32_t root = f.tree.root;
    pager_close(f.pager);

    char err[256];
    Pager *p = pager_open(path, 64, err, sizeof err);
    CHECK(p != NULL);
    if (!p) {
        cleanup();
        return;
    }
    BTree t;
    btree_init(&t, p, root);
    CHECK_INT(scan(&t), 2000);
    CHECK(has(&t, 1234));
    CHECK(missing(&t, 2001));
    pager_close(p);
    cleanup();
}

static void test_rollback(void) {
    Fixture f;
    CHECK(fixture_open(&f, "btrollback", 256));
    BTree *t = &f.tree;
    bool ok = true;
    for (int64_t i = 1; i <= 500; i++) {
        ok = ok && put(t, i, 20) == BT_OK;
    }
    CHECK(ok);
    CHECK(pager_commit(f.pager));
    uint32_t pages = pager_page_count(f.pager);

    CHECK(pager_begin(f.pager));
    for (int64_t i = 501; i <= 3000; i++) {
        ok = ok && put(t, i, 20) == BT_OK;
    }
    for (int64_t i = 1; i <= 100; i++) {
        ok = ok && btree_delete(t, i) == BT_OK;
    }
    CHECK(ok);
    CHECK_INT(scan(t), 2900);
    CHECK(pager_rollback(f.pager));
    CHECK_INT(scan(t), 500);
    CHECK_INT(pager_page_count(f.pager), pages);
    CHECK(has(t, 1));
    CHECK(missing(t, 501));

    CHECK(pager_begin(f.pager));
    CHECK(put(t, 501, 20) == BT_OK);
    CHECK(pager_commit(f.pager));
    CHECK_INT(scan(t), 501);
    fixture_close(&f);
}

static void test_small_cache(void) {
    Fixture f;
    CHECK(fixture_open(&f, "smallcache", 16));
    BTree *t = &f.tree;
    bool ok = true;
    for (int64_t i = 1; i <= 20000; i++) {
        ok = ok && put(t, i, 100) == BT_OK;
    }
    CHECK(ok);
    CHECK_INT(scan(t), 20000);
    CHECK(pager_commit(f.pager));
    uint32_t root = t->root;
    pager_close(f.pager);

    char err[256];
    Pager *p = pager_open(path, 16, err, sizeof err);
    CHECK(p != NULL);
    if (!p) {
        cleanup();
        return;
    }
    BTree t2;
    btree_init(&t2, p, root);
    CHECK_INT(scan(&t2), 20000);
    CHECK(has(&t2, 12345));
    pager_close(p);
    cleanup();
}

int main(void) {
    RUN_TEST(test_basic);
    RUN_TEST(test_ascending);
    RUN_TEST(test_descending);
    RUN_TEST(test_random_order);
    RUN_TEST(test_variable_sizes);
    RUN_TEST(test_delete);
    RUN_TEST(test_update);
    RUN_TEST(test_seek);
    RUN_TEST(test_last_key);
    RUN_TEST(test_requires_transaction);
    RUN_TEST(test_persistence);
    RUN_TEST(test_rollback);
    RUN_TEST(test_small_cache);
    return test_report();
}
