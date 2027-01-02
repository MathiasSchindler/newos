#!/bin/sh
set -eu

ROOT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")/../../../.." && pwd)
. "$ROOT_DIR/tests/phase1/lib/test_common.sh"

phase1_prepare_workdir "filesystem/du"
note "phase1 filesystem du"

mkdir -p "$WORK_DIR/links/a" "$WORK_DIR/links/b"
printf 'shared' > "$WORK_DIR/links/a/file"
ln "$WORK_DIR/links/a/file" "$WORK_DIR/links/b/other"
"$TEST_BIN_DIR/du" -abc "$WORK_DIR/links/a/file" "$WORK_DIR/links/b/other" > "$WORK_DIR/once"
printf '6\t%s\n6\ttotal\n' "$WORK_DIR/links/a/file" > "$WORK_DIR/once.expected"
assert_files_equal "$WORK_DIR/once.expected" "$WORK_DIR/once" "du counted the same hard link twice"
"$TEST_BIN_DIR/du" -bcl "$WORK_DIR/links/a/file" "$WORK_DIR/links/b/other" > "$WORK_DIR/twice"
assert_file_contains "$WORK_DIR/twice" '^12[[:space:]]total$' "du -l did not count both hard links"

if [ "$(uname -s)" = Linux ]; then
    dd if=/dev/zero of="$WORK_DIR/sparse" bs=1024 count=1 seek=8191 2>/dev/null
    blocks=$(stat -c %b "$WORK_DIR/sparse")
    set -- $("$TEST_BIN_DIR/du" -sk "$WORK_DIR/sparse")
    assert_text_equals "$1" "$(((blocks + 1) / 2))" "du -sk counted sparse holes"
    set -- $("$TEST_BIN_DIR/du" -sb "$WORK_DIR/sparse")
    assert_text_equals "$1" 8388608 "du -sb lost the apparent size"
    assert_text_equals "$("$TEST_BIN_DIR/stat" -c %b "$WORK_DIR/sparse")" "$blocks" "stat did not return allocated blocks"
fi

mkdir -p "$WORK_DIR/tree/sub"
printf '0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef' > "$WORK_DIR/tree/a.txt"
printf 'abcdef' > "$WORK_DIR/tree/sub/b.txt"
ln -sf a.txt "$WORK_DIR/tree/a.link"

"${TEST_BIN_DIR}/du" "$WORK_DIR/tree" > "$WORK_DIR/basic.out"
assert_file_contains "$WORK_DIR/basic.out" 'tree$' "du did not report the directory total"

du_h_out=$("${TEST_BIN_DIR}/du" -sh "$WORK_DIR/tree" | tr -d '\r')
printf '%s\n' "$du_h_out" > "$WORK_DIR/human.out"
assert_file_contains "$WORK_DIR/human.out" '^[0-9][0-9.]*[BKMGTP][[:space:]]' "du -h did not produce human-readable sizes"

"${TEST_BIN_DIR}/du" -a "$WORK_DIR/tree" > "$WORK_DIR/all.out"
assert_file_contains "$WORK_DIR/all.out" 'tree/a.txt$' "du -a did not include file entries"

"${TEST_BIN_DIR}/du" -d 0 "$WORK_DIR/tree" > "$WORK_DIR/depth.out"
if grep 'tree/a.txt$' "$WORK_DIR/depth.out" >/dev/null 2>&1; then
    fail "du -d 0 should suppress deeper child entries"
fi

"${TEST_BIN_DIR}/du" -ac "$WORK_DIR/tree" > "$WORK_DIR/total.out"
assert_file_contains "$WORK_DIR/total.out" '[[:space:]]total$' "du -c did not print a grand total"

set -- $("${TEST_BIN_DIR}/du" -sb "$WORK_DIR/tree/a.link" | tr -d '\r')
du_link_plain=$1
set -- $("${TEST_BIN_DIR}/du" -sLb "$WORK_DIR/tree/a.link" | tr -d '\r')
du_link_follow=$1
assert_text_equals "$du_link_follow" '64' "du -L -b should report the target file size"
if [ "$du_link_plain" -ge "$du_link_follow" ]; then
    fail "du without -L should measure the symlink itself rather than the target contents"
fi
