#!/usr/bin/env bash
set -u
# Manifest sorting determines object order and which section becomes an ICF master.
export LC_ALL=C
WORK=${WORK:-build/freestanding-linux-newlinker}
OBJROOT="$WORK/.obj"
LOGROOT="$WORK/.logs"
REPORT="$WORK/report.txt"
LINKER=${LINKER:-build/host-linux-x86_64/linker}
LINKER_FLAGS_DEFAULT=(--separate-code --gc-sections --icf=safe --call-graph-order)
LINKER_REPORTS=${LINKER_REPORTS:-0}
if [[ -z "${NEWLINKER_CC:-}" ]]; then
  if command -v clang >/dev/null 2>&1; then
    NEWLINKER_CC=clang
  elif command -v gcc >/dev/null 2>&1; then
    NEWLINKER_CC=gcc
  else
    NEWLINKER_CC=cc
  fi
fi
NEWLINKER_FAMILY=$(sh scripts/compiler-family.sh "$NEWLINKER_CC") || {
  echo "Cannot identify compiler: $NEWLINKER_CC" >&2
  exit 1
}
NEWLINKER_IS_NCC=0
if [[ "$NEWLINKER_FAMILY" == ncc ]]; then
  NEWLINKER_TARGET_FLAGS=(--target linux-x86_64)
  NEWLINKER_NO_ADDRSIG_FLAGS=()
  NEWLINKER_IS_GCC=0
  NEWLINKER_IS_NCC=1
elif [[ "$NEWLINKER_FAMILY" == clang ]]; then
  NEWLINKER_TARGET_FLAGS=(-target x86_64-unknown-linux-elf)
  NEWLINKER_NO_ADDRSIG_FLAGS=(-fno-addrsig)
  NEWLINKER_IS_GCC=0
else
  NEWLINKER_TARGET_FLAGS=(-m64)
  NEWLINKER_NO_ADDRSIG_FLAGS=()
  NEWLINKER_IS_GCC=1
fi
if [[ -n "${LINKER_FLAGS:-}" ]]; then
  read -r -a LINKER_FLAGS_ARRAY <<< "$LINKER_FLAGS"
else
  LINKER_FLAGS_ARRAY=("${LINKER_FLAGS_DEFAULT[@]}")
fi
if [[ "${NEWLINKER_STATIC_PIE:-1}" == 1 && " ${LINKER_FLAGS_ARRAY[*]} " != *" --static-pie "* ]]; then
  LINKER_FLAGS_ARRAY+=(--static-pie)
fi
NEWLINKER_SIZE_CFLAGS_ARRAY=()
if [[ "$NEWLINKER_IS_NCC" != "1" ]]; then
  FLAG_CHECK_DIR="$WORK/.checks"
  mkdir -p "$FLAG_CHECK_DIR"
  for _flag in -fcf-protection=none -falign-functions=1 -falign-jumps=1 -falign-loops=1 -falign-labels=1 -fomit-frame-pointer -fno-ident; do
    if printf 'int x;\n' | "$NEWLINKER_CC" "${NEWLINKER_TARGET_FLAGS[@]}" "$_flag" -x c - -c -o "$FLAG_CHECK_DIR/newos-newlinker-size-flag-check.o" >/dev/null 2>&1; then
      NEWLINKER_SIZE_CFLAGS_ARRAY+=("$_flag")
    fi
    rm -f "$FLAG_CHECK_DIR/newos-newlinker-size-flag-check.o"
  done
  rmdir "$FLAG_CHECK_DIR" 2>/dev/null || true
fi
if [[ -z "${NEWLINKER_EXTRA_CFLAGS+x}" ]]; then
  if [[ "$NEWLINKER_IS_NCC" == "1" ]]; then
    NEWLINKER_EXTRA_CFLAGS=""
  else
    NEWLINKER_EXTRA_CFLAGS="-fmerge-all-constants ${NEWLINKER_SIZE_CFLAGS_ARRAY[*]}"
  fi
fi
if [[ -n "${NEWLINKER_EXTRA_CFLAGS:-}" ]]; then
  read -r -a NEWLINKER_EXTRA_CFLAGS_ARRAY <<< "$NEWLINKER_EXTRA_CFLAGS"
else
  NEWLINKER_EXTRA_CFLAGS_ARRAY=()
fi
NEWLINKER_LTO=${NEWLINKER_LTO:-0}
NEWLINKER_PROFILE=${NEWLINKER_PROFILE:-0}
if [[ "$NEWLINKER_LTO" != "1" ]]; then
  for _f in "${NEWLINKER_EXTRA_CFLAGS_ARRAY[@]}"; do
    if [[ "$_f" == "-flto" || "$_f" == -flto=* ]]; then NEWLINKER_LTO=1; break; fi
  done
fi
if [[ "$NEWLINKER_LTO" == "1" && "$NEWLINKER_IS_GCC" == "1" ]]; then
  LINKER_FLAGS_ARRAY+=("--lto-cc=$NEWLINKER_CC")
fi

rm -rf "$WORK"
mkdir -p "$OBJROOT" "$LOGROOT"
if [[ "$LINKER_REPORTS" == "1" ]]; then
  MAPROOT="$WORK/.maps"
  mkdir -p "$MAPROOT"
else
  MAPROOT=""
fi
if [[ -z "${NEWLINKER_LINK_JOBS:-}" ]]; then
  if [[ -n "${PARALLEL_JOBS:-}" ]]; then
    NEWLINKER_LINK_JOBS="$PARALLEL_JOBS"
  elif command -v nproc >/dev/null 2>&1; then
    NEWLINKER_LINK_JOBS=$(nproc)
  else
    NEWLINKER_LINK_JOBS=$(getconf _NPROCESSORS_ONLN 2>/dev/null || printf '1')
  fi
fi
if ! [[ "$NEWLINKER_LINK_JOBS" =~ ^[0-9]+$ ]] || (( NEWLINKER_LINK_JOBS < 1 )); then
  NEWLINKER_LINK_JOBS=1
fi
if [[ -z "${NEWLINKER_COMPILE_JOBS:-}" ]]; then
  if [[ -n "${PARALLEL_JOBS:-}" ]]; then
    NEWLINKER_COMPILE_JOBS="$PARALLEL_JOBS"
  elif command -v nproc >/dev/null 2>&1; then
    NEWLINKER_COMPILE_JOBS=$(nproc)
  else
    NEWLINKER_COMPILE_JOBS=$(getconf _NPROCESSORS_ONLN 2>/dev/null || printf '1')
  fi
fi
if ! [[ "$NEWLINKER_COMPILE_JOBS" =~ ^[0-9]+$ ]] || (( NEWLINKER_COMPILE_JOBS < 1 )); then
  NEWLINKER_COMPILE_JOBS=1
fi
NEWLINKER_NCC_BATCH=${NEWLINKER_NCC_BATCH:-auto}
NEWLINKER_NCC_BATCH_SHARDS=${NEWLINKER_NCC_BATCH_SHARDS:-auto}
if [[ "$NEWLINKER_NCC_BATCH_SHARDS" == "auto" ]]; then
  NEWLINKER_NCC_BATCH_SHARDS="$NEWLINKER_COMPILE_JOBS"
fi
if ! [[ "$NEWLINKER_NCC_BATCH_SHARDS" =~ ^[0-9]+$ ]] || (( NEWLINKER_NCC_BATCH_SHARDS < 1 )); then
  NEWLINKER_NCC_BATCH_SHARDS=1
fi
NEWLINKER_LINK_BATCH=${NEWLINKER_LINK_BATCH:-0}
NEWLINKER_LINK_BATCH_SHARDS=${NEWLINKER_LINK_BATCH_SHARDS:-auto}
if [[ "$NEWLINKER_LINK_BATCH_SHARDS" == "auto" ]]; then
  NEWLINKER_LINK_BATCH_SHARDS="$NEWLINKER_LINK_JOBS"
fi
if ! [[ "$NEWLINKER_LINK_BATCH_SHARDS" =~ ^[0-9]+$ ]] || (( NEWLINKER_LINK_BATCH_SHARDS < 1 )); then
  NEWLINKER_LINK_BATCH_SHARDS=1
fi
NEWLINKER_OBJECT_CACHE=${NEWLINKER_OBJECT_CACHE:-0}
NEWLINKER_OBJECT_CACHE_DIR=${NEWLINKER_OBJECT_CACHE_DIR:-build/.newlinker-object-cache}
NEWLINKER_OBJECT_CACHE_ENABLED=0
NEWLINKER_OBJECT_CACHE_SIGNATURE=""

if [[ ! -x "$LINKER" ]]; then
  echo "LINKER_MISSING $LINKER" | tee "$REPORT"
  exit 1
fi

TOOLS=${TOOLS:-$(awk '/^TOOLS[[:space:]]*:=/{sub(/^[^:]*:=/,""); print; exit}' Makefile)}
mapfile -t SHARED_SOURCES < <(grep -oE '"src/shared/(runtime/[^"]+|compression/[^"]+|math/[^"]+|xml/[^"]+|tool_[^"]+|archive_util|object_util|archive_zip|simple_config|server_log)\.c"' src/compiler/source_manifest.h | tr -d '"' | sort -u)
mapfile -t PLATFORM_SOURCES < <(grep -oE '"src/platform/linux/[^"]+\.c"' src/compiler/source_manifest.h | tr -d '"' | sort -u)
mapfile -t COMPILER_SOURCES < <(grep -oE '"src/compiler/[^"]+\.c"' src/compiler/source_manifest.h | tr -d '"' | sort -u)
mapfile -t IMAGE_SOURCES < <(grep -oE '"src/shared/(image/[^"]+|crypto/(sha256|p256))\.c"' src/compiler/source_manifest.h | tr -d '"' | sort -u)
mapfile -t PDF_SOURCES < <(grep -oE '"src/shared/pdf(_writer)?\.c"' src/compiler/source_manifest.h | tr -d '"' | sort -u)
mapfile -t PGP_SOURCES < <(grep -oE '"src/shared/(pgp|crypto/(aes|aes_gcm|sha1|sha256|sha512|hmac_sha2|hkdf_sha256|crypto_util|curve25519|ed25519|rsa)|compression/zlib)\.c"' src/compiler/source_manifest.h | tr -d '"' | sort -u)
mapfile -t CRYPTO_SOURCES < <(grep -oE '"src/shared/crypto/[^"]+\.c"' src/compiler/source_manifest.h | tr -d '"' | sort -u)
mapfile -t TLS_SOURCES < <(grep -oE '"src/shared/tls/[^"]+\.c"' src/compiler/source_manifest.h | tr -d '"' | sort -u)
mapfile -t USB_SOURCES < <(grep -oE '"src/shared/usb_descriptor\.c"' src/compiler/source_manifest.h | tr -d '"' | sort -u)
mapfile -t SSH_TRANSPORT_SOURCES < <(grep -oE '"src/shared/ssh/ssh_(core|client_io)\.c"' src/compiler/source_manifest.h | tr -d '"' | sort -u)
mapfile -t SSH_CLIENT_SOURCES < <(grep -oE '"src/shared/ssh/ssh_(core|known_hosts|client[^"]*)\.c"' src/compiler/source_manifest.h | tr -d '"' | sort -u)
MEMORY_SOURCE=src/shared/runtime/memory.c
STRING_SOURCE=src/shared/runtime/string.c
REUSE_SOURCES=()
for src in "${SHARED_SOURCES[@]}" "${PLATFORM_SOURCES[@]}" src/arch/x86_64/linux/syscall_stubs.S; do
  [[ "$src" == "$MEMORY_SOURCE" || "$src" == "$STRING_SOURCE" ]] || REUSE_SOURCES+=("$src")
done
SSH_CRYPTO_SOURCES=("${CRYPTO_SOURCES[@]}" src/shared/crypto/curve25519.c src/shared/crypto/ed25519.c src/shared/crypto/chacha20_poly1305.c src/shared/crypto/ssh_kdf.c)
HASH_SOURCES=(src/shared/hash_util.c src/shared/crypto/md5.c src/shared/crypto/sha1.c src/shared/crypto/sha256.c src/shared/crypto/sha512.c)
TLS_PLATFORM_SOURCE=src/platform/linux/tls.c
USB_PLATFORM_SOURCE=src/platform/linux/usb.c
TUI_SOURCE=src/shared/tui.c
CRT_SRC=src/arch/x86_64/linux/crt0.S
if [[ "$NEWLINKER_IS_NCC" == "1" ]]; then
  CFLAGS=("${NEWLINKER_TARGET_FLAGS[@]}" -std=c11 -Wall -Wextra -Wpedantic -O2 -ffreestanding -ffunction-sections -fdata-sections "${NEWLINKER_EXTRA_CFLAGS_ARRAY[@]}" -DNEWOS_HAVE_PTHREAD=0 -Isrc/shared -Isrc/compiler -Isrc/platform/posix -Isrc/platform/linux -Isrc/platform/common -Isrc/arch/x86_64/linux)
  ASMFLAGS=(-m64 -DNEWOS_DISABLE_STACK_GUARD_INIT=1 -ffreestanding -fno-builtin -fno-stack-protector -fno-unwind-tables -fno-asynchronous-unwind-tables -ffunction-sections -fdata-sections -fno-pic -fno-pie -Isrc/shared -Isrc/compiler -Isrc/platform/posix -Isrc/platform/linux -Isrc/platform/common -Isrc/arch/x86_64/linux)
else
  CFLAGS=("${NEWLINKER_TARGET_FLAGS[@]}" -std=c11 -Wall -Wextra -Wpedantic -Oz -ffreestanding -fno-builtin -fno-stack-protector -fno-unwind-tables -fno-asynchronous-unwind-tables -ffunction-sections -fdata-sections -fno-pic -fno-pie "${NEWLINKER_NO_ADDRSIG_FLAGS[@]}" "${NEWLINKER_EXTRA_CFLAGS_ARRAY[@]}" -DNEWOS_HAVE_PTHREAD=0 -Isrc/shared -Isrc/compiler -Isrc/platform/posix -Isrc/platform/linux -Isrc/platform/common -Isrc/arch/x86_64/linux)
  ASMFLAGS=("${NEWLINKER_TARGET_FLAGS[@]}" -DNEWOS_DISABLE_STACK_GUARD_INIT=1 -ffreestanding -fno-builtin -fno-stack-protector -fno-unwind-tables -fno-asynchronous-unwind-tables -ffunction-sections -fdata-sections -fno-pic -fno-pie "${NEWLINKER_NO_ADDRSIG_FLAGS[@]}" -Isrc/shared -Isrc/compiler -Isrc/platform/posix -Isrc/platform/linux -Isrc/platform/common -Isrc/arch/x86_64/linux)
fi
if [[ "$NEWLINKER_IS_NCC" != 1 && " ${LINKER_FLAGS_ARRAY[*]} " == *" --static-pie "* ]]; then
  CFLAGS+=(-fPIE -fvisibility=hidden)
  # Clang otherwise synthesizes switch tables containing absolute pointers.
  if [[ "$NEWLINKER_IS_GCC" != 1 ]]; then CFLAGS+=(-fno-jump-tables); fi
fi
if [[ "$NEWLINKER_PROFILE" == "1" || "$NEWLINKER_PROFILE" == "yes" || "$NEWLINKER_PROFILE" == "true" ]]; then
  CFLAGS+=(-finstrument-functions -fno-omit-frame-pointer -fno-inline)
fi
if [[ "$NEWLINKER_LTO" == "1" && "$NEWLINKER_IS_GCC" == "1" ]]; then
  _has_flto=0
  for _f in "${CFLAGS[@]}"; do
    if [[ "$_f" == "-flto" || "$_f" == -flto=* ]]; then _has_flto=1; break; fi
  done
  if [[ $_has_flto -eq 0 ]]; then CFLAGS+=(-flto); fi
fi

object_cache_requested() {
  [[ "$NEWLINKER_OBJECT_CACHE" == "1" || "$NEWLINKER_OBJECT_CACHE" == "yes" || "$NEWLINKER_OBJECT_CACHE" == "true" || "$NEWLINKER_OBJECT_CACHE" == "auto" ]]
}
object_cache_prepare() {
  [[ "$NEWLINKER_LTO" != "1" ]] || return 0
  object_cache_requested || return 0
  command -v sha256sum >/dev/null 2>&1 || return 0
  command -v sort >/dev/null 2>&1 || return 0
  command -v xargs >/dev/null 2>&1 || return 0
  mkdir -p "$NEWLINKER_OBJECT_CACHE_DIR"
  NEWLINKER_OBJECT_CACHE_SIGNATURE=$(
    {
      printf 'compiler\t'
      sha256sum "$NEWLINKER_CC" 2>/dev/null || printf '%s\n' "$NEWLINKER_CC"
      printf 'assembler\t%s\n' "${NEWLINKER_AS:-cc}"
      printf 'cflags\t%s\n' "${CFLAGS[*]}"
      printf 'asmflags\t%s\n' "${ASMFLAGS[*]}"
      find src -type f \( -name '*.c' -o -name '*.h' -o -name '*.S' -o -name '*.s' \) -print0 | sort -z | xargs -0 sha256sum
    } | sha256sum | awk '{print $1}'
  )
  if [[ -n "$NEWLINKER_OBJECT_CACHE_SIGNATURE" ]]; then
    NEWLINKER_OBJECT_CACHE_ENABLED=1
  fi
}
object_cache_key() {
  local src="$1" variant="${2:-}" mode="$3"
  printf '%s\t%s\t%s\t%s\n' "$NEWLINKER_OBJECT_CACHE_SIGNATURE" "$mode" "$variant" "$src" | sha256sum | awk '{print $1}'
}
object_cache_restore() {
  local src="$1" variant="${2:-}" obj="$3" mode="$4" key cached
  [[ "$NEWLINKER_OBJECT_CACHE_ENABLED" == "1" ]] || return 1
  key=$(object_cache_key "$src" "$variant" "$mode")
  cached="$NEWLINKER_OBJECT_CACHE_DIR/$key.o"
  [[ -s "$cached" ]] || return 1
  mkdir -p "$(dirname "$obj")"
  cp -p "$cached" "$obj"
}
object_cache_store() {
  local src="$1" variant="${2:-}" obj="$3" mode="$4" key cached tmp
  [[ "$NEWLINKER_OBJECT_CACHE_ENABLED" == "1" && -s "$obj" ]] || return 0
  key=$(object_cache_key "$src" "$variant" "$mode")
  cached="$NEWLINKER_OBJECT_CACHE_DIR/$key.o"
  [[ -s "$cached" ]] && return 0
  tmp="$cached.$$"
  cp -p "$obj" "$tmp" && mv "$tmp" "$cached"
}
object_cache_prepare

declare -A SOURCE_TO_OBJ=() COMPILE_ERRORS=()
COMPILE_QUEUE=()
first_line() { local f="$1"; grep -m1 -E 'error:|undefined reference|multiple definition|unsupported|relocation|failed|cannot|No such file|not found|too many input files|undefined symbol|exceeds' "$f" || sed -n '1p' "$f"; }
tool_stem() {
  local -n out=$2
  if [[ "$1" == "[" ]]; then out=lbracket; return; fi
  out="${1//\//_}"
  out="${out//[/lb}"
  out="${out//]/rb}"
}
variant_for_tool_source() {
  local tool="$1" src="$2"
  local -n selected=$3
  selected=""
  # These tools mostly scan arguments. echo also inlines the escape scanner.
  if [[ "$NEWLINKER_IS_NCC" != 1 && ( "$src" == "$MEMORY_SOURCE" || "$src" == "$STRING_SOURCE" || "$src" == src/tools/echo.c ) ]]; then
    case "$tool" in
      basename|clear|dirname|echo|env|groups|hostname|id|kill|ln|mkdir|mktemp|\
      printenv|printf|pwd|readlink|realpath|rmdir|sleep|sync|touch|truncate|uname|whoami|yes)
        selected=compact; return 0 ;;
    esac
  fi
  if [[ "$src" == "$MEMORY_SOURCE" ]]; then
    if tool_needs_allocator_lock "$tool"; then selected=alloc-lock; else selected=alloc-none; fi
    return 0
  fi
  if [[ "$src" == "src/compiler/linker.c" || "$src" == "src/compiler/linker_"*.c ]]; then
    if [[ "$tool" == "linker" ]]; then selected=linker-report; fi
    if [[ "$tool" == "ncc" ]]; then selected=linker-core; fi
  fi
  return 0
}
tool_needs_allocator_lock() {
  case "$1" in
    zip|unzip|bzip2|bunzip2|expack|pgpmsg|sort|grep) return 0 ;;
    *) return 1 ;;
  esac
}
compile_direct() {
  local src="$1" variant="${2:-}" obj="$3" key log rc cflags asmflags
  key="$variant|$src"
  log="$LOGROOT/compile-${obj##*/}.log"
  cflags=("${CFLAGS[@]}"); asmflags=("${ASMFLAGS[@]}")
  case "$variant" in
    alloc-lock) cflags+=(-DNEWOS_RUNTIME_ALLOC_LOCK=1) ;;
    compact) cflags+=(-DNEWOS_MEMORY_DISABLE_SSE2 -DNEWOS_STRING_DISABLE_SSE2) ;;
    linker-core) cflags+=(-DCOMPILER_LINKER_ENABLE_REPORTING=0); asmflags+=(-DCOMPILER_LINKER_ENABLE_REPORTING=0) ;;
    linker-report) cflags+=(-DCOMPILER_LINKER_ENABLE_REPORTING=1); asmflags+=(-DCOMPILER_LINKER_ENABLE_REPORTING=1) ;;
  esac
  if [[ "$src" == *.S || "$src" == *.s ]]; then
    if object_cache_restore "$src" "$variant" "$obj" asm; then
      printf 'ok\t%s\t%s\n' "$key" "$obj"
      return 0
    fi
    if [[ "$NEWLINKER_IS_NCC" == "1" ]]; then
      "${NEWLINKER_AS:-cc}" "${asmflags[@]}" -c "$src" -o "$obj" >"$log" 2>&1
    else
      "$NEWLINKER_CC" "${asmflags[@]}" -c "$src" -o "$obj" >"$log" 2>&1
    fi
  else
    if object_cache_restore "$src" "$variant" "$obj" c; then
      printf 'ok\t%s\t%s\n' "$key" "$obj"
      return 0
    fi
    "$NEWLINKER_CC" "${cflags[@]}" -c "$src" -o "$obj" >"$log" 2>&1
  fi
  rc=$?
  if [[ $rc -ne 0 ]]; then printf 'fail\t%s\t%s|%s\n' "$key" "$src" "$(first_line "$log")"; return 0; fi
  if [[ "$src" == *.S || "$src" == *.s ]]; then object_cache_store "$src" "$variant" "$obj" asm; else object_cache_store "$src" "$variant" "$obj" c; fi
  printf 'ok\t%s\t%s\n' "$key" "$obj"
  return 0
}
compile_manifest_direct() {
  local variant="$1" manifest="$2" result="$3" log="$4" rc cflags key src obj
  cflags=("${CFLAGS[@]}")
  case "$variant" in
    alloc-lock) cflags+=(-DNEWOS_RUNTIME_ALLOC_LOCK=1) ;;
    linker-core) cflags+=(-DCOMPILER_LINKER_ENABLE_REPORTING=0) ;;
    linker-report) cflags+=(-DCOMPILER_LINKER_ENABLE_REPORTING=1) ;;
  esac
  "$NEWLINKER_CC" "${cflags[@]}" -c --compile-manifest "$manifest" >"$log" 2>&1
  rc=$?
  # ncc stops at the first error. Isolate it without failing unrelated tools
  # in the shard, but keep a manifest-only failure fatal.
  if [[ $rc -ne 0 ]]; then
    echo "Compile batch failed ($log): $(first_line "$log")" >&2
    while IFS=$'\t' read -r src obj; do
      compile_direct "$src" "$variant" "$obj"
    done < "$manifest" > "$result"
    if grep -q '^fail' "$result"; then return 0; fi
  fi
  : > "$result"
  while IFS=$'\t' read -r src obj; do
    [[ -n "$src" && -n "$obj" ]] || continue
    key="$variant|$src"
    if [[ $rc -ne 0 ]]; then
      printf 'fail\t%s\t%s|batch failed: %s\n' "$key" "$manifest" "$log" >> "$result"
    else
      object_cache_store "$src" "$variant" "$obj" c
      printf 'ok\t%s\t%s\n' "$key" "$obj" >> "$result"
    fi
  done < "$manifest"
  return 0
}
use_ncc_manifest_batch() {
  local src="$1"
  [[ "$NEWLINKER_IS_NCC" == "1" && "$src" == *.c ]] || return 1
  [[ "$NEWLINKER_NCC_BATCH" == "1" || "$NEWLINKER_NCC_BATCH" == "yes" || "$NEWLINKER_NCC_BATCH" == "true" || ( "$NEWLINKER_NCC_BATCH" == "auto" && "$NEWLINKER_COMPILE_JOBS" == "1" ) ]]
}
# Record each source/variant once, but retain each tool's original link order.
queue_sources() {
  local tool="$1"
  local -n sources_ref=$2
  local -n objs_ref=$3
  local src variant key name

  for src in "${sources_ref[@]}"; do
    [[ -f "$src" ]] || continue
    variant_for_tool_source "$tool" "$src" variant
    key="$variant|$src"
    if [[ -z "${SOURCE_TO_OBJ[$key]:-}" ]]; then
      name="${src//\//__}"
      name="${name//[/lb}"
      name="${name//]/rb}"
      SOURCE_TO_OBJ[$key]="$OBJROOT/${variant:+${variant}__}$name.o"
      COMPILE_QUEUE+=("$key")
    fi
    objs_ref+=("${SOURCE_TO_OBJ[$key]}")
  done
}

compile_queued() {
  local resultroot="$WORK/.compile-results/$1"
  local -a pending_results=() manifests=()
  local -A shard_counts=() manifest_variants=()
  local active=0
  local src variant group key obj result kind result_key value manifest log shard
  mkdir -p "$resultroot" || return 1
  for key in "${COMPILE_QUEUE[@]}"; do
    variant=${key%%|*}
    src=${key#*|}
    obj=${SOURCE_TO_OBJ[$key]}
    if use_ncc_manifest_batch "$src"; then
      if object_cache_restore "$src" "$variant" "$obj" c; then continue; fi
      group=${variant:-default}
      shard=${shard_counts[$group]:-0}
      shard_counts[$group]=$(((shard + 1) % NEWLINKER_NCC_BATCH_SHARDS))
      manifest="$resultroot/$group-$shard.manifest"
      if [[ ! -e "$manifest" ]]; then
        manifests+=("$manifest")
        manifest_variants[$manifest]=$variant
      fi
      printf '%s\t%s\n' "$src" "$obj" >> "$manifest" || return 1
      continue
    fi
    result="$resultroot/${obj##*/}.tsv"
    compile_direct "$src" "$variant" "$obj" > "$result" &
    pending_results+=("$result")
    active=$((active+1))
    if (( active >= NEWLINKER_COMPILE_JOBS )); then
      wait -n || true
      active=$((active-1))
    fi
  done

  for manifest in "${manifests[@]}"; do
    log="$LOGROOT/compile-$1-${manifest##*/}.log"
    result="$manifest.tsv"
    compile_manifest_direct "${manifest_variants[$manifest]}" "$manifest" "$result" "$log" &
    pending_results+=("$result")
    active=$((active+1))
    if (( active >= NEWLINKER_COMPILE_JOBS )); then
      wait -n || true
      active=$((active-1))
    fi
  done

  while (( active > 0 )); do
    wait -n || true
    active=$((active-1))
  done

  for result in "${pending_results[@]}"; do
    if [[ ! -s "$result" ]]; then
      echo "missing compile result: $result" >&2
      return 1
    fi
    while IFS=$'\t' read -r kind result_key value; do
      if [[ "$kind" != ok ]]; then
        COMPILE_ERRORS[${SOURCE_TO_OBJ[$result_key]}]="$value"
      fi
    done < "$result"
  done
  for key in "${COMPILE_QUEUE[@]}"; do
    obj=${SOURCE_TO_OBJ[$key]}
    if [[ ! -s "$obj" && -z "${COMPILE_ERRORS[$obj]:-}" ]]; then
      COMPILE_ERRORS[$obj]="missing object: $obj"
    fi
  done
  COMPILE_QUEUE=()
}
append_unique_source() {
  local -n arr=$1
  local src="$2"
  local existing
  [[ -f "$src" ]] || return 0
  for existing in "${arr[@]}"; do [[ "$existing" == "$src" ]] && return 0; done
  arr+=("$src")
}
source_in_list() {
  local src="$1"
  shift
  local existing
  for existing in "$@"; do [[ "$existing" == "$src" ]] && return 0; done
  return 1
}
append_nonreusable_source() {
  local arr_name="$1"
  local src="$2"
  source_in_list "$src" "${REUSE_SOURCES[@]}" && return 0
  append_unique_source "$arr_name" "$src"
}
append_dir_sources() {
  local -n arr=$1
  local dir="$2"
  local src existing found
  [[ -d "$dir" ]] || return 0
  while IFS= read -r src; do
    found=0
    for existing in "${arr[@]}"; do
      if [[ "$existing" == "$src" ]]; then
        found=1
        break
      fi
    done
    if [[ $found -eq 0 ]]; then
      arr+=("$src")
    fi
  done < <(find "$dir" -maxdepth 1 -name '*.c' -print | sort)
}

REUSE_OBJS=()
CRT_SOURCES=("$CRT_SRC")
CRT_OBJS=()
queue_sources "" CRT_SOURCES CRT_OBJS
queue_sources "" REUSE_SOURCES REUSE_OBJS
compile_queued runtime || exit 1
CRT_OBJ=${CRT_OBJS[0]}
{
  echo "newlinker freestanding build: $WORK"
  echo "compiler: $NEWLINKER_CC"
  if [[ "$NEWLINKER_IS_NCC" == "1" ]]; then echo "ncc mode: 1"; fi
  echo "linker: $LINKER"
  echo "linker flags: ${LINKER_FLAGS_ARRAY[*]}"
  echo "extra cflags: ${NEWLINKER_EXTRA_CFLAGS_ARRAY[*]:-none}"
  echo "profile: $NEWLINKER_PROFILE"
  echo "compile jobs: $NEWLINKER_COMPILE_JOBS"
  echo "ncc batch: $NEWLINKER_NCC_BATCH"
  echo "ncc batch shards: $NEWLINKER_NCC_BATCH_SHARDS"
  echo "link jobs: $NEWLINKER_LINK_JOBS"
  echo "link batch: $NEWLINKER_LINK_BATCH"
  echo "link batch shards: $NEWLINKER_LINK_BATCH_SHARDS"
  echo "object cache: $NEWLINKER_OBJECT_CACHE"
  echo "object cache enabled: $NEWLINKER_OBJECT_CACHE_ENABLED"
  echo "tools from Makefile: $(wc -w <<<"$TOOLS")"
  echo "reusable sources attempted: ${#REUSE_SOURCES[@]} plus crt0"
} | tee "$REPORT"
if (( ${#COMPILE_ERRORS[@]} > 0 )); then
  echo "STOPPED: reusable compile failures: ${#COMPILE_ERRORS[@]}" | tee -a "$REPORT"
  printf '%s\n' "${COMPILE_ERRORS[@]}" | sed -n '1,20p' | tee -a "$REPORT"
  exit 1
fi

compile_fail=0; link_fail=0; success=0
FAILFILE="$WORK/failures.tsv"; : > "$FAILFILE"
SUCCESSFILE="$WORK/successes.tsv"; : > "$SUCCESSFILE"
TOOL_OBJROOT="$WORK/.tool-objects"; mkdir -p "$TOOL_OBJROOT"
TOOL_SRCROOT="$WORK/.tool-sources"; mkdir -p "$TOOL_SRCROOT"
LINK_RESULTROOT="$WORK/.link-results"; mkdir -p "$LINK_RESULTROOT"
TOOL_QUEUE=()
PENDING_TOOLS=()
ncc_lto_link_enabled() {
  [[ "$NEWLINKER_IS_NCC" == "1" && "$NEWLINKER_LTO" == "1" && "$LINKER_REPORTS" != "1" ]]
}
link_batch_enabled() {
  ! ncc_lto_link_enabled || return 1
  [[ "$LINKER_REPORTS" != "1" ]] || return 1
  [[ "$NEWLINKER_LINK_BATCH" == "1" || "$NEWLINKER_LINK_BATCH" == "yes" || "$NEWLINKER_LINK_BATCH" == "true" || "$NEWLINKER_LINK_BATCH" == "auto" ]]
}
append_ncc_linker_flags() {
  local -n args_ref=$1
  local flag

  for flag in "${LINKER_FLAGS_ARRAY[@]}"; do
    args_ref+=("-Wl,$flag")
  done
}
link_one_tool_lto() {
  local tool="$1" sourcefile="$2" result="$3" stem outbin llog rc bytes
  local tool_sources=()
  local args=()

  mapfile -t tool_sources < "$sourcefile"
  tool_stem "$tool" stem
  outbin="$WORK/$tool"
  llog="$LOGROOT/link-lto-$stem.log"

  args=("$NEWLINKER_CC" "${CFLAGS[@]}")
  case "$tool" in
    ncc) args+=(-DCOMPILER_LINKER_ENABLE_REPORTING=0) ;;
    linker) args+=(-DCOMPILER_LINKER_ENABLE_REPORTING=1) ;;
  esac
  if tool_needs_allocator_lock "$tool"; then args+=(-DNEWOS_RUNTIME_ALLOC_LOCK=1); fi
  args+=(-nostdlib -static -flto)
  append_ncc_linker_flags args
  args+=(-o "$outbin" "$CRT_OBJ")
  args+=("${tool_sources[@]}")
  args+=("${REUSE_OBJS[@]}")

  "${args[@]}" >"$llog" 2>&1
  rc=$?
  if [[ $rc -ne 0 ]]; then
    printf 'link\t%s\t%s\n' "$tool" "$(first_line "$llog")" > "$result"
  else
    if [[ -f "$outbin" ]]; then
      bytes=$(wc -c < "$outbin")
    else
      bytes=0
    fi
    printf 'success\t%s\t%s\n' "$tool" "$bytes" > "$result"
  fi
  return 0
}
link_one_tool() {
  local tool="$1" objfile="$2" result="$3" stem outbin llog map_path rc bytes
  local tool_objs=()

  mapfile -t tool_objs < "$objfile"
  tool_stem "$tool" stem
  outbin="$WORK/$tool"
  llog="$LOGROOT/link-$stem.log"
  if [[ "$LINKER_REPORTS" == "1" ]]; then
    map_path="$MAPROOT/$stem.map"
    "$LINKER" "${LINKER_FLAGS_ARRAY[@]}" --stats --map "$map_path" -m x86_64-linux -o "$outbin" "$CRT_OBJ" "${tool_objs[@]}" "${REUSE_OBJS[@]}" >"$llog" 2>&1
  else
    "$LINKER" "${LINKER_FLAGS_ARRAY[@]}" -m x86_64-linux -o "$outbin" "$CRT_OBJ" "${tool_objs[@]}" "${REUSE_OBJS[@]}" >"$llog" 2>&1
  fi
  rc=$?
  if [[ $rc -ne 0 ]]; then
    printf 'link\t%s\t%s\n' "$tool" "$(first_line "$llog")" > "$result"
  else
    if [[ -f "$outbin" ]]; then
      bytes=$(wc -c < "$outbin")
    else
      bytes=0
    fi
    printf 'success\t%s\t%s\n' "$tool" "$bytes" > "$result"
  fi
  return 0
}
for tool in $TOOLS; do
  tool_sources=()
  if [[ -f "src/tools/$tool.c" ]]; then append_unique_source tool_sources "src/tools/$tool.c"
  elif [[ "$tool" == "ping6" && -f src/tools/ping.c ]]; then append_unique_source tool_sources src/tools/ping.c
  elif [[ "$tool" == "rg" && -f src/tools/ripgrep.c ]]; then append_unique_source tool_sources src/tools/ripgrep.c
  elif [[ "$tool" == "[" && -f 'src/tools/[.c' ]]; then append_unique_source tool_sources "src/tools/[.c"
  elif [[ "$tool" == "[" && -f src/tools/test.c ]]; then append_unique_source tool_sources src/tools/test.c
  else compile_fail=$((compile_fail+1)); printf 'compile\t%s\t%s\n' "$tool" "missing main source" >> "$FAILFILE"; continue
  fi
  append_unique_source tool_sources "$MEMORY_SOURCE"
  append_unique_source tool_sources "$STRING_SOURCE"
  case "$tool" in
    sql)
      ;;
    expack)
      append_unique_source tool_sources src/shared/crypto/sha256.c
      ;;
    readelf)
      append_unique_source tool_sources src/shared/crypto/sha256.c
      ;;
    ncc)
      for src in "${COMPILER_SOURCES[@]}"; do append_unique_source tool_sources "$src"; done
      append_unique_source tool_sources src/shared/crypto/sha256.c
      ;;
    linker)
      for src in src/compiler/linker.c src/compiler/linker_util.c src/compiler/linker_elf.c \
                 src/compiler/linker_object.c src/compiler/linker_symbols.c src/compiler/linker_gc.c \
                 src/compiler/linker_merge.c src/compiler/linker_icf.c src/compiler/linker_reloc.c \
                 src/compiler/linker_layout.c src/compiler/linker_report.c src/compiler/linker_lto.c \
                 src/compiler/linker_macho.c src/compiler/linker_pe.c src/shared/crypto/sha256.c; do
        append_unique_source tool_sources "$src"
      done
      ;;
    md5sum|sha1sum|sha256sum|sha512sum|shasum)
      for src in "${HASH_SOURCES[@]}"; do append_unique_source tool_sources "$src"; done
      ;;
    imginfo|imgcheck|imgmeta|c2pa)
      for src in "${IMAGE_SOURCES[@]}"; do append_unique_source tool_sources "$src"; done
      ;;
    pdfinfo|pdfjoin|pdfsplit|pdfinfoedit|pdfextract|pdfgrep|pdfcheck)
      for src in "${PDF_SOURCES[@]}"; do append_unique_source tool_sources "$src"; done
      ;;
    git)
      for src in "${TLS_SOURCES[@]}"; do append_unique_source tool_sources "$src"; done
      for src in "${SSH_CLIENT_SOURCES[@]}"; do append_unique_source tool_sources "$src"; done
      for src in "${SSH_CRYPTO_SOURCES[@]}"; do append_unique_source tool_sources "$src"; done
      append_unique_source tool_sources "$TLS_PLATFORM_SOURCE"
      ;;
    pgpkey|pgpmsg)
      for src in "${PGP_SOURCES[@]}"; do append_nonreusable_source tool_sources "$src"; done
      ;;
    pgpquery)
      for src in "${PGP_SOURCES[@]}"; do append_nonreusable_source tool_sources "$src"; done
      for src in "${TLS_SOURCES[@]}"; do append_unique_source tool_sources "$src"; done
      for src in "${CRYPTO_SOURCES[@]}"; do append_unique_source tool_sources "$src"; done
      append_unique_source tool_sources "$TLS_PLATFORM_SOURCE"
      ;;
    wget|wtf|portscan)
      for src in "${TLS_SOURCES[@]}"; do append_unique_source tool_sources "$src"; done
      for src in "${CRYPTO_SOURCES[@]}"; do append_unique_source tool_sources "$src"; done
      append_unique_source tool_sources "$TLS_PLATFORM_SOURCE"
      ;;
    mail)
      append_dir_sources tool_sources src/tools/mail
      append_unique_source tool_sources "$TUI_SOURCE"
      for src in "${TLS_SOURCES[@]}"; do append_unique_source tool_sources "$src"; done
      for src in "${CRYPTO_SOURCES[@]}"; do append_unique_source tool_sources "$src"; done
      append_unique_source tool_sources "$TLS_PLATFORM_SOURCE"
      ;;
    editor)
      append_dir_sources tool_sources src/tools/editor
      append_unique_source tool_sources "$TUI_SOURCE"
      ;;
    less)
      append_unique_source tool_sources "$TUI_SOURCE"
      ;;
    lsusb)
      for src in "${USB_SOURCES[@]}"; do append_unique_source tool_sources "$src"; done
      append_unique_source tool_sources "$USB_PLATFORM_SOURCE"
      ;;
    ssh)
      for src in "${SSH_CLIENT_SOURCES[@]}"; do append_unique_source tool_sources "$src"; done
      for src in "${SSH_CRYPTO_SOURCES[@]}"; do append_unique_source tool_sources "$src"; done
      ;;
    sshd)
      append_dir_sources tool_sources src/tools/sshd
      for src in "${SSH_TRANSPORT_SOURCES[@]}"; do append_unique_source tool_sources "$src"; done
      for src in "${SSH_CRYPTO_SOURCES[@]}"; do append_unique_source tool_sources "$src"; done
      ;;
    *)
      append_dir_sources tool_sources "src/tools/$tool"
      ;;
  esac
  if [[ "$NEWLINKER_PROFILE" == "1" || "$NEWLINKER_PROFILE" == "yes" || "$NEWLINKER_PROFILE" == "true" ]]; then
    append_unique_source tool_sources src/platform/linux/profiler_runtime.c
  fi
  tool_stem "$tool" stem
  if ncc_lto_link_enabled; then
    printf '%s\n' "${tool_sources[@]}" > "$TOOL_SRCROOT/$stem.list"
    TOOL_QUEUE+=("$tool")
    continue
  fi
  tool_objs=()
  queue_sources "$tool" tool_sources tool_objs
  objfile="$TOOL_OBJROOT/$stem.list"
  printf '%s\n' "${tool_objs[@]}" > "$objfile" || exit 1
  if link_batch_enabled || [[ "$LINKER_REPORTS" == "1" ]]; then
    full_objfile="$TOOL_OBJROOT/$stem.full.list"
    {
      printf '%s\n' "$CRT_OBJ"
      printf '%s\n' "${tool_objs[@]}"
      printf '%s\n' "${REUSE_OBJS[@]}"
    } > "$full_objfile" || exit 1
  fi
  PENDING_TOOLS+=("$tool")
done

compile_queued tools || exit 1
for tool in "${PENDING_TOOLS[@]}"; do
  if (( ${#COMPILE_ERRORS[@]} )); then
    tool_stem "$tool" stem
    while IFS= read -r obj; do
      if [[ -n "${COMPILE_ERRORS[$obj]:-}" ]]; then
        compile_fail=$((compile_fail+1))
        printf 'compile\t%s\t%s\n' "$tool" "${COMPILE_ERRORS[$obj]}" >> "$FAILFILE"
        continue 2
      fi
    done < "$TOOL_OBJROOT/$stem.list"
  fi
  TOOL_QUEUE+=("$tool")
done

if link_batch_enabled && (( ${#TOOL_QUEUE[@]} > 0 )); then
  LINK_BATCH_ROOT="$WORK/.link-batches"; mkdir -p "$LINK_BATCH_ROOT"
  link_batch_shards=$NEWLINKER_LINK_BATCH_SHARDS
  if (( link_batch_shards > ${#TOOL_QUEUE[@]} )); then link_batch_shards=${#TOOL_QUEUE[@]}; fi
  if (( link_batch_shards < 1 )); then link_batch_shards=1; fi
  for (( shard=0; shard<link_batch_shards; shard++ )); do
    : > "$LINK_BATCH_ROOT/shard-$shard.tsv"
  done
  queue_index=0
  for tool in "${TOOL_QUEUE[@]}"; do
    tool_stem "$tool" stem
    shard=$((queue_index % link_batch_shards))
    printf '%s\t%s\t%s\n' "$tool" "$WORK/$tool" "$TOOL_OBJROOT/$stem.full.list" >> "$LINK_BATCH_ROOT/shard-$shard.tsv"
    queue_index=$((queue_index+1))
  done
  active_links=0
  for (( shard=0; shard<link_batch_shards; shard++ )); do
    manifest="$LINK_BATCH_ROOT/shard-$shard.tsv"
    [[ -s "$manifest" ]] || continue
    result="$LINK_BATCH_ROOT/shard-$shard.result.tsv"
    llog="$LOGROOT/link-batch-$shard.log"
    "$LINKER" "${LINKER_FLAGS_ARRAY[@]}" -m x86_64-linux --link-manifest "$manifest" --link-results "$result" >"$llog" 2>&1 &
    active_links=$((active_links+1))
    if (( active_links >= NEWLINKER_LINK_JOBS )); then
      wait -n || true
      active_links=$((active_links-1))
    fi
  done
  while (( active_links > 0 )); do
    wait -n || true
    active_links=$((active_links-1))
  done
  for (( shard=0; shard<link_batch_shards; shard++ )); do
    result="$LINK_BATCH_ROOT/shard-$shard.result.tsv"
    if [[ ! -s "$result" ]]; then
      while IFS=$'\t' read -r tool outbin full_objfile; do
        [[ -n "$tool" ]] || continue
        tool_stem "$tool" stem
        printf 'link\t%s\t%s\n' "$tool" "missing link batch result" > "$LINK_RESULTROOT/$stem.tsv"
      done < "$LINK_BATCH_ROOT/shard-$shard.tsv"
      continue
    fi
    while IFS=$'\t' read -r kind result_tool result_value; do
      [[ -n "$kind" && -n "$result_tool" ]] || continue
      tool_stem "$result_tool" stem
      printf '%s\t%s\t%s\n' "$kind" "$result_tool" "$result_value" > "$LINK_RESULTROOT/$stem.tsv"
    done < "$result"
  done
else
  active_links=0
  for tool in "${TOOL_QUEUE[@]}"; do
    tool_stem "$tool" stem
    if ncc_lto_link_enabled; then
      link_one_tool_lto "$tool" "$TOOL_SRCROOT/$stem.list" "$LINK_RESULTROOT/$stem.tsv" &
    else
      link_one_tool "$tool" "$TOOL_OBJROOT/$stem.list" "$LINK_RESULTROOT/$stem.tsv" &
    fi
    active_links=$((active_links+1))
    if (( active_links >= NEWLINKER_LINK_JOBS )); then
      wait -n || true
      active_links=$((active_links-1))
    fi
  done
  while (( active_links > 0 )); do
    wait -n || true
    active_links=$((active_links-1))
  done
fi

for tool in "${TOOL_QUEUE[@]}"; do
  tool_stem "$tool" stem
  result="$LINK_RESULTROOT/$stem.tsv"
  if [[ ! -s "$result" ]]; then
    link_fail=$((link_fail+1))
    printf 'link\t%s\t%s\n' "$tool" "missing link result" >> "$FAILFILE"
    continue
  fi
  IFS=$'\t' read -r kind result_tool result_value < "$result"
  if [[ "$kind" == "success" ]]; then
    success=$((success+1))
    printf '%s\t%s\n' "$result_tool" "$result_value" >> "$SUCCESSFILE"
  else
    link_fail=$((link_fail+1))
    cat "$result" >> "$FAILFILE"
  fi
done

{
  echo "RESULT_COUNTS compile_failures=$compile_fail link_failures=$link_fail successes=$success"
  if [[ "$NEWLINKER_LTO" == "1" ]]; then
    if [[ "$NEWLINKER_IS_GCC" == "1" ]]; then
      echo "LTO_MODE: gcc-lto-cc (linker auto-prelinking via --lto-cc=$NEWLINKER_CC)"
    elif ncc_lto_link_enabled; then
      echo "LTO_MODE: ncc-whole-program-driver (-flto per tool link)"
    else
      echo "LTO_MODE: lto=1 but compiler is not gcc; prelink not applied"
    fi
  fi
  echo "FIRST_30_FAILURES_GROUPED_BY_ERROR_TYPE:"
  awk -F '\t' '{k=$1 " | " $3; if (!(k in seen)) order[++n]=k; seen[k]=seen[k] ? seen[k] "," $2 : $2; count[k]++} END {if (n==0) print "none"; for (i=1;i<=n && i<=30;i++){k=order[i]; printf "%s | count=%d | tools=%s\n", k, count[k], seen[k]}}' "$FAILFILE"
  echo "SIZE_SUMMARY:"
  if [[ -s "$SUCCESSFILE" ]]; then
    awk -F '\t' '{a[++n]=$2; sum+=$2} END {for(i=1;i<=n;i++){for(j=i+1;j<=n;j++){if(a[j]<a[i]){t=a[i];a[i]=a[j];a[j]=t}}} mid=(n%2?a[(n+1)/2]:(a[n/2]+a[n/2+1])/2); printf "count=%d min=%s median=%s max=%s avg=%.1f\n", n, a[1], mid, a[n], sum/n}' "$SUCCESSFILE"
    for name in true false cat linker ncc ssh wget; do awk -F '\t' -v n="$name" '$1==n {print "size " n "=" $2}' "$SUCCESSFILE"; done
  else
    echo "none"
  fi
} | tee -a "$REPORT"

SMOKE="$WORK/smoke.txt"
: > "$SMOKE"
if [[ -x "$WORK/true" ]]; then "$WORK/true"; echo "true=$?" >> "$SMOKE"; fi
if [[ -x "$WORK/false" ]]; then "$WORK/false"; echo "false=$?" >> "$SMOKE"; fi
if [[ -x "$WORK/cat" ]]; then printf 'abc\n' | "$WORK/cat" > "$WORK/cat.out"; rc=$?; if cmp -s "$WORK/cat.out" <(printf 'abc\n'); then echo "cat=0/$rc" >> "$SMOKE"; else echo "cat=mismatch/$rc" >> "$SMOKE"; fi; fi
if [[ -s "$SMOKE" ]]; then echo "SMOKE:" | tee -a "$REPORT"; cat "$SMOKE" | tee -a "$REPORT"; fi

if (( compile_fail != 0 || link_fail != 0 )); then
  exit 1
fi
if (( success != $(wc -w <<<"$TOOLS") )); then
  echo "Incomplete build: only $success tools were produced" >&2
  exit 1
fi

# Only share payloads after both independent links succeed and agree.
# A new build starts with a fresh tree; replace aliases by rename, not truncation.
for pair in ripgrep:rg ping:ping6; do
  original="$WORK/${pair%:*}"
  alias_path="$WORK/${pair#*:}"
  if [[ -f "$original" && -f "$alias_path" ]] && cmp -s "$original" "$alias_path"; then
    if ln "$original" "$alias_path.tmp"; then
      mv -f "$alias_path.tmp" "$alias_path" || exit 1
    else
      echo "Keeping separate executable for $alias_path (hard link unavailable)" >&2
    fi
  fi
done
