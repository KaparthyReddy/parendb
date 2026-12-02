#ifndef PARENDB_STORAGE_PAGER_H
#define PARENDB_STORAGE_PAGER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#if defined(__GNUC__)
#define PAGER_PRINTF(a, b) __attribute__((format(printf, a, b)))
#else
#define PAGER_PRINTF(a, b)
#endif

#define PAGE_SIZE 4096u
#define PAGER_DEFAULT_CACHE 512u

typedef struct Pager Pager;

Pager *pager_open(const char *path, size_t cache_pages, char *err, size_t err_size);
void pager_close(Pager *p);
void pager_abandon(Pager *p);

const char *pager_error(const Pager *p);
void pager_set_error(Pager *p, const char *fmt, ...) PAGER_PRINTF(2, 3);

uint32_t pager_page_count(const Pager *p);
bool pager_in_txn(const Pager *p);
void pager_new_epoch(Pager *p);

uint8_t *pager_get(Pager *p, uint32_t page_no);
uint8_t *pager_get_writable(Pager *p, uint32_t page_no);
uint32_t pager_alloc(Pager *p);

bool pager_begin(Pager *p);
bool pager_commit(Pager *p);
bool pager_rollback(Pager *p);

#endif
