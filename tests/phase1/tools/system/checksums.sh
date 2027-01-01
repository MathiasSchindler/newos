#!/bin/sh
set -eu

. "$(dirname "$0")/common.inc"
phase1_setup checksums

printf 'alpha\n' > "$WORK_DIR/sample.txt"

assert_command_succeeds "${TEST_BIN_DIR}/md5sum" "$WORK_DIR/sample.txt" > "$WORK_DIR/md5.out"
assert_file_contains "$WORK_DIR/md5.out" '^[0-9a-f]\{32\}  .*/sample.txt$' "md5sum did not print a 32-hex digest"
assert_command_succeeds "${TEST_BIN_DIR}/md5sum" -c "$WORK_DIR/md5.out" > "$WORK_DIR/md5_check.out"
assert_file_contains "$WORK_DIR/md5_check.out" 'OK$' "md5sum -c did not verify the checksum file"

assert_command_succeeds "${TEST_BIN_DIR}/sha1sum" "$WORK_DIR/sample.txt" > "$WORK_DIR/sha1.out"
assert_file_contains "$WORK_DIR/sha1.out" '^[0-9a-f]\{40\}  .*/sample.txt$' "sha1sum did not print a 40-hex digest"
assert_command_succeeds "${TEST_BIN_DIR}/sha1sum" -c "$WORK_DIR/sha1.out" > "$WORK_DIR/sha1_check.out"
assert_file_contains "$WORK_DIR/sha1_check.out" 'OK$' "sha1sum -c did not verify the checksum file"
assert_command_succeeds "${TEST_BIN_DIR}/sha1sum" -b "$WORK_DIR/sample.txt" > "$WORK_DIR/sha1_binary.out"
assert_file_contains "$WORK_DIR/sha1_binary.out" '^[0-9a-f]\{40\} \*.*/sample.txt$' "sha1sum -b did not print a binary marker"
assert_command_succeeds "${TEST_BIN_DIR}/sha1sum" -c "$WORK_DIR/sha1_binary.out" > "$WORK_DIR/sha1_binary_check.out"
assert_file_contains "$WORK_DIR/sha1_binary_check.out" 'OK$' "sha1sum -c did not verify a binary-mode checksum file"

assert_command_succeeds "${TEST_BIN_DIR}/sha256sum" "$WORK_DIR/sample.txt" > "$WORK_DIR/sha256.out"
assert_file_contains "$WORK_DIR/sha256.out" '^[0-9a-f]\{64\}  .*/sample.txt$' "sha256sum did not print a 64-hex digest"
assert_command_succeeds "${TEST_BIN_DIR}/sha256sum" -c "$WORK_DIR/sha256.out" > "$WORK_DIR/sha256_check.out"
assert_file_contains "$WORK_DIR/sha256_check.out" 'OK$' "sha256sum -c did not verify the checksum file"
printf '%056d' 0 | "$TEST_BIN_DIR/sha256sum" > "$WORK_DIR/padded.sha256"
assert_file_contains "$WORK_DIR/padded.sha256" '^bd03ac1428f0ea86f4b83a731ffc7967bb82866d8545322f888d2f6e857ffc18  -$' "SHA-256 two-block padding failed"
printf '%065537d' 0 | "$TEST_BIN_DIR/sha256sum" > "$WORK_DIR/blocks.sha256"
assert_file_contains "$WORK_DIR/blocks.sha256" '^59732891bebcc7c674d5a0e92e0a4e0408f21d9e6cceca1face03cc1ab1cb67a  -$' "SHA-256 full blocks plus tail failed"

assert_command_succeeds "${TEST_BIN_DIR}/sha512sum" "$WORK_DIR/sample.txt" > "$WORK_DIR/sha512.out"
assert_file_contains "$WORK_DIR/sha512.out" '^[0-9a-f]\{128\}  .*/sample.txt$' "sha512sum did not print a 128-hex digest"
assert_command_succeeds "${TEST_BIN_DIR}/sha512sum" -c "$WORK_DIR/sha512.out" > "$WORK_DIR/sha512_check.out"
assert_file_contains "$WORK_DIR/sha512_check.out" 'OK$' "sha512sum -c did not verify the checksum file"

printf '%056d' 0 | "$TEST_BIN_DIR/sha1sum" > "$WORK_DIR/padded.sha1"
assert_line_equals "$WORK_DIR/padded.sha1" '2a04b5125ba4030ef13232ecf1b72849f6ec9e97  -' "SHA-1 two-block padding failed"
printf '%0112d' 0 | "$TEST_BIN_DIR/sha512sum" > "$WORK_DIR/padded.sha512"
assert_line_equals "$WORK_DIR/padded.sha512" '92ceff8ce05164a1d75c984e53dc29e4cff9cfe5a51207f6ea03ac37b39bccacad3513f0673a237d233019f71913a4932821b63420e976022753d7179d3bc7c1  -' "SHA-512 two-block padding failed"
printf '%065537d' 0 > "$WORK_DIR/blocks"
"$TEST_BIN_DIR/sha1sum" < "$WORK_DIR/blocks" > "$WORK_DIR/blocks.sha1"
assert_line_equals "$WORK_DIR/blocks.sha1" '03c0ff6a0a98dbcd1a6bb8d689603336c5dd500c  -' "SHA-1 full blocks plus tail failed"
"$TEST_BIN_DIR/sha512sum" < "$WORK_DIR/blocks" > "$WORK_DIR/blocks.sha512"
assert_line_equals "$WORK_DIR/blocks.sha512" '6e7df2fcfb6ccf6018340a8646d2187ed93a090a5cc9b934c42d0d924ab187f4138a7e89136ccd40cea14651b4cd23fddb2cf43444aaa919c523e6c080318c6c  -' "SHA-512 full blocks plus tail failed"

mkdir -p "$WORK_DIR/multi"
printf 'multi-alpha\n' > "$WORK_DIR/multi/a.txt"
printf 'multi-beta\n' > "$WORK_DIR/multi/b.txt"
printf 'multi-gamma\n' > "$WORK_DIR/multi/c.txt"
for tool in md5sum sha1sum sha256sum sha512sum shasum; do
    assert_command_succeeds env NEWOS_HASH_WORKERS=1 "${TEST_BIN_DIR}/$tool" "$WORK_DIR/multi/a.txt" "$WORK_DIR/multi/b.txt" "$WORK_DIR/multi/c.txt" > "$WORK_DIR/$tool.multi.serial.out"
    assert_command_succeeds env NEWOS_HASH_WORKERS=4 "${TEST_BIN_DIR}/$tool" "$WORK_DIR/multi/a.txt" "$WORK_DIR/multi/b.txt" "$WORK_DIR/multi/c.txt" > "$WORK_DIR/$tool.multi.parallel.out"
    assert_files_equal "$WORK_DIR/$tool.multi.serial.out" "$WORK_DIR/$tool.multi.parallel.out" "$tool multi-worker output differed from width 1"
done

printf 'broken-manifest\n' > "$WORK_DIR/invalid_manifest.txt"
if "${TEST_BIN_DIR}/md5sum" -c "$WORK_DIR/invalid_manifest.txt" > "$WORK_DIR/invalid_check.out" 2> "$WORK_DIR/invalid_check.err"; then
    fail "md5sum accepted a malformed checksum list"
fi
assert_file_contains "$WORK_DIR/invalid_check.err" 'invalid checksum line' "md5sum did not reject the malformed checksum list cleanly"

shasum="$TEST_BIN_DIR/shasum"
assert_text_equals "$(printf abc | "$shasum")" 'a9993e364706816aba3e25717850c26c9cd0d89d  -' "default SHA-1"
assert_text_equals "$(printf abc | "$shasum" -a256 -b)" \
    'ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad *-' "binary SHA-256"
"$shasum" --algorithm=512 "$WORK_DIR/sample.txt" > "$WORK_DIR/shasum.out"
assert_files_equal "$WORK_DIR/shasum.out" "$WORK_DIR/sha512.out" "SHA-512 compatibility"
"$shasum" -a 256 --tag "$WORK_DIR/sample.txt" > "$WORK_DIR/tag"
assert_file_contains "$WORK_DIR/tag" '^SHA256 (.*sample.txt) = [0-9a-f]\{64\}$' "SHA-256 tag"
cat "$WORK_DIR/sha1_binary.out" "$WORK_DIR/tag" "$WORK_DIR/sha512.out" > "$WORK_DIR/mixed"
"$shasum" -c < "$WORK_DIR/mixed" > "$WORK_DIR/checked"
assert_text_equals "$(grep -c ': OK$' "$WORK_DIR/checked")" 3 "mixed checksums on stdin"
"$shasum" --quiet --check "$WORK_DIR/mixed" > "$WORK_DIR/checked"
[ ! -s "$WORK_DIR/checked" ] || fail "quiet verification produced output"
cat "$WORK_DIR/invalid_manifest.txt" "$WORK_DIR/mixed" > "$WORK_DIR/partial"
"$shasum" -cw "$WORK_DIR/partial" > "$WORK_DIR/checked" 2> "$WORK_DIR/warnings"
assert_file_contains "$WORK_DIR/warnings" 'invalid checksum line' "missing warning"
if "$shasum" -cs --strict "$WORK_DIR/partial"; then fail "accepted a malformed line with --strict"; fi
if "$shasum" -c </dev/null 2>/dev/null; then fail "accepted an empty manifest"; fi
if "$shasum" -a 42 </dev/null 2>/dev/null; then fail "accepted unsupported SHA variant"; fi
printf 'changed\n' > "$WORK_DIR/sample.txt"
if "$shasum" -cs "$WORK_DIR/mixed" > "$WORK_DIR/checked"; then fail "accepted a mismatched checksum"; fi
[ ! -s "$WORK_DIR/checked" ] || fail "status mode printed mismatches"
cd "$WORK_DIR"
printf xyz > ' leading space'
"$shasum" -a 512 ' leading space' > special
"$shasum" -cs special
case "$(uname -s)" in
    MINGW*|MSYS*|CYGWIN*) ;;
    *)
        path='back\slash
newline'
        printf xyz > "$path"
        printf xyz > '*star'
        "$shasum" "$path" '*star' > escaped
        assert_file_contains escaped '^\\[0-9a-f].*back\\\\slash\\nnewline$' "filename escaping"
        "$shasum" -cs escaped
        "$shasum" -z "$path" > zero
        "$shasum" -czs zero
        ;;
esac
