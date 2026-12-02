#include "storage/btree.h"

#include <string.h>

#include "storage/bytes.h"

#define NODE_LEAF 1u
#define NODE_INTERNAL 2u
#define NODE_HEADER 16u
#define NODE_CAPACITY (PAGE_SIZE - NODE_HEADER)
#define LEAF_CELL_OVERHEAD 10u
#define INTERNAL_CELL_SIZE 12u
#define INTERNAL_MAX_CELLS (NODE_CAPACITY / INTERNAL_CELL_SIZE)
#define MAX_DEPTH 64

typedef struct {
    bool split;
    int64_t sep_key;
    uint32_t new_page;
} SplitInfo;

static inline uint8_t node_type(const uint8_t *pg) { return pg[0]; }
static inline uint16_t node_ncells(const uint8_t *pg) { return get_u16(pg + 2); }
static inline void set_ncells(uint8_t *pg, uint16_t n) { put_u16(pg + 2, n); }
static inline uint16_t node_used(const uint8_t *pg) { return get_u16(pg + 4); }
static inline void set_used(uint8_t *pg, uint16_t n) { put_u16(pg + 4, n); }
static inline uint32_t leaf_next(const uint8_t *pg) { return get_u32(pg + 8); }
static inline void set_leaf_next(uint8_t *pg, uint32_t n) { put_u32(pg + 8, n); }
static inline uint32_t internal_right(const uint8_t *pg) { return get_u32(pg + 12); }
static inline void set_internal_right(uint8_t *pg, uint32_t n) { put_u32(pg + 12, n); }

static inline uint32_t internal_child(const uint8_t *pg, uint16_t i) {
    return get_u32(pg + NODE_HEADER + (size_t)i * INTERNAL_CELL_SIZE);
}

static inline int64_t internal_key(const uint8_t *pg, uint16_t i) {
    return get_i64(pg + NODE_HEADER + (size_t)i * INTERNAL_CELL_SIZE + 4);
}

static inline void internal_set(uint8_t *pg, uint16_t i, uint32_t child, int64_t key) {
    uint8_t *cell = pg + NODE_HEADER + (size_t)i * INTERNAL_CELL_SIZE;
    put_u32(cell, child);
    put_i64(cell + 4, key);
}

static inline size_t leaf_cell_size(const uint8_t *cell) {
    return LEAF_CELL_OVERHEAD + get_u16(cell + 8);
}

static void write_leaf_cell(uint8_t *dst, int64_t key, const uint8_t *payload, size_t len) {
    put_i64(dst, key);
    put_u16(dst + 8, (uint16_t)len);
    if (len > 0) {
        memcpy(dst + LEAF_CELL_OVERHEAD, payload, len);
    }
}

static BtResult corrupt(BTree *t, uint32_t page) {
    pager_set_error(t->pager, "corrupt b-tree page %u", page);
    return BT_ERROR;
}

static size_t leaf_lower_bound(const uint8_t *pg, int64_t key, uint16_t *index, bool *found) {
    const uint8_t *cells = pg + NODE_HEADER;
    uint16_t n = node_ncells(pg);
    size_t off = 0;
    for (uint16_t i = 0; i < n; i++) {
        int64_t k = get_i64(cells + off);
        if (k >= key) {
            *found = k == key;
            *index = i;
            return off;
        }
        off += leaf_cell_size(cells + off);
    }
    *found = false;
    *index = n;
    return off;
}

static uint16_t internal_find(const uint8_t *pg, int64_t key) {
    uint16_t lo = 0;
    uint16_t hi = node_ncells(pg);
    while (lo < hi) {
        uint16_t mid = (uint16_t)(lo + (hi - lo) / 2);
        if (internal_key(pg, mid) >= key) {
            hi = mid;
        } else {
            lo = (uint16_t)(mid + 1);
        }
    }
    return lo;
}

static void internal_write(uint8_t *pg, const uint32_t *children, const int64_t *keys, uint16_t count) {
    for (uint16_t i = 0; i < count; i++) {
        internal_set(pg, i, children[i], keys[i]);
    }
    set_ncells(pg, count);
}

bool btree_create(Pager *pager, uint32_t *root_out) {
    pager_new_epoch(pager);
    uint32_t no = pager_alloc(pager);
    if (!no) {
        return false;
    }
    uint8_t *pg = pager_get_writable(pager, no);
    if (!pg) {
        return false;
    }
    memset(pg, 0, PAGE_SIZE);
    pg[0] = NODE_LEAF;
    *root_out = no;
    return true;
}

void btree_init(BTree *t, Pager *pager, uint32_t root) {
    t->pager = pager;
    t->root = root;
}

static BtResult descend_to_leaf(BTree *t, int64_t key, uint32_t *leaf_no, uint8_t **leaf_pg) {
    uint32_t no = t->root;
    for (int depth = 0; depth < MAX_DEPTH; depth++) {
        uint8_t *pg = pager_get(t->pager, no);
        if (!pg) {
            return BT_ERROR;
        }
        uint8_t type = node_type(pg);
        if (type == NODE_LEAF) {
            *leaf_no = no;
            *leaf_pg = pg;
            return BT_OK;
        }
        if (type != NODE_INTERNAL) {
            return corrupt(t, no);
        }
        uint16_t n = node_ncells(pg);
        uint16_t idx = internal_find(pg, key);
        uint32_t child = idx < n ? internal_child(pg, idx) : internal_right(pg);
        if (child == 0) {
            return corrupt(t, no);
        }
        no = child;
    }
    pager_set_error(t->pager, "b-tree is too deep");
    return BT_ERROR;
}

static BtResult descend_edge(BTree *t, bool rightmost, uint32_t *leaf_no, uint8_t **leaf_pg) {
    uint32_t no = t->root;
    for (int depth = 0; depth < MAX_DEPTH; depth++) {
        uint8_t *pg = pager_get(t->pager, no);
        if (!pg) {
            return BT_ERROR;
        }
        uint8_t type = node_type(pg);
        if (type == NODE_LEAF) {
            *leaf_no = no;
            *leaf_pg = pg;
            return BT_OK;
        }
        if (type != NODE_INTERNAL || node_ncells(pg) == 0) {
            return corrupt(t, no);
        }
        uint32_t child = rightmost ? internal_right(pg) : internal_child(pg, 0);
        if (child == 0) {
            return corrupt(t, no);
        }
        no = child;
    }
    pager_set_error(t->pager, "b-tree is too deep");
    return BT_ERROR;
}

static BtResult leaf_insert(BTree *t, uint32_t page_no, uint8_t *pg, int64_t key,
                            const uint8_t *payload, size_t len, SplitInfo *out) {
    uint16_t index = 0;
    bool found = false;
    size_t off = leaf_lower_bound(pg, key, &index, &found);
    if (found) {
        return BT_DUPLICATE;
    }
    size_t cell_size = LEAF_CELL_OVERHEAD + len;
    pg = pager_get_writable(t->pager, page_no);
    if (!pg) {
        return BT_ERROR;
    }
    uint16_t ncells = node_ncells(pg);
    size_t used = node_used(pg);
    uint8_t *cells = pg + NODE_HEADER;

    if (used + cell_size <= NODE_CAPACITY) {
        memmove(cells + off + cell_size, cells + off, used - off);
        write_leaf_cell(cells + off, key, payload, len);
        set_used(pg, (uint16_t)(used + cell_size));
        set_ncells(pg, (uint16_t)(ncells + 1));
        return BT_OK;
    }

    uint8_t tmp[NODE_CAPACITY + LEAF_CELL_OVERHEAD + BT_MAX_PAYLOAD];
    memcpy(tmp, cells, off);
    write_leaf_cell(tmp + off, key, payload, len);
    memcpy(tmp + off + cell_size, cells + off, used - off);
    size_t total = used + cell_size;
    size_t total_cells = (size_t)ncells + 1;

    size_t half = total / 2;
    size_t pos = 0;
    size_t left_count = 0;
    int64_t left_max = 0;
    while (left_count + 1 < total_cells) {
        if (pos >= half) {
            break;
        }
        left_max = get_i64(tmp + pos);
        pos += leaf_cell_size(tmp + pos);
        left_count++;
    }

    uint32_t new_no = pager_alloc(t->pager);
    if (!new_no) {
        return BT_ERROR;
    }
    uint8_t *np = pager_get_writable(t->pager, new_no);
    if (!np) {
        return BT_ERROR;
    }
    uint32_t old_next = leaf_next(pg);

    memcpy(cells, tmp, pos);
    set_ncells(pg, (uint16_t)left_count);
    set_used(pg, (uint16_t)pos);
    set_leaf_next(pg, new_no);

    memset(np, 0, PAGE_SIZE);
    np[0] = NODE_LEAF;
    memcpy(np + NODE_HEADER, tmp + pos, total - pos);
    set_ncells(np, (uint16_t)(total_cells - left_count));
    set_used(np, (uint16_t)(total - pos));
    set_leaf_next(np, old_next);

    out->split = true;
    out->sep_key = left_max;
    out->new_page = new_no;
    return BT_OK;
}

static BtResult internal_insert_split(BTree *t, uint32_t page_no, uint8_t *pg, uint16_t idx,
                                      const SplitInfo *cs, SplitInfo *out) {
    uint16_t n = node_ncells(pg);
    uint32_t right = internal_right(pg);
    uint32_t children[INTERNAL_MAX_CELLS + 1];
    int64_t keys[INTERNAL_MAX_CELLS + 1];
    uint32_t new_right = right;

    for (uint16_t i = 0; i < idx; i++) {
        children[i] = internal_child(pg, i);
        keys[i] = internal_key(pg, i);
    }
    if (idx < n) {
        uint32_t c = internal_child(pg, idx);
        int64_t k_old = internal_key(pg, idx);
        children[idx] = c;
        keys[idx] = cs->sep_key;
        children[idx + 1] = cs->new_page;
        keys[idx + 1] = k_old;
        for (uint16_t i = (uint16_t)(idx + 1); i < n; i++) {
            children[i + 1] = internal_child(pg, i);
            keys[i + 1] = internal_key(pg, i);
        }
    } else {
        children[n] = right;
        keys[n] = cs->sep_key;
        new_right = cs->new_page;
    }
    uint16_t m = (uint16_t)(n + 1);

    if (m <= INTERNAL_MAX_CELLS) {
        internal_write(pg, children, keys, m);
        set_internal_right(pg, new_right);
        return BT_OK;
    }

    uint16_t mid = (uint16_t)(m / 2);
    uint32_t new_no = pager_alloc(t->pager);
    if (!new_no) {
        return BT_ERROR;
    }
    uint8_t *np = pager_get_writable(t->pager, new_no);
    if (!np) {
        return BT_ERROR;
    }
    (void)page_no;

    memset(np, 0, PAGE_SIZE);
    np[0] = NODE_INTERNAL;
    internal_write(np, children + mid + 1, keys + mid + 1, (uint16_t)(m - mid - 1));
    set_internal_right(np, new_right);

    internal_write(pg, children, keys, mid);
    set_internal_right(pg, children[mid]);

    out->split = true;
    out->sep_key = keys[mid];
    out->new_page = new_no;
    return BT_OK;
}

static BtResult insert_rec(BTree *t, uint32_t page_no, int64_t key, const uint8_t *payload,
                           size_t len, SplitInfo *out) {
    out->split = false;
    uint8_t *pg = pager_get(t->pager, page_no);
    if (!pg) {
        return BT_ERROR;
    }
    uint8_t type = node_type(pg);
    if (type == NODE_LEAF) {
        return leaf_insert(t, page_no, pg, key, payload, len, out);
    }
    if (type != NODE_INTERNAL) {
        return corrupt(t, page_no);
    }
    uint16_t n = node_ncells(pg);
    uint16_t idx = internal_find(pg, key);
    uint32_t child = idx < n ? internal_child(pg, idx) : internal_right(pg);
    if (child == 0) {
        return corrupt(t, page_no);
    }
    SplitInfo child_split;
    BtResult r = insert_rec(t, child, key, payload, len, &child_split);
    if (r != BT_OK) {
        return r;
    }
    if (!child_split.split) {
        return BT_OK;
    }
    pg = pager_get_writable(t->pager, page_no);
    if (!pg) {
        return BT_ERROR;
    }
    return internal_insert_split(t, page_no, pg, idx, &child_split, out);
}

static bool require_txn(BTree *t, const char *what) {
    if (!pager_in_txn(t->pager)) {
        pager_set_error(t->pager, "%s requires an active transaction", what);
        return false;
    }
    return true;
}

BtResult btree_insert(BTree *t, int64_t key, const uint8_t *payload, size_t len) {
    if (len > BT_MAX_PAYLOAD) {
        return BT_TOO_LARGE;
    }
    if (!require_txn(t, "insert")) {
        return BT_ERROR;
    }
    pager_new_epoch(t->pager);
    SplitInfo split;
    BtResult r = insert_rec(t, t->root, key, payload, len, &split);
    if (r != BT_OK || !split.split) {
        return r;
    }
    uint8_t *root = pager_get_writable(t->pager, t->root);
    if (!root) {
        return BT_ERROR;
    }
    uint32_t left_no = pager_alloc(t->pager);
    if (!left_no) {
        return BT_ERROR;
    }
    uint8_t *left = pager_get_writable(t->pager, left_no);
    if (!left) {
        return BT_ERROR;
    }
    memcpy(left, root, PAGE_SIZE);
    memset(root, 0, PAGE_SIZE);
    root[0] = NODE_INTERNAL;
    set_ncells(root, 1);
    internal_set(root, 0, left_no, split.sep_key);
    set_internal_right(root, split.new_page);
    return BT_OK;
}

BtResult btree_find(BTree *t, int64_t key, const uint8_t **payload, size_t *len) {
    pager_new_epoch(t->pager);
    uint32_t leaf_no = 0;
    uint8_t *pg = NULL;
    BtResult r = descend_to_leaf(t, key, &leaf_no, &pg);
    if (r != BT_OK) {
        return r;
    }
    uint16_t index = 0;
    bool found = false;
    size_t off = leaf_lower_bound(pg, key, &index, &found);
    if (!found) {
        return BT_NOTFOUND;
    }
    const uint8_t *cell = pg + NODE_HEADER + off;
    if (payload) {
        *payload = cell + LEAF_CELL_OVERHEAD;
    }
    if (len) {
        *len = get_u16(cell + 8);
    }
    return BT_OK;
}

BtResult btree_delete(BTree *t, int64_t key) {
    if (!require_txn(t, "delete")) {
        return BT_ERROR;
    }
    pager_new_epoch(t->pager);
    uint32_t leaf_no = 0;
    uint8_t *pg = NULL;
    BtResult r = descend_to_leaf(t, key, &leaf_no, &pg);
    if (r != BT_OK) {
        return r;
    }
    uint16_t index = 0;
    bool found = false;
    size_t off = leaf_lower_bound(pg, key, &index, &found);
    if (!found) {
        return BT_NOTFOUND;
    }
    pg = pager_get_writable(t->pager, leaf_no);
    if (!pg) {
        return BT_ERROR;
    }
    uint8_t *cells = pg + NODE_HEADER;
    size_t used = node_used(pg);
    size_t size = leaf_cell_size(cells + off);
    memmove(cells + off, cells + off + size, used - off - size);
    memset(cells + used - size, 0, size);
    set_used(pg, (uint16_t)(used - size));
    set_ncells(pg, (uint16_t)(node_ncells(pg) - 1));
    return BT_OK;
}

BtResult btree_update(BTree *t, int64_t key, const uint8_t *payload, size_t len) {
    if (len > BT_MAX_PAYLOAD) {
        return BT_TOO_LARGE;
    }
    BtResult r = btree_delete(t, key);
    if (r != BT_OK) {
        return r;
    }
    return btree_insert(t, key, payload, len);
}

static BtResult cursor_enter_next_leaf(BTCursor *c, const uint8_t *pg) {
    BTree *t = c->tree;
    uint32_t next = leaf_next(pg);
    uint32_t guard = pager_page_count(t->pager);
    while (next != 0 && guard-- > 0) {
        uint8_t *np = pager_get(t->pager, next);
        if (!np) {
            c->valid = false;
            return BT_ERROR;
        }
        if (node_type(np) != NODE_LEAF) {
            c->valid = false;
            return corrupt(t, next);
        }
        if (node_ncells(np) > 0) {
            c->page = next;
            c->index = 0;
            c->offset = 0;
            c->valid = true;
            return BT_OK;
        }
        next = leaf_next(np);
    }
    c->valid = false;
    return BT_NOTFOUND;
}

BtResult btree_cursor_first(BTree *t, BTCursor *c) {
    pager_new_epoch(t->pager);
    c->tree = t;
    c->valid = false;
    uint32_t no = 0;
    uint8_t *pg = NULL;
    BtResult r = descend_edge(t, false, &no, &pg);
    if (r != BT_OK) {
        return r;
    }
    if (node_ncells(pg) > 0) {
        c->page = no;
        c->index = 0;
        c->offset = 0;
        c->valid = true;
        return BT_OK;
    }
    return cursor_enter_next_leaf(c, pg);
}

BtResult btree_cursor_seek(BTree *t, BTCursor *c, int64_t key) {
    pager_new_epoch(t->pager);
    c->tree = t;
    c->valid = false;
    uint32_t no = 0;
    uint8_t *pg = NULL;
    BtResult r = descend_to_leaf(t, key, &no, &pg);
    if (r != BT_OK) {
        return r;
    }
    uint16_t index = 0;
    bool found = false;
    size_t off = leaf_lower_bound(pg, key, &index, &found);
    if (index < node_ncells(pg)) {
        c->page = no;
        c->index = index;
        c->offset = (uint16_t)off;
        c->valid = true;
        return BT_OK;
    }
    return cursor_enter_next_leaf(c, pg);
}

BtResult btree_cursor_next(BTCursor *c) {
    if (!c->valid) {
        return BT_NOTFOUND;
    }
    BTree *t = c->tree;
    pager_new_epoch(t->pager);
    uint8_t *pg = pager_get(t->pager, c->page);
    if (!pg) {
        c->valid = false;
        return BT_ERROR;
    }
    if (c->offset + LEAF_CELL_OVERHEAD > node_used(pg)) {
        c->valid = false;
        pager_set_error(t->pager, "b-tree cursor is stale");
        return BT_ERROR;
    }
    size_t size = leaf_cell_size(pg + NODE_HEADER + c->offset);
    c->offset = (uint16_t)(c->offset + size);
    c->index++;
    if (c->index < node_ncells(pg)) {
        return BT_OK;
    }
    return cursor_enter_next_leaf(c, pg);
}

BtResult btree_cursor_get(BTCursor *c, int64_t *key, const uint8_t **payload, size_t *len) {
    if (!c->valid) {
        return BT_NOTFOUND;
    }
    BTree *t = c->tree;
    pager_new_epoch(t->pager);
    uint8_t *pg = pager_get(t->pager, c->page);
    if (!pg) {
        return BT_ERROR;
    }
    size_t used = node_used(pg);
    if (c->offset + LEAF_CELL_OVERHEAD > used) {
        pager_set_error(t->pager, "b-tree cursor is stale");
        return BT_ERROR;
    }
    const uint8_t *cell = pg + NODE_HEADER + c->offset;
    size_t plen = get_u16(cell + 8);
    if (c->offset + LEAF_CELL_OVERHEAD + plen > used) {
        pager_set_error(t->pager, "b-tree cursor is stale");
        return BT_ERROR;
    }
    if (key) {
        *key = get_i64(cell);
    }
    if (payload) {
        *payload = cell + LEAF_CELL_OVERHEAD;
    }
    if (len) {
        *len = plen;
    }
    return BT_OK;
}

BtResult btree_last_key(BTree *t, int64_t *key) {
    pager_new_epoch(t->pager);
    uint32_t no = 0;
    uint8_t *pg = NULL;
    BtResult r = descend_edge(t, true, &no, &pg);
    if (r != BT_OK) {
        return r;
    }
    uint16_t n = node_ncells(pg);
    if (n > 0) {
        const uint8_t *cells = pg + NODE_HEADER;
        size_t off = 0;
        for (uint16_t i = 0; i + 1 < n; i++) {
            off += leaf_cell_size(cells + off);
        }
        *key = get_i64(cells + off);
        return BT_OK;
    }
    BTCursor c;
    r = btree_cursor_first(t, &c);
    if (r != BT_OK) {
        return r;
    }
    int64_t last = 0;
    for (;;) {
        r = btree_cursor_get(&c, &last, NULL, NULL);
        if (r != BT_OK) {
            return r;
        }
        r = btree_cursor_next(&c);
        if (r == BT_NOTFOUND) {
            break;
        }
        if (r != BT_OK) {
            return r;
        }
    }
    *key = last;
    return BT_OK;
}
