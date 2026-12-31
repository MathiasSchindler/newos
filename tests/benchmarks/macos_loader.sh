#!/bin/sh
set -eu
images=$1
cc=$2
linker=$3
sdk=$4
case "$images" in
    ''|0*|*[!0-9]*) echo "LOADER_IMAGES must be a positive integer" >&2; exit 2 ;;
esac
work=$(mktemp -d "${TMPDIR:-/tmp}/newos-loader.XXXXXXXX")
current=$work
cleanup() {
    rm -f "$current/project" "$current/system" "$current/copy" "$work/loader" "$work/entry.o"
    if [ "$current" != "$work" ]; then rmdir "$current"; fi
    rmdir "$work"
}
trap cleanup EXIT
link_project() {
    "$cc" -arch arm64 -Oz -ffreestanding -fno-builtin -fno-stack-protector -fno-unwind-tables \
        -DNEWOS_MACOS_NEWLINKER "$id" "-DPROBE_SERIAL=$1" -c tests/benchmarks/macos_entry.c -o "$work/entry.o"
    "$linker" --target=mach-o-arm64 --macho-compact --gc-sections -o "$current/project" "$work/entry.o"
}
"$cc" -arch arm64 -isysroot "$sdk" -std=c11 -O2 -Wall -Wextra -Werror tests/benchmarks/macos_loader.c -o "$work/loader"
echo 'image,kind,phase,run,suspended,parent_hz,child_hz,start_ns,spawn_return_ns,resume_ns,constructor_ns,entry_ns,waited_ns'
i=1
while [ "$i" -le "$images" ]; do
    id="-DPROBE_ID=\"$work-$i\""
    current="$work/$i"
    mkdir "$current"
    serial=$((2 * i))
    link_project "$serial"
    "$cc" -arch arm64 -isysroot "$sdk" -Oz "$id" "-DPROBE_SERIAL=$serial" tests/benchmarks/macos_entry.c -o "$current/system"
    if [ $((i % 2)) = 1 ]; then set -- project system; else set -- system project; fi
    for kind do
        "$work/loader" "$i" "$kind" linked "$current/$kind" "$serial"
        cp "$current/$kind" "$current/copy"
        cmp "$current/$kind" "$current/copy"
        "$work/loader" "$i" "$kind" copied "$current/copy" "$serial"
        rm "$current/copy"
    done
    link_project "$((serial+1))"
    "$work/loader" "$i" project relinked "$current/project" "$((serial+1))"
    rm "$current/project" "$current/system"
    rmdir "$current"
    current=$work
    i=$((i + 1))
done
