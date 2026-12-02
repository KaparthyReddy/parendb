#ifndef PARENDB_STORAGE_BTREE_H
#define PARENDB_STORAGE_BTREE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "storage/pager.h"

#define BT_MAX_PAYLOAD 1024u

typedef enum {
    BT_OK = 0,
    BT_NOTFOUND,
    BT_DUPLICATE,
    BT_TOO_LARGE,
    BT_ERROR
} BtResult;

typedef struct BTree {
    Pager *pager;
    uint32_t root;
} BTree;

typedef struct BTCursor {
    BTree *tree;
    uint32_t page;
    uint16_t index;
    uint16_t offset;
    bool valid;
} BTCursor;

bool btree_create(Pager *pager, uint32_t *root_out);
void btree_init(BTree *t, Pager *pager, uint32_t root);

BtResult btree_insert(BTree *t, int64_t key, const uint8_t *payload, size_t len);
BtResult btree_find(BTree *t, int64_t key, const uint8_t **payload, size_t *len);
BtResult btree_update(BTree *t, int64_t key, const uint8_t *payload, size_t len);
BtResult btree_delete(BTree *t, int64_t key);
BtResult btree_last_key(BTree *t, int64_t *key);

BtResult btree_cursor_first(BTree *t, BTCursor *c);
BtResult btree_cursor_seek(BTree *t, BTCursor *c, int64_t key);
BtResult btree_cursor_next(BTCursor *c);
BtResult btree_cursor_get(BTCursor *c, int64_t *key, const uint8_t **payload, size_t *len);

#endif
