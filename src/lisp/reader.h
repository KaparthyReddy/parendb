#ifndef PARENDB_LISP_READER_H
#define PARENDB_LISP_READER_H

#include "lisp/value.h"

typedef struct Reader {
    const char *src;
    size_t len;
    size_t pos;
} Reader;

void reader_init(Reader *r, const char *src, size_t len);
Value *reader_next(Lisp *L, Reader *r);
bool lisp_read_one(Lisp *L, const char *src, Value **out);

#endif
