#!/bin/sh

fail() {
    echo "FAIL: $1" >&2
    exit 1
}

assert_file_contains() {
    file="$1"
    pattern="$2"
    description="$3"
    grep -q "$pattern" "$file" || fail "$description"
}

# For short text fixtures only. Keep regex and large-file checks in grep.
assert_line_equals() {
    {
        IFS= read -r assert_line || fail "$3: missing line"
        assert_text_equals "$assert_line" "$2" "$3"
        if IFS= read -r assert_line || [ -n "$assert_line" ]; then
            fail "$3: unexpected extra output"
        fi
    } < "$1"
}

assert_diagnostic() {
    IFS= read -r assert_line < "$1" || fail "$3"
    case "$assert_line" in
        "$2:"*) ;;
        *) fail "$3: $assert_line" ;;
    esac
}

assert_text_equals() {
    actual="$1"
    expected="$2"
    description="$3"
    [ "$actual" = "$expected" ] || fail "$description: expected [$expected], got [$actual]"
}

assert_command_succeeds() {
    "$@" || fail "command failed: $*"
}

assert_files_equal() {
    left="$1"
    right="$2"
    description="$3"
    cmp -s "$left" "$right" || fail "$description"
}

note() {
    echo "==> $1"
}
