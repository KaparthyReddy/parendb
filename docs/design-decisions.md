# Design decisions

## Lisp core

- **Values are heap objects with a type tag.** Cons cells, strings, numbers, lambdas and builtins share one struct, chained into an allocation list. Symbols are interned in a hash table and never freed, and each symbol carries its global value.
- **Mark and sweep, but only between top-level forms.** Roots are the symbols' global values and an explicit root stack. A collection during evaluation would free temporaries held in C locals, so the REPL and script runner collect after each top-level form, when nothing else is alive. The trade-off is that one huge expression keeps its garbage.
- **Errors use `setjmp`/`longjmp`.** `lisp_throw` jumps to the innermost `lisp_run`, which restores the root stack, the recursion depth and the purity flag. C code that can raise errors therefore never needs manual unwinding, and builtins stay short.
- **Special forms live in one function, outside the evaluator's hot loop.** The evaluator loop keeps a small frame, and forms that tail-call return the next expression and environment instead of recursing. This gives constant stack for loops written as tail recursion.
- **Depth limit instead of crashes.** `lisp_eval` counts nesting and raises a Lisp error at 5000, well below the C stack limit, including under sanitizers.
- **Environments are association lists.** Lookup is linear in the number of bindings, which is fine for query-sized scopes and makes closures trivial.
- **Integers wrap on overflow.** Arithmetic is done in unsigned 64-bit and cast back, which is defined behaviour in C.
- **Reals print with the shortest representation that round-trips** (15, 16, then 17 digits), so printed values can be read back unchanged.

## Query evaluation

- **Database forms are fexprs.** A builtin flagged as an fexpr receives its arguments unevaluated plus the caller's environment. That is what lets `:where (> age 25)` see the table's columns and the caller's local variables at the same time, and lets table names be plain symbols.
- **A row becomes a scope.** For each row the columns are decoded into Lisp values and consed onto the caller's environment. No page pointer is held while user code runs, so a predicate may run nested queries.
- **Pure mode and rewinding.** Query expressions run with a purity flag that rejects `define`, `set!`, `defproc` and database writes. With no mutation possible, nothing older can point at objects created while a row was evaluated, so a non-matching row's allocations are freed immediately by rewinding the allocation list to a checkpoint. A 2000-row scan keeps memory flat. `count` rewinds matching rows too.
- **Updates and deletes run in two phases.** The scan collects primary keys, then a second pass changes rows, so the B-tree is never modified under a live cursor.
- **Ordering collects pairs and sorts with a stable merge sort.** Keys must be all numbers or all strings, checked before sorting, so the comparator cannot fail halfway.

## Storage engine

- **Fixed 4 KB pages with a hash-indexed cache.** Eviction is least-recently-used, and pages touched by the current operation are pinned through an epoch counter. Every B-tree operation starts a new epoch, so pointers it returns stay valid until the next operation.
- **Rollback journal.** Before a page that existed at the start of a transaction is first modified, its original image is appended to a journal file. The journal is synced before any database page is written. Commit flushes dirty pages, syncs the database and deletes the journal. Rollback replays the journal and truncates the file back to its original size. A journal found when the database opens is replayed, which undoes a transaction interrupted by a crash.
- **B+tree with 64-bit keys and byte payloads.** Leaves are packed byte arrays split by size and linked for scans. Internal nodes hold fixed-size cells. Payloads are capped at 1 KB, which guarantees that either half of a split leaf fits in a page.
- **The root page never moves.** When the root splits, its contents are copied to a new page and the root becomes an internal node. Tables and the catalog can therefore record a root page number permanently.
- **Deletes do not rebalance.** Leaves may become sparse or empty, and cursors skip empty leaves. This keeps the code small at the cost of space reuse.
- **Rows are tagged values** (null, int, real, text) with explicit lengths. Decoding is strict: truncated or oversized records are rejected.
- **The catalog is itself a B-tree** stored from page 2, with page 1 holding a magic number, a version and the catalog root. It stores tables, column definitions and procedure source. After any rollback the in-memory catalog is reloaded from disk, so it never disagrees with the file.

## Testing

- Reader, evaluator and builtins are covered by table-style tests, including error messages, tail calls, the depth limit, garbage collection and rewinding.
- The pager has crash-recovery tests that abandon a database mid-transaction without cleanup and verify the journal restores the previous state. Tests with tiny caches force eviction.
- The B-tree tests insert ascending, descending and pseudo-random keys, with fixed and variable payload sizes, then delete, update, seek, roll back and reopen.
- Binding tests cover every query option, lexical scope, nested queries, transactions and atomicity of failing statements, purity, persistence of procedures, and memory use of scans.
- End-to-end scripts run the real binary, including a two-process persistence check.
- CI builds with GCC and Clang and runs the unit tests under AddressSanitizer and UndefinedBehaviorSanitizer.

## Known limitations

- Single writer, no concurrent access to one file.
- No checksums, and the directory is not synced after the journal is deleted.
- No secondary indexes, joins are written as nested queries, and there is no query planner.
- Dropped tables leak their pages.
- Rows and stored procedures are capped at about 1 KB.
