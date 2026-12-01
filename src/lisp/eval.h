#ifndef PARENDB_LISP_EVAL_H
#define PARENDB_LISP_EVAL_H

#include "lisp/value.h"

Value *lisp_eval(Lisp *L, Value *expr, Value *env);
Value *lisp_apply(Lisp *L, Value *fn, Value *args);
bool lisp_eval_string(Lisp *L, const char *src, Value **out);

#endif
