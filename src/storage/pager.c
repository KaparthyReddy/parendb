#include "storage/pager.h"

#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <unistd.h>

#include "storage/bytes.h"

#define JOURNAL_MAGIC "PDBJRNL1"
#define JOURNAL_HEADER 16u
#define JOURNAL_RECORD (4u + PAGE_SIZE)

typedef struct {
    uint32_t page_no;
    uint32_t epoch;
    uint64_t lru;
    bool dirty;
    int32_t hash_next;
    uint8_t data[PAGE_SIZE];
} CacheEntry;

struct Pager {
    int fd;
    char *path;
    char *journal_path;
    uint32_t page_count;
    CacheEntry *entries;
    size_t capacity;
    int32_t *buckets;
    size_t nbuckets;
    uint32_t epoch;
    uint64_t tick;
    bool in_txn;
    uint32_t orig_page_count;
    int journal_fd;
    uint64_t journal_len;
    bool journal_synced;
    uint8_t *journaled;
    char error[256];
};

void pager_set_error(Pager *p, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(p->error, sizeof p->error, fmt, ap);
    va_end(ap);
}

const char *pager_error(const Pager *p) {
    return p->error;
}

uint32_t pager_page_count(const Pager *p) {
    return p->page_count;
}

bool pager_in_txn(const Pager *p) {
    return p->in_txn;
}

void pager_new_epoch(Pager *p) {
    p->epoch++;
}

static void report(char *err, size_t err_size, const char *fmt, ...) {
    if (!err || err_size == 0) {
        return;
    }
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(err, err_size, fmt, ap);
    va_end(ap);
}

static bool read_full(int fd, void *buf, size_t n, off_t off) {
    uint8_t *b = buf;
    while (n > 0) {
        ssize_t r = pread(fd, b, n, off);
        if (r < 0) {
            if (errno == EINTR) {
                continue;
            }
            return false;
        }
        if (r == 0) {
            return false;
        }
        b += r;
        n -= (size_t)r;
        off += r;
    }
    return true;
}

static bool write_full(int fd, const void *buf, size_t n, off_t off) {
    const uint8_t *b = buf;
    while (n > 0) {
        ssize_t r = pwrite(fd, b, n, off);
        if (r < 0) {
            if (errno == EINTR) {
                continue;
            }
            return false;
        }
        b += r;
        n -= (size_t)r;
        off += r;
    }
    return true;
}

static bool bit_test(const uint8_t *bits, uint32_t i) {
    return (bits[i / 8] >> (i % 8)) & 1u;
}

static void bit_set(uint8_t *bits, uint32_t i) {
    bits[i / 8] = (uint8_t)(bits[i / 8] | (1u << (i % 8)));
}

static void hash_insert(Pager *p, CacheEntry *e) {
    size_t b = e->page_no % p->nbuckets;
    e->hash_next = p->buckets[b];
    p->buckets[b] = (int32_t)(e - p->entries);
}

static void unhash(Pager *p, CacheEntry *e) {
    size_t b = e->page_no % p->nbuckets;
    int32_t self = (int32_t)(e - p->entries);
    int32_t *link = &p->buckets[b];
    while (*link >= 0) {
        if (*link == self) {
            *link = e->hash_next;
            return;
        }
        link = &p->entries[*link].hash_next;
    }
}

static bool sync_journal(Pager *p) {
    if (p->journal_fd >= 0 && !p->journal_synced) {
        if (fsync(p->journal_fd) != 0) {
            pager_set_error(p, "journal fsync failed: %s", strerror(errno));
            return false;
        }
        p->journal_synced = true;
    }
    return true;
}

static bool flush_entry(Pager *p, CacheEntry *e) {
    if (!sync_journal(p)) {
        return false;
    }
    if (!write_full(p->fd, e->data, PAGE_SIZE, (off_t)(e->page_no - 1) * PAGE_SIZE)) {
        pager_set_error(p, "write of page %u failed: %s", e->page_no, strerror(errno));
        return false;
    }
    e->dirty = false;
    return true;
}

static CacheEntry *acquire_slot(Pager *p, uint32_t page_no) {
    CacheEntry *slot = NULL;
    for (size_t i = 0; i < p->capacity; i++) {
        if (p->entries[i].page_no == 0) {
            slot = &p->entries[i];
            break;
        }
    }
    if (!slot) {
        CacheEntry *victim = NULL;
        for (size_t i = 0; i < p->capacity; i++) {
            CacheEntry *e = &p->entries[i];
            if (e->epoch == p->epoch) {
                continue;
            }
            if (!victim || e->lru < victim->lru) {
                victim = e;
            }
        }
        if (!victim) {
            pager_set_error(p, "page cache exhausted (one operation touched too many pages)");
            return NULL;
        }
        if (victim->dirty && !flush_entry(p, victim)) {
            return NULL;
        }
        unhash(p, victim);
        victim->page_no = 0;
        slot = victim;
    }
    slot->page_no = page_no;
    slot->dirty = false;
    slot->epoch = p->epoch;
    slot->lru = ++p->tick;
    hash_insert(p, slot);
    return slot;
}

static CacheEntry *get_entry(Pager *p, uint32_t page_no) {
    if (page_no == 0 || page_no > p->page_count) {
        pager_set_error(p, "page %u is out of range", page_no);
        return NULL;
    }
    size_t b = page_no % p->nbuckets;
    for (int32_t i = p->buckets[b]; i >= 0; i = p->entries[i].hash_next) {
        CacheEntry *e = &p->entries[i];
        if (e->page_no == page_no) {
            e->epoch = p->epoch;
            e->lru = ++p->tick;
            return e;
        }
    }
    CacheEntry *e = acquire_slot(p, page_no);
    if (!e) {
        return NULL;
    }
    if (!read_full(p->fd, e->data, PAGE_SIZE, (off_t)(page_no - 1) * PAGE_SIZE)) {
        pager_set_error(p, "read of page %u failed", page_no);
        unhash(p, e);
        e->page_no = 0;
        return NULL;
    }
    return e;
}

static bool ensure_journal(Pager *p) {
    if (p->journal_fd >= 0) {
        return true;
    }
    int fd = open(p->journal_path, O_RDWR | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) {
        pager_set_error(p, "cannot create journal: %s", strerror(errno));
        return false;
    }
    uint8_t header[JOURNAL_HEADER];
    memset(header, 0, sizeof header);
    memcpy(header, JOURNAL_MAGIC, 8);
    put_u32(header + 8, p->orig_page_count);
    if (!write_full(fd, header, sizeof header, 0)) {
        pager_set_error(p, "cannot write journal header: %s", strerror(errno));
        close(fd);
        return false;
    }
    p->journal_fd = fd;
    p->journal_len = JOURNAL_HEADER;
    p->journal_synced = false;
    return true;
}

static bool journal_page(Pager *p, uint32_t page_no, const uint8_t *data) {
    if (!ensure_journal(p)) {
        return false;
    }
    uint8_t head[4];
    put_u32(head, page_no);
    if (!write_full(p->journal_fd, head, sizeof head, (off_t)p->journal_len) ||
        !write_full(p->journal_fd, data, PAGE_SIZE, (off_t)(p->journal_len + 4))) {
        pager_set_error(p, "journal write failed: %s", strerror(errno));
        return false;
    }
    p->journal_len += JOURNAL_RECORD;
    p->journal_synced = false;
    bit_set(p->journaled, page_no - 1);
    return true;
}

static bool replay_journal(int dbfd, int jfd, uint64_t jlen, uint32_t orig_count) {
    uint8_t head[4];
    uint8_t page[PAGE_SIZE];
    uint64_t off = JOURNAL_HEADER;
    while (off + JOURNAL_RECORD <= jlen) {
        if (!read_full(jfd, head, sizeof head, (off_t)off) ||
            !read_full(jfd, page, PAGE_SIZE, (off_t)(off + 4))) {
            break;
        }
        uint32_t no = get_u32(head);
        if (no >= 1 && no <= orig_count) {
            if (!write_full(dbfd, page, PAGE_SIZE, (off_t)(no - 1) * PAGE_SIZE)) {
                return false;
            }
        }
        off += JOURNAL_RECORD;
    }
    return true;
}

static bool recover_journal(Pager *p) {
    int jfd = open(p->journal_path, O_RDWR);
    if (jfd < 0) {
        if (errno == ENOENT) {
            return true;
        }
        pager_set_error(p, "cannot open journal: %s", strerror(errno));
        return false;
    }
    off_t jsize = lseek(jfd, 0, SEEK_END);
    uint8_t header[JOURNAL_HEADER];
    bool valid = jsize >= (off_t)JOURNAL_HEADER && read_full(jfd, header, sizeof header, 0) &&
                 memcmp(header, JOURNAL_MAGIC, 8) == 0;
    if (valid) {
        uint32_t orig = get_u32(header + 8);
        if (!replay_journal(p->fd, jfd, (uint64_t)jsize, orig)) {
            pager_set_error(p, "journal replay failed: %s", strerror(errno));
            close(jfd);
            return false;
        }
        if (ftruncate(p->fd, (off_t)orig * PAGE_SIZE) != 0 || fsync(p->fd) != 0) {
            pager_set_error(p, "journal recovery failed: %s", strerror(errno));
            close(jfd);
            return false;
        }
    }
    close(jfd);
    unlink(p->journal_path);
    return true;
}

static void pager_destroy(Pager *p) {
    if (p->journal_fd >= 0) {
        close(p->journal_fd);
    }
    if (p->fd >= 0) {
        close(p->fd);
    }
    free(p->journaled);
    free(p->entries);
    free(p->buckets);
    free(p->path);
    free(p->journal_path);
    free(p);
}

Pager *pager_open(const char *path, size_t cache_pages, char *err, size_t err_size) {
    Pager *p = calloc(1, sizeof *p);
    if (!p) {
        report(err, err_size, "out of memory");
        return NULL;
    }
    p->fd = -1;
    p->journal_fd = -1;
    p->epoch = 1;
    if (cache_pages == 0) {
        cache_pages = PAGER_DEFAULT_CACHE;
    }
    if (cache_pages < 16) {
        cache_pages = 16;
    }
    p->capacity = cache_pages;
    p->nbuckets = cache_pages * 2 + 1;
    size_t plen = strlen(path);
    p->path = malloc(plen + 1);
    p->journal_path = malloc(plen + 9);
    p->entries = calloc(p->capacity, sizeof *p->entries);
    p->buckets = malloc(p->nbuckets * sizeof *p->buckets);
    if (!p->path || !p->journal_path || !p->entries || !p->buckets) {
        report(err, err_size, "out of memory");
        pager_destroy(p);
        return NULL;
    }
    memcpy(p->path, path, plen + 1);
    snprintf(p->journal_path, plen + 9, "%s-journal", path);
    for (size_t i = 0; i < p->nbuckets; i++) {
        p->buckets[i] = -1;
    }
    p->fd = open(path, O_RDWR | O_CREAT, 0644);
    if (p->fd < 0) {
        report(err, err_size, "cannot open %s: %s", path, strerror(errno));
        pager_destroy(p);
        return NULL;
    }
    if (!recover_journal(p)) {
        report(err, err_size, "%s", p->error);
        pager_destroy(p);
        return NULL;
    }
    off_t size = lseek(p->fd, 0, SEEK_END);
    if (size < 0 || size % PAGE_SIZE != 0) {
        report(err, err_size, "corrupt database file: size is not a multiple of the page size");
        pager_destroy(p);
        return NULL;
    }
    p->page_count = (uint32_t)(size / PAGE_SIZE);
    return p;
}

static void end_txn(Pager *p) {
    if (p->journal_fd >= 0) {
        close(p->journal_fd);
        p->journal_fd = -1;
        unlink(p->journal_path);
    }
    free(p->journaled);
    p->journaled = NULL;
    p->in_txn = false;
    p->journal_len = 0;
    p->journal_synced = true;
}

bool pager_begin(Pager *p) {
    if (p->in_txn) {
        pager_set_error(p, "a transaction is already active");
        return false;
    }
    p->orig_page_count = p->page_count;
    p->journaled = calloc((size_t)p->orig_page_count / 8 + 1, 1);
    if (!p->journaled) {
        pager_set_error(p, "out of memory");
        return false;
    }
    p->journal_fd = -1;
    p->journal_len = 0;
    p->journal_synced = true;
    p->in_txn = true;
    return true;
}

bool pager_commit(Pager *p) {
    if (!p->in_txn) {
        pager_set_error(p, "no active transaction");
        return false;
    }
    if (!sync_journal(p)) {
        return false;
    }
    for (size_t i = 0; i < p->capacity; i++) {
        CacheEntry *e = &p->entries[i];
        if (e->page_no != 0 && e->dirty && !flush_entry(p, e)) {
            return false;
        }
    }
    if (fsync(p->fd) != 0) {
        pager_set_error(p, "database fsync failed: %s", strerror(errno));
        return false;
    }
    end_txn(p);
    return true;
}

bool pager_rollback(Pager *p) {
    if (!p->in_txn) {
        pager_set_error(p, "no active transaction");
        return false;
    }
    for (size_t i = 0; i < p->capacity; i++) {
        p->entries[i].page_no = 0;
        p->entries[i].dirty = false;
        p->entries[i].epoch = 0;
    }
    for (size_t i = 0; i < p->nbuckets; i++) {
        p->buckets[i] = -1;
    }
    if (p->journal_fd >= 0 && !replay_journal(p->fd, p->journal_fd, p->journal_len, p->orig_page_count)) {
        pager_set_error(p, "rollback failed: %s", strerror(errno));
        return false;
    }
    if (ftruncate(p->fd, (off_t)p->orig_page_count * PAGE_SIZE) != 0 || fsync(p->fd) != 0) {
        pager_set_error(p, "rollback failed: %s", strerror(errno));
        return false;
    }
    p->page_count = p->orig_page_count;
    end_txn(p);
    return true;
}

uint8_t *pager_get(Pager *p, uint32_t page_no) {
    CacheEntry *e = get_entry(p, page_no);
    return e ? e->data : NULL;
}

uint8_t *pager_get_writable(Pager *p, uint32_t page_no) {
    if (!p->in_txn) {
        pager_set_error(p, "write outside of a transaction");
        return NULL;
    }
    CacheEntry *e = get_entry(p, page_no);
    if (!e) {
        return NULL;
    }
    if (page_no <= p->orig_page_count && !bit_test(p->journaled, page_no - 1)) {
        if (!journal_page(p, page_no, e->data)) {
            return NULL;
        }
    }
    e->dirty = true;
    return e->data;
}

uint32_t pager_alloc(Pager *p) {
    if (!p->in_txn) {
        pager_set_error(p, "allocation outside of a transaction");
        return 0;
    }
    uint32_t no = p->page_count + 1;
    CacheEntry *e = acquire_slot(p, no);
    if (!e) {
        return 0;
    }
    memset(e->data, 0, PAGE_SIZE);
    e->dirty = true;
    p->page_count = no;
    return no;
}

void pager_close(Pager *p) {
    if (p->in_txn) {
        pager_rollback(p);
    }
    pager_destroy(p);
}

void pager_abandon(Pager *p) {
    pager_destroy(p);
}
