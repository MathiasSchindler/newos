#!/bin/sh
set -eu

. "$(dirname "$0")/common.inc"
phase1_setup shell
shell="$TEST_BIN_DIR/sh"
cd "$WORK_DIR"

"$shell" -c 'trap "echo wrong" EXIT; x=passed exec "$1" x > replaced; echo unreachable' sh "$TEST_BIN_DIR/printenv" > actual
assert_line_equals replaced passed "exec did not preserve assignments and redirections"
[ ! -s actual ] || fail "successful exec returned or ran an EXIT trap"
"$shell" -c 'exec >persistent; echo first; echo second'
printf 'first\nsecond\n' > expected
assert_files_equal expected persistent "exec without a command did not keep redirections"
rc=0
"$shell" -c 'exec ./missing-command; echo wrong' >actual 2>error || rc=$?
assert_exit_code "$rc" 127 "exec failure did not propagate the missing command status"
[ ! -s actual ] || fail "noninteractive shell continued after failed exec"
"$shell" -c 'exec "$1" hello | cat; echo after' sh "$TEST_BIN_DIR/echo" > actual
printf 'hello\nafter\n' > expected
assert_files_equal expected actual "exec in a pipeline replaced the parent"

cat > helpers.inc <<'EOF'
select_files() {
    for path in "$@"; do
        case "$path" in
            *.sh) name=${path#./}; echo "${name%.sh}" ;;
            skip|*.tmp) continue ;;
            *) return 7 ;;
        esac
    done
}
return 0
echo unreachable
EOF
cat > driver.sh <<'EOF'
#!/bin/sh
set -eu
. ./helpers.inc
items=$(select_files "./one two.sh" skip ./three.sh)
IFS='
'
n=0
for item in $items; do
    n=$((n + 1))
    echo "$n:$item"
done
if select_files bad; then
    exit 8
elif [ "$?" -eq 7 ]; then
    : "${result:=ok}"
else
    exit 9
fi
while [ "$n" -gt 0 ]; do
    n=$((n - 1))
    if [ "$n" = 0 ]; then break; fi
done
echo "${result:+pass}:$n:$1"
EOF
printf '1:one two\n2:three\npass:0:outer\n' > expected
"$shell" driver.sh outer > actual
assert_files_equal expected actual "shell source, return, conditions or loop state"

"$shell" -c 'set -- "a b" "" "c"; printf "<%s>\n" "$@"; set --; for x in "$@"; do exit 1; done' > actual
printf '<a b>\n<>\n<c>\n' > expected
assert_files_equal expected actual "quoted positional arguments"
PATH=/no-such-tool-directory "$shell" -c '
    command -v printf
    printf "%04d:" 7 > "$1"
    printf "%b" "a\000b" >> "$1"
    printf "%s\n" after
    printf "%d" bad 2>bad.err && exit 8
    printf "ok\n" >> "$1"
' test 'direct out' > actual
printf 'printf\nafter\n' > expected
assert_files_equal expected actual "builtin printf lookup, error status or descriptor restoration"
printf '0007:a\000bok\n' > expected
assert_files_equal expected 'direct out' "builtin printf lost binary data or appended to the wrong file"
"$shell" -c 'printf before > one > two; printf after >> one; echo tail >> two; printf "%s" visible' > actual
assert_text_equals "$(cat one)" after "multiple redirects changed the first target"
assert_text_equals "$(cat two)" beforetail "multiple redirects changed the final target"
assert_text_equals "$(cat actual)" visible "builtin redirect leaked to stdout"

"$shell" -c 'command -v pwd; command -v basename; command -v dirname; command -v cat; command -v cmp' > actual
printf 'pwd\nbasename\ndirname\ncat\ncmp\n' > expected
assert_files_equal expected actual "lightweight builtins were not registered"
"$shell" -c 'basename -s .c path/demo.c; dirname path/demo.c; cat <<EOF
hello
EOF
cmp -s one one && echo same
cat -n one' > actual
printf 'demo\npath\nhello\nsame\n     1\tafter' > expected
assert_files_equal expected actual "builtin path commands, heredoc or external cat fallback failed"

printf 'a\000b\nlast' > counts
printf 'mkdir\nwc\n1\n8\n      1 counts\n      8 -\n1\n2\n' > expected
"$shell" -c 'command -v mkdir wc
mkdir -p nested/dir nested/dir || exit 1
mkdir -- -leading || exit 1
wc -l < counts
wc -c < counts
wc -l counts
wc -c - < counts
printf "a\nb" | wc -l
wc -w < counts' > actual
assert_files_equal expected actual "mkdir/wc dispatch, binary counts, pipeline or external fallback failed"
[ -d nested/dir ] && [ -d ./-leading ] || fail "mkdir builtin did not create operands"
"$shell" -c 'mkdir nested/dir 2> mkdir.err; echo "$?"
wc -c nonexistent 2> wc.err; echo "$?"
wc -c < counts > bytes
wc -l < counts >> bytes
echo done' > actual
printf '1\n1\ndone\n' > expected
assert_files_equal expected actual "failed builtins leaked descriptors or lost exit status"
printf '8\n1\n' > expected
assert_files_equal expected bytes "wc builtin did not preserve redirected output"
assert_file_contains mkdir.err 'mkdir: cannot create nested/dir' "missing mkdir diagnostic"
assert_file_contains wc.err 'wc: cannot open nonexistent' "missing wc diagnostic"
"$shell" -c 'wc() { echo function; }; wc -c < counts; "$1" -c < counts' test "$TEST_BIN_DIR/wc" > actual
printf 'function\n8\n' > expected
assert_files_equal expected actual "function precedence or explicit wc path changed"

# Stand-ins fail if a simple command unexpectedly goes through exec.
mkdir only-builtins
ln -s "$shell" only-builtins/sh
ln -s "$TEST_BIN_DIR/false" only-builtins/wc
ln -s "$TEST_BIN_DIR/false" only-builtins/mkdir
PATH=/nonexistent ./only-builtins/sh -c '
    mkdir -p only-builtins/sub/dir || exit 1
    wc -c < counts || exit 1
    wc -w < counts || echo external-wc
    mkdir -v unused || echo external-mkdir
' > actual
printf '8\nexternal-wc\nexternal-mkdir\n' > expected
assert_files_equal expected actual "common forms must stay resident; other forms must use the executable"
"$shell" -c 'v=$(printf "%0512d" 0); cat <<EOF
$v
EOF' > actual
printf '%0512d\n' 0 > expected
assert_files_equal expected actual "long heredoc failed after switching to file storage"
printf '  a\\b  \nx:y:z\nnext\n' > input
"$shell" -c '{ IFS= read -r v; IFS=: read -r x y; printf "<%s><%s><%s>\n" "$v" "$x" "$y"; cat; } < input' > actual
printf '<  a\\b  ><x><y:z>\nnext\n' > expected
assert_files_equal expected actual "read lost literal bytes, split the last variable or read ahead"
"$shell" -c '(exit 7) & p=$!; wait -n -p done_pid; rc=$?; [ "$done_pid" = "$p" ] || exit 1
    echo "$rc"; wait -n; echo "$?"; true | false & wait -n; echo "$?"' > actual
printf '7\n127\n1\n' > expected
assert_files_equal expected actual "wait -n lost a saved PID, exit code or pipeline status"
"$shell" -c 'value=$1; echo "$value"; echo "$(echo "$value")"' test 'one | two > not-a-file $HOME' > actual
printf '%s\n' 'one | two > not-a-file $HOME' 'one | two > not-a-file $HOME' > expected
assert_files_equal expected actual "expanded data was reinterpreted as syntax"
[ ! -e not-a-file ] || fail "variable contents redirected output"

cat > redirect.sh <<'EOF'
set -e
value=expanded
cat <<'END' >out
$value
END
cat <<END >>out
$value
END
{ echo stdout; echo stderr >&2; } >both 2>&1
echo after
EOF
"$shell" redirect.sh > actual
printf '$value\nexpanded\n' > expected
assert_files_equal expected out "quoted and expanded here-documents"
printf 'stdout\nstderr\n' > expected
assert_files_equal expected both "group descriptor redirection"
assert_text_equals "$(cat actual)" after "descriptor restoration"

cat > jobs.sh <<'EOF'
set -eu
trap 'echo "cleanup:$?"' EXIT
x=parent
(x=child; echo "$x"; exit 13) >log 2>&1 &
pid=$!
rc=0
wait "$pid" || rc=$?
echo "$x:$rc"
exit 5
EOF
rc=0
"$shell" jobs.sh > actual || rc=$?
assert_exit_code "$rc" 5 "trap changed exit status"
assert_text_equals "$(cat log)" child "background subshell output"
printf 'parent:13\ncleanup:5\n' > expected
assert_files_equal expected actual "wait status, subshell scope or EXIT trap"
assert_text_equals "$("$shell" -c 'false && true & wait "$!"; echo $?')" 1 "background conditional list"
assert_text_equals "$("$shell" -c 'trap "echo caught" USR1; kill -USR1 "$$"; echo resumed')" \
    "$(printf 'caught\nresumed')" "deferred signal handling"
assert_text_equals "$("$shell" -c 'limit=$(ulimit -s); ulimit -s "$limit" && ulimit -s')" \
    "$("$shell" -c 'ulimit -s')" "stack limit round trip"

"$shell" -c 'set -e; false && echo wrong; ! false; false || echo ok; echo done' > actual
printf 'ok\ndone\n' > expected
assert_files_equal expected actual "errexit applied to a tested command"
for code in 'set -e; false; echo wrong' 'set -u; unset absent; echo "$absent"; echo wrong' \
            'echo $((1 / 0)); echo wrong' 'if true; then echo incomplete' 'echo "unterminated'; do
    rc=0
    "$shell" -c "$code" > actual 2> error || rc=$?
    [ "$rc" -gt 0 ] && [ "$rc" -lt 126 ] && [ ! -s actual ] || fail "invalid failure behavior: $code"
done

"$shell" -c 'x=$(printf "%05000d" 1); echo "$x"' > actual
assert_text_equals "$(wc -c <actual | tr -d ' ')" 5001 "long command substitution or echo truncated"
"$shell" -c 'x=local; x=child printenv x; echo "$x"; export x; printenv x' > actual
printf 'child\nlocal\nlocal\n' > expected
assert_files_equal expected actual "temporary assignment or export scope"
