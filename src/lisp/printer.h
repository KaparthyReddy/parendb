#ifndef PARENDB_LISP_PRINTER_H
#define PARENDB_LISP_PRINTER_H

#include <stdio.h>

#include "lisp/value.h"

typedef struct StrBuf {
    char *data;
    size_t len;
    size_t cap;
} StrBuf;

void sb_init(StrBuf *sb);
void sb_free(StrBuf *sb);
void sb_append(StrBuf *sb, const char *s, size_t n);
void sb_puts(StrBuf *sb, const char *s);
void sb_putc(StrBuf *sb, char c);
void sb_printf(StrBuf *sb, const char *fmt, ...) LISP_PRINTF(2, 3);

void lisp_print_to(Lisp *L, Value *v, StrBuf *sb, bool readable);
char *lisp_to_string(Lisp *L, Value *v, bool readable);
void lisp_print(Lisp *L, Value *v, FILE *out, bool readable);

#endif
