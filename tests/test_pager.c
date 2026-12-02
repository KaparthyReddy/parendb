#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "harness.h"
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

static bool journal_exists(void) {
    char journal[300];
    snprintf(journal, sizeof journal, "%s-journal", path);
    return access(journal, F_OK) == 0;
}

static Pager *open_pager(size_t cache) {
    char err[256];
    Pager *p = pager_open(path, cache, err, sizeof err);
    if (!p) {
        fprintf(stderr, "  open failed: %s\n", err);
    }
    return p;
}

static bool page_is(Pager *p, uint32_t no, uint8_t fill) {
    pager_new_epoch(p);
    uint8_t *pg = pager_get(p, no);
    if (!pg) {
        return false;
    }
    for (size_t i = 0; i < PAGE_SIZE; i++) {
        if (pg[i] != fill) {
            return false;
        }
    }
    return true;
}

static void test_commit_and_reopen(void) {
    make_path("commit");
    Pager *p = open_pager(0);
    CHECK(p != NULL);
    if (!p) {
        return;
    }
    CHECK_INT(pager_page_count(p), 0);
    CHECK(pager_begin(p));
    uint32_t no = pager_alloc(p);
    CHECK_INT(no, 1);
    uint8_t *pg = pager_get_writable(p, no);
    CHECK(pg != NULL);
    if (pg) {
        memset(pg, 0xAB, PAGE_SIZE);
    }
    CHECK(pager_commit(p));
    CHECK(!journal_exists());
    pager_close(p);

    p = open_pager(0);
    CHECK(p != NULL);
    if (!p) {
        return;
    }
    CHECK_INT(pager_page_count(p), 1);
    CHECK(page_is(p, 1, 0xAB));
    pager_close(p);
    cleanup();
}

static void test_rollback(void) {
    make_path("rollback");
    Pager *p = open_pager(0);
    CHECK(p != NULL);
    if (!p) {
        return;
    }
    CHECK(pager_begin(p));
    uint32_t no = pager_alloc(p);
    memset(pager_get_writable(p, no), 0x11, PAGE_SIZE);
    CHECK(pager_commit(p));

    CHECK(pager_begin(p));
    uint8_t *pg = pager_get_writable(p, 1);
    CHECK(pg != NULL);
    if (pg) {
        memset(pg, 0x22, PAGE_SIZE);
    }
    uint32_t extra = pager_alloc(p);
    CHECK_INT(extra, 2);
    CHECK_INT(pager_page_count(p), 2);
    CHECK(pager_rollback(p));
    CHECK(!pager_in_txn(p));
    CHECK_INT(pager_page_count(p), 1);
    CHECK(page_is(p, 1, 0x11));
    CHECK(pager_get(p, 2) == NULL);
    CHECK(!journal_exists());

    CHECK(pager_begin(p));
    CHECK_INT(pager_alloc(p), 2);
    CHECK(pager_commit(p));
    pager_close(p);
    cleanup();
}

static void test_eviction_with_small_cache(void) {
    make_path("evict");
    Pager *p = open_pager(16);
    CHECK(p != NULL);
    if (!p) {
        return;
    }
    CHECK(pager_begin(p));
    bool ok = true;
    for (uint32_t i = 1; i <= 200; i++) {
        pager_new_epoch(p);
        uint32_t no = pager_alloc(p);
        uint8_t *pg = no ? pager_get_writable(p, no) : NULL;
        if (no != i || !pg) {
            ok = false;
            break;
        }
        memset(pg, (int)(i & 0xFF), PAGE_SIZE);
    }
    CHECK(ok);
    CHECK(pager_commit(p));
    pager_close(p);

    p = open_pager(16);
    CHECK(p != NULL);
    if (!p) {
        return;
    }
    CHECK_INT(pager_page_count(p), 200);
    ok = true;
    for (uint32_t i = 1; i <= 200; i++) {
        ok = ok && page_is(p, i, (uint8_t)(i & 0xFF));
    }
    CHECK(ok);

    CHECK(pager_begin(p));
    for (uint32_t i = 1; i <= 200; i += 3) {
        pager_new_epoch(p);
        uint8_t *pg = pager_get_writable(p, i);
        if (!pg) {
            ok = false;
            break;
        }
        memset(pg, 0xEE, PAGE_SIZE);
    }
    CHECK(ok);
    CHECK(pager_commit(p));
    ok = true;
    for (uint32_t i = 1; i <= 200; i++) {
        ok = ok && page_is(p, i, (i - 1) % 3 == 0 ? 0xEE : (uint8_t)(i & 0xFF));
    }
    CHECK(ok);
    pager_close(p);
    cleanup();
}

static void test_crash_recovery(void) {
    make_path("crash");
    Pager *p = open_pager(16);
    CHECK(p != NULL);
    if (!p) {
        return;
    }
    CHECK(pager_begin(p));
    uint32_t no = pager_alloc(p);
    memset(pager_get_writable(p, no), 'A', PAGE_SIZE);
    CHECK(pager_commit(p));

    CHECK(pager_begin(p));
    pager_new_epoch(p);
    uint8_t *pg = pager_get_writable(p, 1);
    CHECK(pg != NULL);
    if (pg) {
        memset(pg, 'B', PAGE_SIZE);
    }
    bool ok = true;
    for (int i = 0; i < 40; i++) {
        pager_new_epoch(p);
        ok = ok && pager_alloc(p) != 0;
    }
    CHECK(ok);
    CHECK(journal_exists());
    pager_abandon(p);

    CHECK(journal_exists());
    p = open_pager(16);
    CHECK(p != NULL);
    if (!p) {
        return;
    }
    CHECK(!journal_exists());
    CHECK_INT(pager_page_count(p), 1);
    CHECK(page_is(p, 1, 'A'));
    pager_close(p);
    cleanup();
}

static void test_errors(void) {
    make_path("errors");
    Pager *p = open_pager(0);
    CHECK(p != NULL);
    if (!p) {
        return;
    }
    CHECK(pager_get(p, 1) == NULL);
    CHECK(strstr(pager_error(p), "out of range") != NULL);
    CHECK(pager_get_writable(p, 1) == NULL);
    CHECK(strstr(pager_error(p), "transaction") != NULL);
    CHECK_INT(pager_alloc(p), 0);
    CHECK(!pager_commit(p));
    CHECK(!pager_rollback(p));
    CHECK(pager_begin(p));
    CHECK(!pager_begin(p));
    CHECK_INT(pager_alloc(p), 1);
    CHECK(pager_commit(p));
    pager_close(p);
    cleanup();
}

static void test_cache_exhausted(void) {
    make_path("exhausted");
    Pager *p = open_pager(16);
    CHECK(p != NULL);
    if (!p) {
        return;
    }
    CHECK(pager_begin(p));
    pager_new_epoch(p);
    bool ok = true;
    for (uint32_t i = 1; i <= 16; i++) {
        ok = ok && pager_alloc(p) == i;
    }
    CHECK(ok);
    CHECK_INT(pager_alloc(p), 0);
    CHECK(strstr(pager_error(p), "exhausted") != NULL);
    pager_new_epoch(p);
    CHECK_INT(pager_alloc(p), 17);
    CHECK(pager_rollback(p));
    CHECK_INT(pager_page_count(p), 0);
    pager_close(p);
    cleanup();
}

int main(void) {
    RUN_TEST(test_commit_and_reopen);
    RUN_TEST(test_rollback);
    RUN_TEST(test_eviction_with_small_cache);
    RUN_TEST(test_crash_recovery);
    RUN_TEST(test_errors);
    RUN_TEST(test_cache_exhausted);
    return test_report();
}
