#ifndef PARENDB_DB_BINDINGS_H
#define PARENDB_DB_BINDINGS_H

#include <stdbool.h>
#include <stddef.h>

#include "db/db.h"
#include "lisp/value.h"

bool db_install_bindings(Lisp *L, Database *db, char *err, size_t err_size);

#endif
