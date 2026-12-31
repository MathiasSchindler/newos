#!/bin/sh
set -eu

. "$(dirname "$0")/common.inc"

WORK_DIR=$(phase1_text_workdir base64)
tool="$TEST_BIN_DIR/base64"
note "phase1 text: base64"

check_vector() {
    printf '%s' "$1" > "$WORK_DIR/raw"
    printf '%s' "$2" > "$WORK_DIR/encoded"
    "$tool" --strict "$WORK_DIR/raw" > "$WORK_DIR/out"
    assert_files_equal "$WORK_DIR/encoded" "$WORK_DIR/out" "base64 strict encoding mismatch for '$1'"
    "$tool" -w 0 < "$WORK_DIR/raw" > "$WORK_DIR/out"
    assert_files_equal "$WORK_DIR/encoded" "$WORK_DIR/out" "base64 -w 0 mismatch for '$1'"
    "$tool" --decode --strict - < "$WORK_DIR/encoded" > "$WORK_DIR/out"
    assert_files_equal "$WORK_DIR/raw" "$WORK_DIR/out" "base64 strict decoding mismatch for '$2'"
}

check_vector '' ''
check_vector f Zg==
check_vector fo Zm8=
check_vector foo Zm9v
check_vector foob Zm9vYg==
check_vector fooba Zm9vYmE=
check_vector foobar Zm9vYmFy

printf '\373\377\000\377' > "$WORK_DIR/raw"
printf '+/8\nA/w\n==\n' > "$WORK_DIR/expected"
"$tool" -w3 "$WORK_DIR/raw" > "$WORK_DIR/wrapped"
assert_files_equal "$WORK_DIR/expected" "$WORK_DIR/wrapped" "base64 split-quartet wrapping mismatch"
"$tool" -d "$WORK_DIR/wrapped" > "$WORK_DIR/out"
assert_files_equal "$WORK_DIR/raw" "$WORK_DIR/out" "base64 wrapped binary round trip failed"

awk 'BEGIN { for (i = 0; i < 21846; ++i) printf "foo"; printf "f" }' > "$WORK_DIR/raw"
awk 'BEGIN {
    for (i = 1; i <= 21846; ++i) {
        printf "Zm9v"
        if (i % 19 == 0) printf "\n"
    }
    print "Zg=="
}' > "$WORK_DIR/expected"
"$tool" "$WORK_DIR/raw" > "$WORK_DIR/wrapped"
assert_files_equal "$WORK_DIR/expected" "$WORK_DIR/wrapped" "base64 lost wrap position or carry across buffers"
"$tool" -d "$WORK_DIR/wrapped" > "$WORK_DIR/out"
assert_files_equal "$WORK_DIR/raw" "$WORK_DIR/out" "base64 lost symbols across input buffers"

LC_ALL=C awk 'BEGIN { for (i = 0; i < 2048; ++i) printf "%c%c%c", 251, 255, 191 }' > "$WORK_DIR/raw"
awk 'BEGIN { for (i = 0; i < 2048; ++i) printf "+/+/" }' > "$WORK_DIR/expected"
"$tool" --strict "$WORK_DIR/raw" > "$WORK_DIR/encoded"
assert_files_equal "$WORK_DIR/expected" "$WORK_DIR/encoded" "base64 bulk encoding lost high bits"
"$tool" --strict -d "$WORK_DIR/encoded" > "$WORK_DIR/out"
assert_files_equal "$WORK_DIR/raw" "$WORK_DIR/out" "base64 bulk decoding lost + or /"

expect_failure() {
    if "$tool" "$@" > "$WORK_DIR/out" 2> "$WORK_DIR/err"; then
        fail "base64 $* unexpectedly succeeded"
    fi
    assert_file_contains "$WORK_DIR/err" '^base64:' "base64 $* failed without a diagnostic"
}

for invalid in 'Zg=' 'Zg===' 'Z=g=' 'Zg=A' 'Zg==Zm9v' 'Zm8=Zg==' '-_8=' 'A==='; do
    printf '%s' "$invalid" | expect_failure -d
done
printf 'Zm\000v' | expect_failure -d
awk 'BEGIN { for (i = 0; i < 16383; ++i) printf "AAAA"; printf "Zg==Zm9v" }' > "$WORK_DIR/invalid"
expect_failure -d "$WORK_DIR/invalid"
{
    printf 'Zm\200v'
    cat "$WORK_DIR/encoded"
} > "$WORK_DIR/invalid"
expect_failure --strict -d "$WORK_DIR/invalid"
printf '%075d!\n' 0 | expect_failure -d
printf '%076d\n' 0 | expect_failure --strict -d

printf 'f' > "$WORK_DIR/expected"
printf ' Z\th=\r=\n' | "$tool" -d > "$WORK_DIR/out"
assert_files_equal "$WORK_DIR/expected" "$WORK_DIR/out" "base64 lost whitespace or pad-bit compatibility"
printf 'Zg==\n' | expect_failure -d --strict
printf 'Z g==' | expect_failure --strict -d
printf 'Zh==' | expect_failure -d --strict
printf 'Zm9=' | expect_failure -d --strict
expect_failure --strict -w76 < /dev/null
expect_failure -w < /dev/null
expect_failure -w4097 < /dev/null
expect_failure -w 4097 < /dev/null
