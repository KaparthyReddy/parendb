#ifndef PARENDB_DB_DB_H
#define PARENDB_DB_DB_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "storage/btree.h"
#include "storage/pager.h"
#include "storage/record.h"

#define DB_MAX_COLS 16
#define DB_MAX_NAME 32

typedef enum {
    COL_INT = 1,
    COL_REAL = 2,
    COL_TEXT = 3
} ColType;

typedef struct {
    const char *name;
    ColType type;
} ColumnSpec;

typedef struct {
    char *name;
    ColType type;
} Column;

typedef struct {
    char *name;
    Column *cols;
    size_t ncols;
    uint32_t root;
    int64_t catalog_key;
} Table;

typedef struct {
    char *name;
    char *source;
    int64_t catalog_key;
} Proc;

typedef struct Database {
    Pager *pager;
    BTree catalog;
    Table *tables;
    size_t ntables;
    Proc *procs;
    size_t nprocs;
    char error[256];
} Database;

Database *db_open(const char *path, size_t cache_pages, char *err, size_t err_size);
void db_close(Database *db);
const char *db_error(const Database *db);
const char *col_type_name(ColType type);

bool db_begin(Database *db);
bool db_commit(Database *db);
bool db_rollback(Database *db);
bool db_in_txn(const Database *db);

Table *db_find_table(Database *db, const char *name);
void db_table_tree(Database *db, const Table *t, BTree *out);
bool db_create_table(Database *db, const char *name, const ColumnSpec *specs, size_t ncols);
bool db_drop_table(Database *db, const char *name);

bool db_decode_row(Database *db, const Table *t, const uint8_t *payload, size_t len, RecValue *vals);
bool db_insert_row(Database *db, Table *t, RecValue *vals, size_t n, int64_t *id_out);
bool db_update_row(Database *db, Table *t, int64_t key, RecValue *vals, size_t n);
bool db_delete_row(Database *db, Table *t, int64_t key);

Proc *db_find_proc(Database *db, const char *name);
bool db_save_proc(Database *db, const char *name, const char *source);

#endif
