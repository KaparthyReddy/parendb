# parendb

![ci](https://github.com/KaparthyReddy/parendb/actions/workflows/ci.yml/badge.svg)

An embedded, single-file database in C where the query language is Lisp. `where` clauses, computed columns and stored procedures are real Lisp expressions evaluated against live rows. No dependencies beyond a C11 compiler.

```lisp
(create-table people (id int) (name text) (age int))
(insert-all people '((1 "ann" 31) (2 "bob" 25) (3 "cy" 47)))

(define (older-than n)
  (select people :cols (name (* age 2)) :where (> age n) :order age :desc t))

(older-than 30)        ; (("cy" 94) ("ann" 62))
```

## Why

SQLite is the best way to learn how a database stores data, and a Lisp is the smallest language that can be both a query language and a programming language. Merging the two removes the usual split between SQL and application code: predicates can call your functions, rows are plain lists, and stored procedures are ordinary Lisp.

## Features

- **Storage engine:** 4 KB pages, LRU page cache, B+tree tables, rollback journal with crash recovery.
- **Transactions:** every statement is atomic, plus `txn-begin`, `txn-commit`, `txn-rollback` and a `transaction` form that rolls back on any error.
- **Lisp:** closures, tail calls, `let`, `&rest`, 60+ builtins, mark and sweep GC, readable errors.
- **Queries:** `select` (`:cols :where :order :desc :limit :offset :id`), `count`, `get`, `update`, `delete`, nested queries, lexical variables inside predicates.
- **Stored procedures:** `defproc` saves a function in the database and reloads it on open.
- **Tooling:** REPL, script runner, `-e` expressions, temporary or file databases.

## Quickstart

```bash
git clone https://github.com/KaparthyReddy/parendb.git
cd parendb
make
make test
make e2e
```

```bash
./build/parendb                         # REPL on a temporary database
./build/parendb --db shop.db            # REPL on a file
./build/parendb --db shop.db script.lisp
./build/parendb -e '(+ 1 2)'
```

Type `exit`, `(exit)` or press Ctrl-D to leave the REPL. Try the scripts in [`examples/`](examples/).

## A short tour

```lisp
(create-table users (id int) (name text) (age int))
(insert users nil "alice" 30)                       ; nil assigns the next key
(select users :where (> age 25))
(select users :cols (name (* age 2)) :order age :desc t :limit 5)
(update users :set ((age (+ age 1))) :where (= name "alice"))
(delete users :where (< age 18))

(defproc adult? (age) (>= age 18))                  ; stored in the database
(select users :cols (name) :where (adult? age))

(transaction (lambda ()
  (update acct :set ((bal (- bal 10))) :where (= id 1))
  (update acct :set ((bal (+ bal 10))) :where (= id 2))))
```

The full reference is in [docs/language.md](docs/language.md).

## How it works

```
src/lisp/      reader, printer, values and GC, evaluator, builtins
src/storage/   pager (cache + journal), B+tree, row encoding
src/db/        catalog and tables, Lisp bindings for the database forms
src/main.c     REPL, script runner and command line
tests/         unit tests per layer plus end-to-end scripts
```

Design choices (why a journal, why `where` clauses run in a pure mode, how scans stay in constant memory, why the root page never moves) are explained in [docs/design-decisions.md](docs/design-decisions.md).

## Testing

`make test` runs seven test binaries with about 900 checks: reader, evaluator, pager (including simulated crashes), B-tree, record encoding, database layer and Lisp bindings. `make e2e` runs scripts against the real binary, including a two-process persistence check. `make CC=clang test-asan` runs everything under AddressSanitizer and UndefinedBehaviorSanitizer. CI runs all three on GCC and Clang.

## Limitations

- One writer, one process per file.
- Rows and stored procedures are limited to about 1 KB, tables to 16 columns.
- No secondary indexes: queries scan the table unless they use `:id`.
- `drop-table` does not reclaim pages.
- Memory is collected between top-level forms, so very long single expressions hold on to what they allocate.

## License

MIT
