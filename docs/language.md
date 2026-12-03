# Language reference

parendb speaks a small Lisp. Every statement, query and stored procedure is an S-expression.

## Data

| Type | Examples | Notes |
| --- | --- | --- |
| nil | `nil`, `()` | false and the empty list |
| t | `t` | the canonical true value |
| integer | `42`, `-7` | 64-bit, arithmetic wraps on overflow |
| real | `3.14`, `1e3`, `.5` | double precision |
| string | `"hi"` | escapes: `\n \t \r \\ \"` |
| symbol | `foo`, `+`, `expensive?` | case-sensitive |
| keyword | `:where` | symbols starting with `:` evaluate to themselves |
| list | `(1 2 3)` | built from cons cells; improper lists print as `(1 . 2)` |
| function | `#<lambda f>`, `#<builtin +>` | |

Everything except `nil` is true, including `0` and `""`. `'x` is shorthand for `(quote x)`. `;` starts a comment.

## Special forms

| Form | Meaning |
| --- | --- |
| `(quote x)` | return `x` unevaluated |
| `(if test then [else])` | conditional |
| `(cond (test expr...) ... (else expr...))` | multi-way conditional |
| `(define name expr)`, `(define (name params...) body...)` | define a global |
| `(defproc name (params...) body...)` | define a global function and store it in the database |
| `(set! name expr)` | assign a local or global variable |
| `(lambda (params...) body...)` | closure; `&rest xs` collects remaining arguments |
| `(let ((a 1) (b 2)) body...)`, `let*` | local bindings (`let*` binds sequentially) |
| `(begin expr...)` | evaluate in order, return the last |
| `(and ...)`, `(or ...)` | short-circuit logic |
| `(when test body...)`, `(unless test body...)` | one-armed conditionals |
| `(while test body...)` | loop; returns nil |

`if`, `cond`, `begin`, `and`, `or`, `when`, `unless`, `let` and function calls run in tail position without growing the stack.

## Functions

- **Arithmetic:** `+ - * / mod quotient abs min max floor ceil round int float sqrt`. `/` returns an integer when the division is exact, otherwise a real.
- **Comparison:** `= < > <= >=` accept two or more numbers or two or more strings. `=` on other types compares structure. Also `not`, `eq?`, `equal?`.
- **Predicates:** `null? pair? list? number? integer? real? string? symbol? function?`.
- **Lists:** `cons car cdr cadr list length append reverse nth map filter reduce for-each range apply member assoc sort`. `map` accepts several lists. `(sort list less?)` is stable. `(range n)`, `(range a b)`, `(range a b step)`. `(reduce f init list)`.
- **Strings:** `str` (concatenates the display form of any values), `string-length string-append substring upcase downcase string-contains string->number number->string`.
- **Output and control:** `display print newline error assert exit quit`. `(error "msg" x ...)` raises an error. `(assert expr "msg")` raises if `expr` is nil.

## Tables

```lisp
(create-table people (id int) (name text) (age int))
```

- Column types are `int`, `real` and `text`. At most 16 columns, names up to 32 characters.
- The first column is the integer primary key. Pass `nil` when inserting to assign the next free key.
- `nil` stores NULL in any other column. An int is accepted where a real is expected.
- Rows are Lisp lists in column order.

| Form | Result |
| --- | --- |
| `(insert table v1 v2 ...)` | the row's key |
| `(insert-all table rows)` | number of rows inserted, in one transaction |
| `(get table id)` | the row, or nil |
| `(select table options...)` | list of rows |
| `(count table [:where expr])` | number of matching rows |
| `(update table :set ((col expr) ...) [:where expr])` | number of rows changed |
| `(delete table [:where expr])` | number of rows removed |
| `(drop-table table)` | the table name |
| `(schema table)`, `(tables)`, `(procs)` | metadata as lists of symbols |

Table names are written unevaluated: `(select people ...)`, not `(select 'people ...)`.

### Query options

| Option | Applies to | Meaning |
| --- | --- | --- |
| `:cols (e1 e2 ...)` or `*` | select | expressions to return per row (default: all columns) |
| `:where expr` | select, count, update, delete | keep rows where `expr` is true |
| `:order expr` | select | sort key, all numbers or all strings; stable |
| `:desc t` | select | reverse the order |
| `:limit n`, `:offset n` | select | slice the result |
| `:id expr` | select | point lookup by primary key |
| `:set ((col expr) ...)` | update | new values, evaluated against the old row |

`where`, `cols`, `order` and `set` are ordinary Lisp expressions. Each column is bound as a variable while a row is processed, shadowing any outer variable with the same name. Local variables and functions are visible, so `(select people :where (> age n))` inside a function that has a parameter `n` works. Queries can call stored procedures and run nested read queries.

While a query expression runs, `define`, `set!`, `defproc` and every database write are rejected, so a query cannot change the data it is scanning.

## Transactions

- Every statement is its own transaction (autocommit).
- `(txn-begin)`, `(txn-commit)`, `(txn-rollback)` give explicit control. If a statement fails inside an explicit transaction, earlier changes in that transaction stay until you roll back.
- `(transaction thunk)` runs a function with no arguments. It commits if the function returns and rolls back everything if it raises an error.
- Transactions do not nest.

## Stored procedures

`(defproc name (params...) body...)` defines a function and saves its source in the database. Procedures are reloaded when the database is opened. Redefining a name replaces the stored source. A procedure defined inside a transaction that is rolled back stays defined for the current session but is not saved.

## Limits

- An encoded row and a stored procedure's source are each limited to about 1 KB.
- At most 16 columns per table, names up to 32 characters.
- Memory is reclaimed between top-level forms, so a very long single expression holds on to everything it allocates. Filtered scans are exempt.
- Recursion deeper than 5000 nested calls raises an error. Tail calls are not limited.
- `drop-table` removes the table from the catalog but does not reclaim its pages.
- There are no secondary indexes: queries scan the table unless they use `:id`.
- One process at a time should open a database file.
