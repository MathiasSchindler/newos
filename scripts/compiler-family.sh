#!/bin/sh
# Compare the driver banner rather than guessing from its filename.
set -eu
banner=$("$@" --version 2>/dev/null) || exit 1
case "$banner" in
    ncc*|*newos*ncc*) echo ncc ;;
    *clang*|*Clang*) echo clang ;;
    *GCC*|*gcc*|*"Free Software Foundation"*) echo gcc ;;
    *) echo other ;;
esac
