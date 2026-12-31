#!/bin/sh
set -eu

. "$(dirname "$0")/common.inc"
phase1_setup printenv

value_out=$(FOO=bar "${TEST_BIN_DIR}/printenv" FOO | tr -d '\r\n')
assert_text_equals "$value_out" 'bar' "printenv NAME did not return the variable value"

name_out=$(FOO=bar "${TEST_BIN_DIR}/printenv" -n FOO | tr -d '\r\n')
assert_text_equals "$name_out" 'FOO' "printenv -n did not print only the variable name"

zero_out=$(FOO=bar "${TEST_BIN_DIR}/printenv" -0 FOO | tr '\0\r' '\n' | tr -d '\n')
assert_text_equals "$zero_out" 'bar' "printenv -0 did not use NUL-delimited output"

assert_command_succeeds env FOO=bar "${TEST_BIN_DIR}/printenv" -q FOO

missing_status=0
FOO=bar "${TEST_BIN_DIR}/printenv" DOES_NOT_EXIST >/dev/null 2>&1 || missing_status=$?
assert_exit_code "$missing_status" '1' "printenv should fail for a missing variable"

status=0
FOO=bar BAZ=quux "${TEST_BIN_DIR}/printenv" -n -0 FOO NO_SUCH_NEWOS_VARIABLE BAZ > "$WORK_DIR/names" || status=$?
assert_exit_code "$status" 1 "printenv must preserve missing-name status and flush found entries"
printf 'FOO\000BAZ\000' > "$WORK_DIR/expected"
assert_files_equal "$WORK_DIR/expected" "$WORK_DIR/names" "printenv lost ordering or NUL separators"
if FOO=bar "${TEST_BIN_DIR}/printenv" FOO < "$WORK_DIR/names" 1<&0 2>"$WORK_DIR/write.err"; then
    fail "printenv ignored a failed final write"
fi
assert_file_contains "$WORK_DIR/write.err" 'write error' "printenv did not report write failure"
