/*
 * source_manifest.h - canonical source-group registry for the build.
 *
 * This file is the single authoritative list of which .c files belong to each
 * source group.  Two consumers keep themselves in sync from it:
 *
 *   1. src/compiler/driver.c  - reads it via X-macros to build the argv arrays
 *      that are passed to the linker driver when ncc links an executable.
 *
 *   2. The root Makefile       - extracts each group with a $(shell grep …)
 *      one-liner.  Any change here is automatically picked up on the next make
 *      invocation. Specialized platform profiles also keep explicit subsets.
 *
 * To add or remove a source file:
 *   - Edit the appropriate FOREACH_*_SOURCE macro below.
 *   - Update explicit platform subsets when they need the source, and update
 *     path filters when introducing a new source directory or naming pattern.
 *
 * Usage in C (X-macro pattern):
 *
 *   #define EMIT(s) s,
 *   static char *const my_sources[] = { FOREACH_COMPILER_SOURCE(EMIT) };
 *   #undef EMIT
 */

#ifndef SOURCE_MANIFEST_H
#define SOURCE_MANIFEST_H

/* ── compiler (ncc) ─────────────────────────────────────────────────────── */

#define FOREACH_COMPILER_SOURCE(X) \
    X("src/compiler/backend.c") \
    X("src/compiler/backend_arm64.c") \
    X("src/compiler/backend_arm64_alloc.c") \
    X("src/compiler/backend_arm64_neon.c") \
    X("src/compiler/backend_symbols.c") \
    X("src/compiler/backend_data.c") \
    X("src/compiler/backend_types.c") \
    X("src/compiler/backend_branch.c") \
    X("src/compiler/backend_expr_syntax.c") \
    X("src/compiler/backend_expr_helpers.c") \
    X("src/compiler/backend_expressions.c") \
    X("src/compiler/backend_codegen.c") \
    X("src/compiler/driver.c") \
    X("src/compiler/ir.c") \
    X("src/compiler/ir_constexpr.c") \
    X("src/compiler/linker.c") \
    X("src/compiler/linker_util.c") \
    X("src/compiler/linker_elf.c") \
    X("src/compiler/linker_object.c") \
    X("src/compiler/linker_symbols.c") \
    X("src/compiler/linker_gc.c") \
    X("src/compiler/linker_merge.c") \
    X("src/compiler/linker_icf.c") \
    X("src/compiler/linker_reloc.c") \
    X("src/compiler/linker_layout.c") \
    X("src/compiler/linker_report.c") \
    X("src/compiler/linker_lto.c") \
    X("src/compiler/linker_macho.c") \
    X("src/compiler/linker_pe.c") \
    X("src/compiler/object_writer.c") \
    X("src/compiler/object_writer_arm64.c") \
    X("src/compiler/object_writer_symbols.c") \
    X("src/compiler/parser.c") \
    X("src/compiler/parser_types.c") \
    X("src/compiler/parser_expressions.c") \
    X("src/compiler/parser_declarations.c") \
    X("src/compiler/parser_statements.c") \
    X("src/compiler/preprocessor.c") \
    X("src/compiler/semantic.c") \
    X("src/compiler/source.c") \
    X("src/compiler/lexer.c") \
    X("src/compiler/targets/target_info.c")

/* ── shared runtime / utilities (all tools) ─────────────────────────────── */

#define FOREACH_SHARED_SOURCE(X) \
    X("src/shared/runtime/memory.c") \
    X("src/shared/runtime/string.c") \
    X("src/shared/runtime/parse.c") \
    X("src/shared/runtime/io.c") \
    X("src/shared/runtime/concurrency.c") \
    X("src/shared/runtime/io_loop.c") \
    X("src/shared/runtime/unicode_utf8.c") \
    X("src/shared/runtime/unicode.c") \
    X("src/shared/math/math.c") \
    X("src/shared/tool_json.c") \
    X("src/shared/tool_json_parser.c") \
    X("src/shared/tool_io.c") \
    X("src/shared/tool_binary.c") \
    X("src/shared/tool_buffer.c") \
    X("src/shared/tool_format.c") \
    X("src/shared/tool_http.c") \
    X("src/shared/tool_object.c") \
    X("src/shared/tool_parse.c") \
    X("src/shared/tool_terminal.c") \
    X("src/shared/tool_text.c") \
    X("src/shared/tool_time.c") \
    X("src/shared/tool_file.c") \
    X("src/shared/tool_cli.c") \
    X("src/shared/tool_regex.c") \
    X("src/shared/xml/tool_xml.c") \
    X("src/shared/tool_path.c") \
    X("src/shared/tool_process.c") \
    X("src/shared/tool_fs.c") \
    X("src/shared/simple_config.c") \
    X("src/shared/server_log.c") \
    X("src/shared/archive_util.c") \
    X("src/shared/object_util.c") \
    X("src/shared/archive_zip.c") \
    X("src/shared/compression/bzip2.c") \
    X("src/shared/compression/crc32.c") \
    X("src/shared/compression/lzss.c") \
    X("src/shared/compression/zlib.c") \
    X("src/shared/compression/zstd.c") \
    X("src/shared/math/bignum.c") \
    X("src/shared/xml/xml.c") \
    X("src/shared/xml/xml_stream.c") \
    X("src/shared/xml/xml_dtd.c")

/* ── image metadata utilities ───────────────────────────────────────────── */

#define FOREACH_IMAGE_SOURCE(X) \
    X("src/shared/image/image.c") \
    X("src/shared/image/png.c") \
    X("src/shared/image/jpeg.c") \
    X("src/shared/image/gif.c") \
    X("src/shared/image/tiff.c") \
    X("src/shared/image/webp.c") \
    X("src/shared/image/bmp.c") \
    X("src/shared/image/c2pa.c") \
    X("src/shared/crypto/sha256.c") \
    X("src/shared/crypto/p256.c") \
    X("src/shared/image/validate.c")

/* -- PDF parsing and writing --------------------------------------------- */

#define FOREACH_PDF_SOURCE(X) \
    X("src/shared/pdf.c") \
    X("src/shared/pdf_writer.c")

/* ── crypto primitives ───────────────────────────────────────────────────── */

#define FOREACH_CRYPTO_SOURCE(X) \
    X("src/shared/crypto/aes.c") \
    X("src/shared/crypto/aes_cmac.c") \
    X("src/shared/crypto/aes_gcm.c") \
    X("src/shared/crypto/brainpoolp256r1.c") \
    X("src/shared/crypto/crypto_util.c") \
    X("src/shared/crypto/curve25519.c") \
    X("src/shared/crypto/md5.c") \
    X("src/shared/crypto/sha1.c") \
    X("src/shared/crypto/sha256.c") \
    X("src/shared/crypto/sha512.c") \
    X("src/shared/crypto/hmac_sha2.c") \
    X("src/shared/crypto/hkdf_sha256.c") \
    X("src/shared/crypto/p256.c") \
    X("src/shared/crypto/p384.c") \
    X("src/shared/crypto/rsa.c") \
    X("src/shared/crypto/x509.c")

/* ── TLS client implementation ──────────────────────────────────────────── */

#define FOREACH_TLS_SOURCE(X) \
    X("src/shared/tls/tls12_client.c") \
    X("src/shared/tls/tls13.c") \
    X("src/shared/tls/tls13_client.c") \
    X("src/shared/tls/tls13_server.c") \
    X("src/shared/tls/tls13_handshake.c") \
    X("src/shared/tls/tls13_record.c") \
    X("src/shared/tls/tls13_transcript.c")

/* -- USB descriptor parsing and platform transport ----------------------- */

#define FOREACH_USB_SOURCE(X) \
    X("src/shared/usb_descriptor.c")

/* ── terminal UI helpers ────────────────────────────────────────────────── */

#define FOREACH_TUI_SOURCE(X) \
    X("src/shared/tui.c")

/* ── TrueType font rendering helpers ────────────────────────────────────── */

#define FOREACH_FONTRENDER_SOURCE(X) \
    X("src/shared/fontrender/fr_raster.c") \
    X("src/shared/fontrender/fr_ttf.c") \
    X("src/shared/fontrender/font_backend_truetype.c")

/* ── hash utilities (hash_util + crypto) ────────────────────────────────── */

#define FOREACH_HASH_SOURCE(X) \
    X("src/shared/hash_util.c") \
    FOREACH_CRYPTO_SOURCE(X)

/* ── OpenPGP packet/key helpers ─────────────────────────────────────────── */

#define FOREACH_PGP_SOURCE(X) \
    X("src/shared/pgp.c") \
    X("src/shared/crypto/aes.c") \
    X("src/shared/crypto/aes_gcm.c") \
    X("src/shared/crypto/sha1.c") \
    X("src/shared/crypto/sha256.c") \
    X("src/shared/crypto/sha512.c") \
    X("src/shared/crypto/hmac_sha2.c") \
    X("src/shared/crypto/hkdf_sha256.c") \
    X("src/shared/crypto/crypto_util.c") \
    X("src/shared/crypto/curve25519.c") \
    X("src/shared/crypto/ed25519.c") \
    X("src/shared/compression/zlib.c")

/* ── shell (sh) private implementation ──────────────────────────────────── */

#define FOREACH_SHELL_SOURCE(X) \
    X("src/tools/sh/shell_parser.c") \
    X("src/tools/sh/shell_expand.c") \
    X("src/tools/sh/shell_execution.c") \
    X("src/tools/sh/shell_builtins.c") \
    X("src/tools/sh/shell_interactive.c")

/* ── POSIX host platform ─────────────────────────────────────────────────── */

#define FOREACH_HOST_PLATFORM_SOURCE(X) \
    X("src/platform/posix/fs.c") \
    X("src/platform/posix/process.c") \
    X("src/platform/posix/identity.c") \
    X("src/platform/posix/net.c") \
    X("src/platform/posix/thread.c") \
    X("src/platform/posix/time.c")

/* ── Linux freestanding target platform ─────────────────────────────────── */

#define FOREACH_TARGET_PLATFORM_SOURCE(X) \
    X("src/platform/linux/fs.c") \
    X("src/platform/linux/io.c") \
    X("src/platform/linux/process.c") \
    X("src/platform/linux/identity.c") \
    X("src/platform/linux/net.c") \
    X("src/platform/linux/stack_guard.c") \
    X("src/platform/linux/thread.c") \
    X("src/platform/linux/time.c") \
    X("src/arch/x86_64/linux/syscall_stubs.S")

/* ── shared SSH client/transport implementation ──────────────────────────── */

#define FOREACH_SSH_CLIENT_SOURCE(X) \
    X("src/shared/ssh/ssh_core.c") \
    X("src/shared/ssh/ssh_known_hosts.c") \
    X("src/shared/ssh/ssh_client_io.c") \
    X("src/shared/ssh/ssh_client_identity.c") \
    X("src/shared/ssh/ssh_client_kex.c") \
    X("src/shared/ssh/ssh_client_auth.c") \
    X("src/shared/ssh/ssh_client_channel.c") \
    X("src/shared/ssh/ssh_client.c")

/* ── SSH server private implementation ───────────────────────────────────── */

#define FOREACH_SSHD_SOURCE(X) \
    X("src/tools/sshd/sshd_server.c")

#endif /* SOURCE_MANIFEST_H */
