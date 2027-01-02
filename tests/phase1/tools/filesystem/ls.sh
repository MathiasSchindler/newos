#!/bin/sh
set -eu

ROOT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")/../../../.." && pwd)
. "$ROOT_DIR/tests/phase1/lib/test_common.sh"

phase1_prepare_workdir "filesystem/ls"
note "phase1 filesystem ls"

mkdir -p "$WORK_DIR/wide"
i=1000
while [ "$i" -lt 2030 ]; do
    name=file-$i
    : > "$WORK_DIR/wide/$name"
    printf '%s\n' "$name"
    i=$((i + 1))
done > "$WORK_DIR/wide.expected"
"$TEST_BIN_DIR/ls" -1 "$WORK_DIR/wide" > "$WORK_DIR/wide.out"
assert_files_equal "$WORK_DIR/wide.expected" "$WORK_DIR/wide.out" "ls lost or misordered names beyond 1024 entries"
"$TEST_BIN_DIR/ls" -ln "$WORK_DIR/wide" > "$WORK_DIR/metadata"
awk 'NR>1 {print $NF}' "$WORK_DIR/metadata" > "$WORK_DIR/names"
assert_files_equal "$WORK_DIR/wide.expected" "$WORK_DIR/names" "ls -ln truncated a wide directory"
if "$TEST_BIN_DIR/ls" -ln "$WORK_DIR/wide" < "$WORK_DIR/names" 1<&0 2> "$WORK_DIR/write.err"; then
    fail "ls -ln ignored an output failure"
fi
assert_file_contains "$WORK_DIR/write.err" 'write error' "ls did not diagnose failed metadata output"
mkdir "$WORK_DIR/wide/nested"
: > "$WORK_DIR/wide/nested/child"
"$TEST_BIN_DIR/ls" -R "$WORK_DIR/wide" > "$WORK_DIR/recursive"
assert_file_contains "$WORK_DIR/recursive" '^child$' "ls -R skipped children in a wide directory"

"$TEST_BIN_DIR/find" "$WORK_DIR/wide" -type f | LC_ALL=C sort > "$WORK_DIR/wide.paths"
"$TEST_BIN_DIR/rg" --files "$WORK_DIR/wide" > "$WORK_DIR/rg.paths"
LC_ALL=C sort "$WORK_DIR/rg.paths" > "$WORK_DIR/rg.sorted"
assert_files_equal "$WORK_DIR/wide.paths" "$WORK_DIR/rg.sorted" "rg --files missed entries in a wide directory"
"$TEST_BIN_DIR/sh" -c 'printf "%s\n" "$1"/file-*' sh "$WORK_DIR/wide" > "$WORK_DIR/glob"
sed 's|.*/||' "$WORK_DIR/glob" > "$WORK_DIR/glob.names"
assert_files_equal "$WORK_DIR/wide.expected" "$WORK_DIR/glob.names" "shell glob lost names in a wide directory"

mkdir -p "$WORK_DIR/sortdir" "$WORK_DIR/tree/subdir"
printf '1\n' > "$WORK_DIR/sortdir/small"
printf '123456\n' > "$WORK_DIR/sortdir/large"
printf 'nested\n' > "$WORK_DIR/tree/subdir/item.txt"
printf 'root\n' > "$WORK_DIR/tree/root.txt"
printf 'hidden\n' > "$WORK_DIR/tree/.hidden"
ln -sf root.txt "$WORK_DIR/tree/root.link"
assert_command_succeeds "${TEST_BIN_DIR}/touch" -t 200102030405.06 "$WORK_DIR/tree/root.txt"

"${TEST_BIN_DIR}/ls" -S "$WORK_DIR/sortdir" > "$WORK_DIR/size.out"
largest_entry=$(head -n 1 "$WORK_DIR/size.out" | tr -d '\r\n')
assert_text_equals "$largest_entry" 'large' "ls -S did not put the larger file first"

"${TEST_BIN_DIR}/ls" -R "$WORK_DIR/tree" > "$WORK_DIR/recursive.out"
assert_file_contains "$WORK_DIR/recursive.out" 'subdir:' "ls -R did not list the nested directory"

"${TEST_BIN_DIR}/ls" -1F "$WORK_DIR/tree" > "$WORK_DIR/classify.out"
assert_file_contains "$WORK_DIR/classify.out" '^subdir/$' "ls -F did not mark directories"
assert_file_contains "$WORK_DIR/classify.out" '^root\.link@$' "ls -F did not mark symlinks"

"${TEST_BIN_DIR}/ls" -A "$WORK_DIR/tree" > "$WORK_DIR/almost_all.out"
assert_file_contains "$WORK_DIR/almost_all.out" '^\.hidden$' "ls -A did not include hidden files"
if grep -qx '\.' "$WORK_DIR/almost_all.out" || grep -qx '\.\.' "$WORK_DIR/almost_all.out"; then
    fail "ls -A incorrectly included . or .."
fi

"${TEST_BIN_DIR}/ls" -p "$WORK_DIR/tree" > "$WORK_DIR/dirsuffix.out"
assert_file_contains "$WORK_DIR/dirsuffix.out" '^subdir/$' "ls -p did not append / to directories"

mkdir -p "$WORK_DIR/reverse"
printf 'a\n' > "$WORK_DIR/reverse/a"
printf 'b\n' > "$WORK_DIR/reverse/b"
printf 'c\n' > "$WORK_DIR/reverse/c"
mkdir -p "$WORK_DIR/reverse/dironly"
"${TEST_BIN_DIR}/ls" -r "$WORK_DIR/reverse" > "$WORK_DIR/reverse.out"
reverse_first=$(head -n 1 "$WORK_DIR/reverse.out" | tr -d '\r\n')
assert_text_equals "$reverse_first" 'dironly' "ls -r did not reverse the output order"

"${TEST_BIN_DIR}/ls" -isF "$WORK_DIR/tree" > "$WORK_DIR/inodes.out"
assert_file_contains "$WORK_DIR/inodes.out" '^[[:space:]]*[0-9][0-9]*[[:space:]][[:space:]]*[0-9][0-9]*[[:space:]][[:space:]]*root\.txt$' "ls -i/-s did not prefix inode and block counts"

"${TEST_BIN_DIR}/ls" -l "$WORK_DIR/tree" > "$WORK_DIR/long.out"
assert_file_contains "$WORK_DIR/long.out" '2001-02-03 [0-9][0-9]:[0-9][0-9] root\.txt$' "ls -l did not render a readable timestamp"
assert_file_contains "$WORK_DIR/long.out" '^l.* root\.link -> root\.txt$' "ls -l did not show the symlink target"

"${TEST_BIN_DIR}/ls" -ln "$WORK_DIR/tree/root.txt" > "$WORK_DIR/numeric.out"
assert_file_contains "$WORK_DIR/numeric.out" '^-[rwx-][rwx-][rwx-][rwx-][rwx-][rwx-][rwx-][rwx-][rwx-] [0-9][0-9]* [0-9][0-9]* [0-9][0-9]* ' "ls -ln did not show numeric uid/gid fields"

"${TEST_BIN_DIR}/ls" --color=always "$WORK_DIR/tree" > "$WORK_DIR/color.out"
if ! LC_ALL=C grep -q "$(printf '\033')\\[" "$WORK_DIR/color.out"; then
    fail "ls --color=always did not emit ANSI color sequences"
fi

NO_COLOR=1 "${TEST_BIN_DIR}/ls" --color=auto "$WORK_DIR/tree" > "$WORK_DIR/no_color.out"
if LC_ALL=C grep -q "$(printf '\033')\\[" "$WORK_DIR/no_color.out"; then
    fail "ls emitted ANSI color sequences even though NO_COLOR was set"
fi
