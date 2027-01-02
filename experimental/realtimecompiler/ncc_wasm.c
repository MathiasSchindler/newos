/* A single translation unit, backed by the browser's in-memory streams. */
#include "backend.h"
#include "lexer.h"
#include "object_writer.h"
#include "parser.h"
#include "platform.h"
#include "runtime.h"

static CompilerPreprocessor preprocessor;
static CompilerSource source;
static CompilerLineMap locations;
static CompilerParser parser;
static int initialized;
static const CompilerTargetInfo *object_target;
static CompilerTarget target;

enum { ASSEMBLY, PREPROCESSED, TOKENS, AST, IR, OBJECT };

int wasm_begin(size_t length);
void wasm_clear_output(void);
int wasm_output_full(void);

static int failure(const char *stage, unsigned long long line, unsigned long long column,
                   const char *message) {
    wasm_clear_output();
    rt_write_cstr(1, stage);
    if (line) {
        rt_write_char(1, ':');
        rt_write_uint(1, line);
        if (column) {
            rt_write_char(1, ':');
            rt_write_uint(1, column);
        }
    }
    rt_write_cstr(1, ": ");
    rt_write_cstr(1, message);
    return 1;
}

static int source_error(unsigned long long line, unsigned long long column, const char *message) {
    if (line && line <= locations.count) line = locations.lines[line - 1];
    return failure("main.c", line, column, message);
}

static int output_error(const char *stage, const char *message) {
    return failure(stage, 0, 0, wasm_output_full() ? "output exceeds browser capacity" : message);
}

static int dump_tokens(void) {
    CompilerLexer lexer;
    CompilerToken token;
    compiler_lexer_init(&lexer, &source);
    do {
        if (compiler_lexer_next(&lexer, &token))
            return source_error(lexer.line, lexer.column, compiler_lexer_error_message(&lexer));
        if (compiler_token_write(1, &token)) return output_error("tokens", "cannot write token");
    } while (token.kind != COMPILER_TOKEN_EOF);
    return 0;
}

/* Assembly and its size report share one optimized translation unit. */
__attribute__((export_name("ncc_emit_object")))
int ncc_emit_object(void) {
    if (!object_target) return failure("object", 0, 0, "no compiled translation unit");
    wasm_clear_output();
    CompilerObjectWriter writer;
    compiler_object_writer_init(&writer);
    writer.strict_integrated = 1;
    int sections = object_target->is_darwin;
    if (compiler_object_write_target(&writer, target, &parser.ir, 1, sections, sections) || wasm_output_full())
        return output_error("object", compiler_object_writer_error_message(&writer));
    return 0;
}

__attribute__((export_name("ncc_compile")))
int ncc_compile(size_t length, unsigned target_id, unsigned view) {
    object_target = 0;
    target = (CompilerTarget)target_id;
    const CompilerTargetInfo *info = compiler_target_get_info(target);
    if (wasm_begin(length)) return failure("input", 0, 0, "invalid source length or embedded NUL");
    if (!info) return failure("input", 0, 0, "unknown compilation target");
    if (view > OBJECT) return failure("input", 0, 0, "unknown compiler view");
    if (!initialized) {
        compiler_ir_init(&parser.ir);
        initialized = 1;
    }
    compiler_preprocessor_init(&preprocessor);
    if (compiler_preprocessor_add_include_dir(&preprocessor, "src/shared") ||
        compiler_preprocessor_define(&preprocessor, "__STDC_HOSTED__", "0") ||
        compiler_target_apply_preprocessor_defaults(&preprocessor, target, 1) ||
        (info->is_aarch64 && compiler_preprocessor_define(&preprocessor, "__NCC_NEON__", "1")))
        return failure("input", 0, 0, "cannot configure target");
    if (compiler_preprocess_file_mapped(&preprocessor, "main.c", &source, &locations))
        return failure(compiler_preprocessor_error_path(&preprocessor),
                       compiler_preprocessor_error_line(&preprocessor), 0,
                       compiler_preprocessor_error_message(&preprocessor));

    if (view == PREPROCESSED) {
        if (rt_write_all(1, source.data, source.size)) return output_error("preprocessor", "cannot write output");
        return 0;
    }
    if (view == TOKENS) return dump_tokens();
    compiler_parser_reset(&parser, &source, view == AST, view == IR, 1);
    int rejected = compiler_parse_translation_unit(&parser);
    if (wasm_output_full()) return output_error("AST", "cannot write output");
    if (rejected)
        return source_error(compiler_parser_error_line(&parser), compiler_parser_error_column(&parser),
                            compiler_parser_error_message(&parser));
    if (compiler_ir_optimize(&parser.ir, 0))
        return failure("IR", 0, 0, compiler_ir_error_message(&parser.ir));
    if (view == AST) return 0;
    if (view == IR) {
        if (compiler_ir_write_dump(&parser.ir, 1) || wasm_output_full())
            return output_error("IR", "cannot write output");
        return 0;
    }

    if (view == ASSEMBLY) {
        CompilerBackend backend;
        compiler_backend_init(&backend, target, info->is_darwin, info->is_darwin);
        if (compiler_backend_emit_assembly(&backend, &parser.ir, 1) || wasm_output_full())
            return output_error("assembly", compiler_backend_error_message(&backend));
    }
    object_target = info;
    return view == OBJECT ? ncc_emit_object() : 0;
}
