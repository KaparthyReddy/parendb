#ifndef PARENDB_LISP_BUILTINS_H
#define PARENDB_LISP_BUILTINS_H

#include "lisp/value.h"

void lisp_install_builtins(Lisp *L);
void lisp_write(Lisp *L, const char *s, size_t n);

#endif
