#!/bin/sh
BIN=${BIN:-build/parendb}
CASES="$(dirname "$0")/cases"
fail=0

for script in "$CASES"/*.lisp; do
    name=$(basename "$script")
    expected=$(cat "${script%.lisp}.expected")
    actual=$("$BIN" "$script" 2>&1)
    if [ "$actual" = "$expected" ]; then
        echo "ok   $name"
    else
        echo "FAIL $name"
        echo "--- expected"
        echo "$expected"
        echo "--- actual"
        echo "$actual"
        fail=1
    fi
done

DB=$(mktemp /tmp/parendb-e2e-XXXXXX)
S1=$(mktemp /tmp/parendb-e2e-XXXXXX)
S2=$(mktemp /tmp/parendb-e2e-XXXXXX)

cat > "$S1" <<'EOF'
(create-table notes (id int) (body text))
(insert notes nil "first")
(insert notes nil "second")
(defproc shout (s) (upcase s))
EOF

cat > "$S2" <<'EOF'
(print (select notes :cols ((shout body))))
(print (count notes))
EOF

"$BIN" --db "$DB" "$S1" || fail=1
actual=$("$BIN" --db "$DB" "$S2" 2>&1)
expected='(("FIRST") ("SECOND"))
2'
if [ "$actual" = "$expected" ]; then
    echo "ok   persistence"
else
    echo "FAIL persistence"
    echo "--- expected"
    echo "$expected"
    echo "--- actual"
    echo "$actual"
    fail=1
fi

rm -f "$DB" "$DB-journal" "$S1" "$S2"
exit $fail
