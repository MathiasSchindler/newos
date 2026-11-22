#include "gemma_block.h"
#include "gemma_numeric.h"
#include "crypto/sha256.h"
#ifdef GEMMA_TRANSLATE
#include "gemma_tokenizer.h"
static int translate_arguments(void);
static int translate_run(const QnnInterfaceV2 *, QnnBackendHandle, QnnDeviceHandle, QnnContextHandle, i32);
static int translate_release(const QnnInterfaceV2 *, void (*)(void *));
static int translate_quiet;
static void translate_quiet_finish(void);
#endif

__declspec(dllimport) void *GetStdHandle(u32);
__declspec(dllimport) char *GetCommandLineA(void);
__declspec(dllimport) void *CreateFileA(const char *, u32, u32, void *, u32, u32, void *);
__declspec(dllimport) int SetFilePointerEx(void *, long long, long long *, u32);
__declspec(dllimport) int ReadFile(void *, void *, u32, u32 *, void *);
__declspec(dllimport) int WriteFile(void *, const void *, u32, u32 *, void *);
__declspec(dllimport) int CloseHandle(void *);
__declspec(dllimport) void *VirtualAlloc(void *, u64, u32, u32);
__declspec(dllimport) int VirtualFree(void *, u64, u32);
__declspec(dllimport) void *LoadLibraryA(const char *);
__declspec(dllimport) void *GetProcAddress(void *, const char *);
__declspec(dllimport) int FreeLibrary(void *);
__declspec(dllimport) int QueryPerformanceCounter(long long *);
__declspec(dllimport) int QueryPerformanceFrequency(long long *);
__declspec(dllimport) void ExitProcess(u32);
__declspec(dllimport) void *CreateThread(void *, u64, u32 (*)(void *), void *, u32, u32 *);
__declspec(dllimport) void *CreateSemaphoreA(void *, i32, i32, const char *);
__declspec(dllimport) int ReleaseSemaphore(void *, i32, i32 *);
__declspec(dllimport) u32 WaitForSingleObject(void *, u32);
static int serial_bundle_read;
static int serial_embedding_read;
static int prefetch_bundle_read;
static int transfer_file(void *file, void *data, u64 bytes, int writing);
static int file_read_hash(void *file, const void *prefix, u64 prefix_size, void *binary, u64 bytes, u8 digest[32]);

#ifdef GEMMA_TRANSLATE_PROFILE
enum {
    PROFILE_TOTAL, PROFILE_ARGUMENTS, PROFILE_QNN_INIT, PROFILE_RESTORE,
    PROFILE_CONTEXT_READ, PROFILE_CONTEXT_HASH, PROFILE_CONTEXT_CREATE,
    PROFILE_RPC, PROFILE_EMBEDDING_LOAD, PROFILE_BUFFERS,
    PROFILE_ARTIFACT_READ, PROFILE_ARTIFACT_HASH,
    PROFILE_PREFILL_PREPARE, PROFILE_PREFILL_EXECUTE, PROFILE_PREFILL_KV,
    PROFILE_DECODE_PREPARE, PROFILE_DECODE_EXECUTE, PROFILE_DECODE_KV,
    PROFILE_ARGMAX, PROFILE_OUTPUT, PROFILE_CLEANUP, PROFILE_DECODE_SETUP, PROFILE_CACHE_RESET, PROFILE_CACHE_TRANSFER, PROFILE_COUNT
};
static u64 profile_ticks[PROFILE_COUNT], profile_calls[PROFILE_COUNT];
static u64 profile_first_token, profile_decode_min = ~(u64)0, profile_decode_max;
static u64 profile_clock(void) { long long ticks = 0; QueryPerformanceCounter(&ticks); return (u64)ticks; }
static void profile_add(u32 phase, u64 started) {
    profile_ticks[phase] += profile_clock() - started; ++profile_calls[phase];
}
#define PROFILE_START(name) u64 name = profile_clock()
#define PROFILE_END(phase, name) profile_add(phase, name)
#else
#define PROFILE_START(name) ((void)0)
#define PROFILE_END(phase, name) ((void)0)
#endif

typedef struct Binding { char name[192]; char path[1024]; } Binding;
static Binding bindings[1024];
static u32 binding_count, layer, bits;
static void *allocations[8192];
static u32 allocation_count;
static GemmaBlock block;
static char prefix[96], weight_prefix[96];
static QnnTensor runtime_inputs[16], runtime_outputs[128];
static u32 input_count, output_count;
#if defined(GEMMA_TRANSLATE) && !defined(GEMMA_GUI)
static QnnMemHandle memory_handles[272];
#elif defined(GEMMA_GUI)
static QnnMemHandle memory_handles[7 * 34 * 4];
#else
static QnnMemHandle memory_handles[4 * GEMMA_TRANSLATEGEMMA_4B_DECODER_LAYERS * 3];
#endif
static u32 memory_count;
static u8 *shared;
static u32 cache_positions[2048];
static long long frequency;
static char failure_point[32];
static u32 prompt_chunk = 128;
static u32 prompt_rows = 128;
static GemmaBlock prompt_blocks[34];
static char binding_path[1024];
static QnnApiVersion runtime_version;
enum { CACHE_BYTES = 4U * 2048U * 256U * 2U, ROW_BYTES = 4U * 3U * 256U * 2U,
    REGION_BYTES = CACHE_BYTES + 4096U, ROW_REGION_BYTES = 12288U,
    SHARED_BYTES = 2U * REGION_BYTES + 2U * ROW_REGION_BYTES };

void *memset(void *destination, int value, u64 size) {
    u8 *bytes = destination; u64 index;
    for (index = 0; index < size; ++index) bytes[index] = (u8)value;
    return destination;
}
void *memcpy(void *destination, const void *source, u64 size) {
    u8 *output = destination; const u8 *input = source; u64 index;
    for (index = 0; index < size; ++index) output[index] = input[index];
    return destination;
}
static u32 length(const char *text) { u32 size = 0; while (text[size]) ++size; return size; }
static int equal(const char *left, const char *right) {
    while (*left && *left == *right) { ++left; ++right; } return *left == *right;
}
static void text(const char *message) {
#ifdef GEMMA_TRANSLATE
    if (translate_quiet) return;
#endif
    u32 written; WriteFile(GetStdHandle((u32)
#ifdef GEMMA_TRANSLATE
        -12
#else
        -11
#endif
    ), message, length(message), &written, 0);
}
static void number(u64 value) {
    char output[32], reversed[32]; u32 size = 0, index, written;
    do { reversed[size++] = (char)('0' + value % 10); value /= 10; } while (value);
    for (index = 0; index < size; ++index) output[index] = reversed[size - index - 1];
    output[size] = 0; text(output); (void)written;
}
static void status(const char *name, u64 code) { text(name); text(": "); number(code); text("\n"); }
static void join(char *output, const char *first, const char *second) {
    u32 index = 0; while (*first) output[index++] = *first++; while (*second) output[index++] = *second++; output[index] = 0;
}
static void *allocate(void *user, u64 bytes) {
    void *result; (void)user;
    if (!bytes || bytes > 1073741824U || allocation_count == 8192U) return 0;
    result = VirtualAlloc(0, bytes, 0x3000U, 4U);
    if (result) allocations[allocation_count++] = result;
    return result;
}
static u8 *read_file(const char *path, u32 *size) {
    void *file = CreateFileA(path, 0x80000000U, 1, 0, 3, 0x80U, 0);
    long long size64; u32 received, offset = 0; u8 *data = 0;
    if (file == (void *)(u64)-1) { text("Cannot open "); text(path); text("\n"); return 0; }
    if (!SetFilePointerEx(file, 0, &size64, 2) || size64 < 1 || size64 > 1073741824 || !SetFilePointerEx(file, 0, 0, 0)) goto done;
    data = allocate(0, (u64)size64);
    if (!data) goto done;
    while (offset < (u32)size64) {
        if (!ReadFile(file, data + offset, (u32)size64 - offset, &received, 0) || !received) { data = 0; goto done; }
        offset += received;
    }
    *size = offset;
done:
    CloseHandle(file); return data;
}
static u32 read32(const u8 *data) { return data[0] | (u32)data[1] << 8 | (u32)data[2] << 16 | (u32)data[3] << 24; }
static int read_bindings(void) {
#ifndef GEMMA_TRANSLATE
    char args[3][1024] = {{0}}; const char *command = GetCommandLineA();
    u32 count = 0;
#endif
    u32 size, offset = 20, index; u8 *data;
#ifndef GEMMA_TRANSLATE
    while (*command) {
        u32 used = 0; int quoted = 0;
        while (*command == ' ' || *command == '\t') ++command;
        if (!*command) break;
        if (count == 3) return 0;
        while (*command && (quoted || (*command != ' ' && *command != '\t'))) {
            if (*command == '"') { quoted = !quoted; ++command; continue; }
            if (used >= 1023) return 0;
            args[count][used++] = *command++;
        }
        if (quoted) return 0;
        ++count;
    }
    if (count < 2) return 0;
    memcpy(binding_path, args[1], length(args[1]) + 1);
    if (count == 3) {
        if (length(args[2]) >= sizeof(failure_point)) return 0;
        memcpy(failure_point, args[2], length(args[2]) + 1);
    }
#else
    if (!translate_arguments()) return 0;
#endif
    data = read_file(binding_path, &size);
    if (!data || size < 20 || read32(data) != 0x36424d47U || read32(data + 4) != 2) return 0;
    layer = read32(data + 8); bits = read32(data + 12); binding_count = read32(data + 16);
#ifdef GEMMA_TRANSLATE
    if (layer != 34 || (bits != 4 && bits != 8)) { text("Translator requires a W4 or W8 512-token prompt binding\n"); return 0; }
#endif
    if ((layer != 0 && layer != 5 && layer != 34) || (bits != 4 && bits != 8) || binding_count > 1024) return 0;
    for (index = 0; index < binding_count; ++index) {
        u32 name_size, path_size;
        if (size - offset < 8) return 0;
        name_size = read32(data + offset); path_size = read32(data + offset + 4); offset += 8;
        if (!name_size || name_size >= 192 || !path_size || path_size >= 1024 || name_size + path_size > size - offset) return 0;
        memcpy(bindings[index].name, data + offset, name_size); offset += name_size;
        memcpy(bindings[index].path, data + offset, path_size); offset += path_size;
        if (length(bindings[index].name) != name_size || length(bindings[index].path) != path_size) return 0;
        if (bindings[index].path[0] == '.' && (bindings[index].path[1] == '/' ||
            bindings[index].path[1] == '\\' || (bindings[index].path[1] == '.' &&
            (bindings[index].path[2] == '/' || bindings[index].path[2] == '\\')))) {
            char relative[1024]; u32 directory_size = 0;
            for (u32 position = 0; binding_path[position]; ++position)
                if (binding_path[position] == '/' || binding_path[position] == '\\') directory_size = position + 1;
            if (directory_size + path_size >= sizeof(bindings[index].path)) return 0;
            memcpy(relative, bindings[index].path, path_size + 1);
            memcpy(bindings[index].path, binding_path, directory_size);
            memcpy(bindings[index].path + directory_size, relative, path_size + 1);
        }
    }
    if (offset != size) return 0;
    join(prefix, bits == 8 ? "fixture/w8a16/layer-" : "fixture/w4a16/layer-", layer == 0 ? "0/" : "5/");
    join(weight_prefix, "language_model.model.layers.", layer == 0 ? "0." : "5.");
    return 1;
}
static const void *artifact_read_hashed(void *file, const char *name, GemmaArtifactHeader *header) {
    u8 encoded[256], digest[32]; long long file_size = 0;
    if (!SetFilePointerEx(file, 0, &file_size, 2) || !SetFilePointerEx(file, 0, 0, 0) ||
        file_size < 256 || file_size > 1073741824 || !transfer_file(file, encoded, sizeof(encoded), 0) ||
        !gemma_artifact_decode_header(encoded, header) ||
        !gemma_artifact_header_valid(header, gemma_model_translategemma_4b()) ||
        !gemma_artifact_header_matches_name(header, name) || header->payload_size != (u64)file_size - 256) return 0;
    u8 *data = allocate(0, header->payload_size);
    if (!data || !file_read_hash(file, 0, 0, data, header->payload_size, digest)) return 0;
    for (u32 byte = 0; byte < 32; ++byte) if (digest[byte] != header->payload_sha256[byte]) return 0;
    return data;
}

static const void *artifact(const char *name, GemmaArtifactHeader *header) {
    u32 index, size; u8 *data;
    for (index = 0; index < binding_count; ++index) if (equal(name, bindings[index].name)) break;
    if (index == binding_count) return 0;
    PROFILE_START(read_started);
    if (!serial_embedding_read && equal(name, "language_model.model.embed_tokens.weight")) {
        void *file = CreateFileA(bindings[index].path, 0x80000000U, 1, 0, 3, 0x80U, 0);
        if (file == (void *)(u64)-1) return 0;
        const void *payload = artifact_read_hashed(file, name, header);
        if (!CloseHandle(file)) payload = 0;
        PROFILE_END(PROFILE_ARTIFACT_READ, read_started);
        return payload;
    }
    data = read_file(bindings[index].path, &size);
    PROFILE_END(PROFILE_ARTIFACT_READ, read_started);
    PROFILE_START(hash_started);
    if (!data || size < 256 || !gemma_artifact_decode_header(data, header) ||
        !gemma_artifact_header_valid(header, gemma_model_translategemma_4b()) ||
        !gemma_artifact_header_matches_name(header, name) || header->payload_size != size - 256U ||
        !gemma_artifact_payload_valid(header, data + 256, size - 256U)) return 0;
    PROFILE_END(PROFILE_ARTIFACT_HASH, hash_started);
    return data + 256;
}
static const void *weight(void *user, const char *suffix, GemmaArtifactHeader *header) {
    char name[192]; (void)user; join(name, weight_prefix, suffix); return artifact(name, header);
}
static const void *fixture(const char *suffix, u32 step, u32 *size) {
    char name[192], stem[128]; GemmaArtifactHeader header; const void *data;
    join(stem, prefix, step == 0 ? "step-0/" : step == 1 ? "step-1/" : ""); join(name, stem, suffix);
    data = artifact(name, &header);
    if (!data || header.kind != GEMMA_ARTIFACT_KIND_FIXTURE) return 0;
    *size = (u32)header.payload_size; return data;
}
static GemmaBlockTensor *block_tensor(GemmaBlock *owner, const char *name) {
    u32 prefix_size = length(owner->prefix);
    for (u32 index = 0; index < owner->count; ++index)
        if (equal(owner->tensors[index].name + prefix_size, name)) return &owner->tensors[index];
    return 0;
}
static GemmaBlockTensor *find_tensor(const char *name) { return block_tensor(&block, name); }
static u16 half(float value) { union { _Float16 value; u16 bits; } result; result.value = (_Float16)value; return result.bits; }
static int fill_fixture(const char *name, u32 step) {
    GemmaBlockTensor *entry = find_tensor(name); u32 bytes, index;
    const float *source = fixture(name, step, &bytes);
    if (!entry || !source || bytes != entry->bytes * 2U) return 0;
    for (index = 0; index < bytes / 4; ++index) ((u16 *)entry->buffer)[index] = half(source[index]);
    return 1;
}
static int register_buffer(const QnnInterfaceV2 *api, QnnContextHandle context,
                           QnnTensor *tensor, const char *name, i32 fd, u64 bytes, u64 offset, u32 size) {
    QnnMemDescriptor descriptor = {0}; QnnHtpMemDescriptor custom = {0}; u64 code;
    if (memory_count == sizeof(memory_handles) / sizeof(*memory_handles) || offset % 4096 ||
        offset > bytes || size > bytes - offset) { text("Invalid shared tensor region\n"); return 0; }
    descriptor.shape.rank = tensor->data.v1.rank;
    descriptor.shape.dimensions = tensor->data.v1.dimensions;
    descriptor.data_type = QNN_DATATYPE_FLOAT_16; descriptor.memory_type = QNN_MEM_TYPE_CUSTOM;
    descriptor.memory.custom_info = &custom;
    custom.type = QNN_HTP_MEM_SHARED_BUFFER; custom.size = bytes;
    custom.config.shared_buffer.fd = fd; custom.config.shared_buffer.offset = offset;
    code = api->mem_register(context, &descriptor, 1, &memory_handles[memory_count]);
    status(name, code); if (code) return 0;
    tensor->data.v1.memory_type = QNN_TENSORMEMTYPE_MEMHANDLE;
    tensor->data.v1.memory.memory_handle = memory_handles[memory_count++];
    return 1;
}
static int register_tensor(const QnnInterfaceV2 *api, QnnContextHandle context,
                           const char *name, i32 fd, u64 offset) {
    GemmaBlockTensor *entry = find_tensor(name);
    if (!entry || memory_count == 4 ||
        !register_buffer(api, context, &entry->tensor, name, fd, SHARED_BYTES, offset, entry->bytes)) return 0;
    entry->buffer = shared + offset;
    return 1;
}
static int prepare_buffers(void) {
    u32 index;
    for (index = 0; index < block.count; ++index) {
        GemmaBlockTensor *entry = &block.tensors[index];
        u32 type = entry->tensor.data.v1.type;
        if (type != QNN_TENSOR_TYPE_APP_WRITE && type != QNN_TENSOR_TYPE_APP_READ) continue;
        if (!entry->buffer) entry->buffer = allocate(0, entry->bytes);
        if (!entry->buffer) return 0;
        if (entry->tensor.data.v1.memory_type == QNN_TENSORMEMTYPE_RAW) {
            entry->tensor.data.v1.memory.client_buffer.data = entry->buffer;
            entry->tensor.data.v1.memory.client_buffer.data_size = entry->bytes;
        }
        if (type == QNN_TENSOR_TYPE_APP_WRITE) {
            if (input_count == 16) return 0; runtime_inputs[input_count++] = entry->tensor;
        } else {
            if (output_count == 128) return 0; runtime_outputs[output_count++] = entry->tensor;
        }
    }
    return fill_fixture("cos-table", 2) && fill_fixture("sin-table", 2);
}
static int prepare_step(u32 step) {
    u32 size, head, query, key; const u32 *positions = fixture("positions", step, &size);
    u16 *mask = find_tensor("mask")->buffer;
    if (!positions || size != 12 || !fill_fixture("input", step)) return 0;
    for (query = 0; query < 3; ++query)
        if (positions[query] >= GEMMA_BLOCK_CACHE || (query && positions[query] <= positions[query - 1])) return 0;
    for (query = 0; query < 3; ++query) ((float *)find_tensor("positions")->buffer)[query] = (float)positions[query];
    for (head = 0; head < 8; ++head) for (query = 0; query < 3; ++query) for (key = 0; key < 2051; ++key) {
        u32 key_position = key < 2048 ? cache_positions[key] : positions[key - 2048];
        int visible = key_position != 0xffffffffU && gemma_numeric_visible(layer, positions[query], key_position);
        mask[(head * 3 + query) * 2051 + key] = visible ? 0 : 0xfbffU;
    }
    return 1;
}
static void cache_new_rows(void) {
    const u16 *key = find_tensor("k-rope")->buffer, *value = find_tensor("v-projection")->buffer;
    const float *positions = find_tensor("positions")->buffer;
    u16 *past_key = find_tensor("past-key")->buffer, *past_value = find_tensor("past-value")->buffer;
    u32 token, head, capacity = layer == 0 ? 1024 : 2048;
    for (token = 0; token < 3; ++token) {
        u32 slot = (u32)positions[token] % capacity;
        for (head = 0; head < 4; ++head) {
            memcpy(past_key + (head * 2048 + slot) * 256, key + (head * 3 + token) * 256, 512);
            memcpy(past_value + (head * 2048 + slot) * 256, value + (head * 3 + token) * 256, 512);
        }
        cache_positions[slot] = positions[token];
    }
}
static int guards_valid(void) {
    u32 region, index;
    const u32 starts[4] = {CACHE_BYTES, REGION_BYTES + CACHE_BYTES,
        2U * REGION_BYTES + ROW_BYTES, 2U * REGION_BYTES + ROW_REGION_BYTES + ROW_BYTES};
    for (region = 0; region < 4; ++region) for (index = 0; index < (region < 2 ? 4096U : ROW_REGION_BYTES - ROW_BYTES); ++index)
        if (shared[starts[region] + index] != 0xa5) return 0;
    return 1;
}
static int compare(u32 step) {
    static const char *names[] = {"input-rmsnorm", "q-projection", "k-projection", "v-projection",
        "q-rmsnorm", "k-rmsnorm", "q-rope", "k-rope", "gqa", "attention-output", "attention-residual",
        "pre-mlp-rmsnorm", "gate-projection", "up-projection", "gelu", "gated-gelu", "mlp", "output"};
    u32 tap, failed = 0;
    for (tap = 0; tap < sizeof(names) / sizeof(names[0]); ++tap) {
        GemmaBlockTensor *entry = find_tensor(names[tap]); u32 bytes, index;
        const float *expected = fixture(names[tap], step, &bytes);
        double error_square = 0, reference_square = 0; float max_error = 0, max_reference = 0;
        if (!entry || !expected || bytes != 2U * entry->bytes) { text("Missing tap "); text(names[tap]); text("\n"); return 0; }
        for (index = 0; index < entry->bytes / 2; ++index) {
            float actual = gemma_numeric_f16(((u16 *)entry->buffer)[index]);
            float error = actual - expected[index], reference = expected[index];
            if (!(actual <= 65504 && actual >= -65504) || !(reference <= 65504 && reference >= -65504)) return 0;
            error_square += (double)error * error; reference_square += (double)reference * reference;
            if (error < 0) error = -error; if (reference < 0) reference = -reference;
            if (error > max_error) max_error = error; if (reference > max_reference) max_reference = reference;
        }
        text("tap "); text(names[tap]); text(" max_abs_micro="); number((u64)(max_error * 1e6f));
        text(" relative_mse_ppm="); number((u64)(1e6 * error_square / (reference_square + 1e-20))); text("\n");
        if (error_square > 0.000625 * reference_square + 0.000001 * (bytes / 4) || max_error > 0.15f * max_reference + 0.02f) {
            text("FAIL numerical tolerance "); text(names[tap]); text("\n"); ++failed;
        }
    }
    return failed == 0;
}
static int compare_attention(u32 step) {
    u32 bytes, head, query, column, tap, keys = step ? 6U : 3U;
    const u32 *old_positions = fixture("positions", 0, &bytes);
    const float *positions = find_tensor("positions")->buffer;
    const u16 *mask = find_tensor("mask")->buffer;
    static const char *names[2] = {"attention-scores", "attention-softmax"};
    if (!old_positions || bytes != 12) return 0;
    for (tap = 0; tap < 2; ++tap) {
        const float *expected = fixture(names[tap], step, &bytes);
        const u16 *actual = find_tensor(names[tap])->buffer;
        double squared_error = 0, squared_reference = 0;
        float maximum = 0, reference_maximum = 0;
        if (!expected || bytes != 8U * 3U * keys * 4U) return 0;
        for (head = 0; head < 8; ++head) for (query = 0; query < 3; ++query) {
            for (column = 0; column < keys; ++column) {
                u32 past = step && column < 3;
                u32 absolute = past ? old_positions[column] : positions[column - (step ? 3 : 0)];
                u32 slot = past ? absolute % (layer == 0 ? 1024 : 2048) : 2048 + column - (step ? 3 : 0);
                u32 offset = (head * 3 + query) * 2051 + slot;
                float reference = expected[(head * 3 + query) * keys + column], observed, error;
                if (!gemma_numeric_visible(layer, positions[query], absolute)) continue;
                if (past && cache_positions[slot] != absolute) return 0;
                observed = gemma_numeric_f16(actual[offset]);
                if (!(observed <= 65504 && observed >= -65504) || !(reference <= 65504 && reference >= -65504)) return 0;
                error = observed - reference;
                squared_error += (double)error * error; squared_reference += (double)reference * reference;
                if (error < 0) error = -error;
                if (reference < 0) reference = -reference;
                if (error > maximum) maximum = error;
                if (reference > reference_maximum) reference_maximum = reference;
            }
            if (tap) for (column = 0; column < 2051; ++column) {
                u32 offset = (head * 3 + query) * 2051 + column;
                if (mask[offset] && gemma_numeric_f16(actual[offset]) != 0) return 0;
            }
        }
        text("tap "); text(names[tap]); text(" relative_mse_ppm=");
        number((u64)(1e6 * squared_error / (squared_reference + 1e-20))); text("\n");
        if (squared_error > 0.000625 * squared_reference + 0.000001 * 24 * keys ||
            maximum > 0.15f * reference_maximum + 0.02f) return 0;
    }
    return 1;
}
static u64 fingerprint(const void *buffer, u32 size) {
    const u8 *data = buffer; u32 index; u64 hash = 14695981039346656037ULL;
    for (index = 0; index < size; ++index) { hash ^= data[index]; hash *= 1099511628211ULL; }
    return hash;
}
static u64 cache_fingerprint(void) {
    return fingerprint(find_tensor("past-key")->buffer, CACHE_BYTES) ^
        fingerprint(find_tensor("past-value")->buffer, CACHE_BYTES);
}
static u64 now(void) { long long ticks; QueryPerformanceCounter(&ticks); return (u64)ticks; }
static int fail_at(const char *point) {
    if (!equal(failure_point, point)) return 0;
    text("Injected failure: "); text(point); text("\n"); return 1;
}
static void timing(const char *name, u64 start) {
    if (frequency > 0) status(name, (now() - start) * 1000000U / (u64)frequency);
}
typedef struct GemmaPerformance {
    u32 type;
    u64 (*create)(u32, u32, u32 *);
    u64 (*destroy)(u32);
    u64 (*set)(u32, const void *const *);
    void *memory;
} GemmaPerformance;
typedef struct GemmaPower {
    const GemmaPerformance *performance;
    u32 id;
    int active;
} GemmaPower;

static int gemma_power_init(GemmaPower *power, const QnnInterfaceV2 *api) {
    typedef u64 (*GetInfrastructure)(const GemmaPerformance **);
    GetInfrastructure get = (GetInfrastructure)api->device_get_infrastructure;
    return get && !get(&power->performance) && power->performance && power->performance->type == 0 &&
        power->performance->create && power->performance->destroy && power->performance->set;
}
static int gemma_power_begin(GemmaPower *power) {
    if (power->active || !power->performance || power->performance->create(0, 0, &power->id)) return 0;
    power->active = 1;
    struct {
        u32 option, context_id, set_dcvs, dcvs, mode, set_latency, latency, set_sleep, sleep;
        u32 set_bus, bus_min, bus_target, bus_max, set_core, core_min, core_target, core_max;
    } config = {0};
    _Static_assert(sizeof(config) == 68, "QNN HTP power config ABI");
    config.option = 1; config.context_id = power->id; config.set_dcvs = 1; config.mode = 0x10;
    config.set_latency = 1; config.latency = 40; config.set_sleep = 1; config.sleep = 1;
    config.set_bus = 1; config.bus_min = 0x80; config.bus_target = 0x80; config.bus_max = 0x80;
    config.set_core = 1; config.core_min = 0x80; config.core_target = 0x80; config.core_max = 0x80;
    const void *configs[] = {&config, 0};
    u64 code = power->performance->set(power->id, configs);
    status("performance vote", code);
    return code == 0;
}
static int gemma_power_end(GemmaPower *power) {
    if (!power->active) return 1;
    u64 code = power->performance->destroy(power->id);
    status("performance release", code);
    if (code) return 0;
    power->active = 0;
    return 1;
}

#ifndef GEMMA_TRANSLATE
enum { FFN_WIDTH = GEMMA_TRANSLATEGEMMA_4B_HIDDEN_SIZE, FFN_FIXTURE_ROWS = 6, FFN_BATCH_ROWS = 4,
       FFN_WARMUPS = 6, FFN_REPEATS = 36 };
typedef struct FfnGraph {
    GemmaBlock block;
    QnnTensor input, output;
} FfnGraph;

static int ffn_graph_build(FfnGraph *graph, const QnnInterfaceV2 *api, QnnContextHandle context,
                           GemmaBlockHost host, u32 rows, const char *name) {
    GemmaBlock *ffn = &graph->block;
    ffn->api = api; ffn->host = host; ffn->bits = 8; ffn->tokens = rows; ffn->internal = 3;
    u64 code = api->graph_create(context, name, 0, &ffn->graph);
    if (code) { status(name, code); return 0; }
    u32 shape[] = {rows, FFN_WIDTH};
    u32 input = gemma_block_tensor(ffn, "ffn-input", QNN_TENSOR_TYPE_APP_WRITE,
                                  QNN_DATATYPE_FLOAT_16, shape, 2, 0);
    u32 output = gemma_block_ffn(ffn, input, "output");
    if (ffn->error) { status("FFN construction", ffn->error); return 0; }
    code = api->graph_finalize(ffn->graph, 0, 0);
    if (code) { status("FFN finalization", code); return 0; }
    graph->input = ffn->tensors[input].tensor;
    graph->output = ffn->tensors[output].tensor;
    graph->input.data.v1.memory.client_buffer.data_size = ffn->tensors[input].bytes;
    graph->output.data.v1.memory.client_buffer.data_size = ffn->tensors[output].bytes;
    return 1;
}

static int ffn_execute(FfnGraph *graph, u16 *input, u16 *output) {
    graph->input.data.v1.memory.client_buffer.data = input;
    graph->output.data.v1.memory.client_buffer.data = output;
    u64 code = graph->block.api->graph_execute(graph->block.graph, &graph->input, 1, &graph->output, 1, 0, 0);
    if (code) status("FFN graph execution", code);
    return code == 0;
}

static int ffn_measure(FfnGraph *graphs, u16 *input) {
    static const u32 orders[6][3] = {{0, 1, 2}, {0, 2, 1}, {1, 0, 2}, {1, 2, 0}, {2, 0, 1}, {2, 1, 0}};
    static u16 output[3][FFN_BATCH_ROWS * FFN_WIDTH];
    u64 times[FFN_REPEATS][3];
    u32 differences[2] = {0};
    for (u32 repeat = 0; repeat < FFN_WARMUPS + FFN_REPEATS; ++repeat) {
        u16 *rows = input + ((repeat / 6) % (FFN_FIXTURE_ROWS - FFN_BATCH_ROWS + 1)) * FFN_WIDTH;
        for (u32 pass = 0; pass < 3; ++pass) {
            u32 mode = orders[repeat % 6][pass], width = 1U << mode;
            u64 started = now();
            for (u32 row = 0; row < FFN_BATCH_ROWS; row += width)
                if (!ffn_execute(&graphs[mode], rows + row * FFN_WIDTH, output[mode] + row * FFN_WIDTH)) return 0;
            if (repeat >= FFN_WARMUPS) times[repeat - FFN_WARMUPS][mode] = now() - started;
        }
        u64 hashes[FFN_BATCH_ROWS];
        for (u32 row = 0; row < FFN_BATCH_ROWS; ++row) {
            hashes[row] = fingerprint(output[0] + row * FFN_WIDTH, FFN_WIDTH * sizeof(u16));
            for (u32 previous = 0; previous < row; ++previous)
                if (hashes[row] == hashes[previous]) {
                    text("FFN serial outputs do not distinguish the input rows\n"); return 0;
                }
        }
        for (u32 i = 0; i < FFN_BATCH_ROWS * FFN_WIDTH; ++i) {
            if ((output[0][i] & 0x7c00U) == 0x7c00U || (output[1][i] & 0x7c00U) == 0x7c00U ||
                (output[2][i] & 0x7c00U) == 0x7c00U) {
                text("Nonfinite FFN output\n"); return 0;
            }
            differences[0] += output[0][i] != output[1][i];
            differences[1] += output[0][i] != output[2][i];
        }
    }
    for (u32 repeat = 0; repeat < FFN_REPEATS; ++repeat) {
        text("FFN four rows us:");
        for (u32 mode = 0; mode < 3; ++mode) {
            text(" "); number(times[repeat][mode] * 1000000U / (u64)frequency);
        }
        text("\n");
    }
    status("FFN compared values per batch width", (FFN_WARMUPS + FFN_REPEATS) * FFN_BATCH_ROWS * FFN_WIDTH);
    status("FFN two-row differing FP16 values", differences[0]);
    status("FFN four-row differing FP16 values", differences[1]);
    return !differences[0] && !differences[1];
}

static int ffn_benchmark(const QnnInterfaceV2 *api, QnnContextHandle context, GemmaBlockHost host) {
    static FfnGraph graphs[3];
    static u16 input[FFN_FIXTURE_ROWS * FFN_WIDTH];
    if (bits != 8 || layer == 34) { text("FFN benchmark requires a W8 layer binding\n"); return 0; }
    for (u32 step = 0; step < 2; ++step) {
        u32 bytes = 0;
        const float *source = fixture("pre-mlp-rmsnorm", step, &bytes);
        if (!source || bytes != 3 * FFN_WIDTH * sizeof(*source)) {
            text("Invalid W8 pre-MLP fixture\n"); return 0;
        }
        for (u32 i = 0; i < 3 * FFN_WIDTH; ++i)
            input[step * 3 * FFN_WIDTH + i] = half(source[i]);
    }
    if (!ffn_graph_build(&graphs[0], api, context, host, 1, "ffn_single") ||
        !ffn_graph_build(&graphs[1], api, context, host, 2, "ffn_paired") ||
        !ffn_graph_build(&graphs[2], api, context, host, 4, "ffn_quad")) return 0;
    GemmaPower power = {0};
    int ok = gemma_power_init(&power, api) && gemma_power_begin(&power);
    if (!ok) text("Cannot acquire W8 FFN performance vote\n");
    if (ok) ok = ffn_measure(graphs, input);
    return gemma_power_end(&power) && ok;
}
#endif

#if !defined(GEMMA_TRANSLATE) || defined(GEMMA_GUI)
#ifdef GEMMA_GUI
enum { FFN_WIDTH = GEMMA_TRANSLATEGEMMA_4B_HIDDEN_SIZE };
#endif
enum {
    LANE_CACHE = 512, LANE_HEAD = 256, LANE_KV_HEADS = 4, LANE_QUERY_HEADS = 8,
    LANE_VOCAB = GEMMA_TRANSLATEGEMMA_4B_VOCABULARY_SIZE,
    LANE_CACHE_VALUES = LANE_CACHE * LANE_HEAD * LANE_KV_HEADS,
    LANE_SHARED_BYTES = 8 * LANE_CACHE_VALUES * sizeof(u16) + 24 * 4096,
    LANE_WARMUPS = 6, LANE_REPEATS = 36
};
enum {
    LANE_HIDDEN, LANE_POSITION, LANE_COS, LANE_SIN, LANE_MASK, LANE_PAST_K, LANE_PAST_V,
    LANE_CURRENT_K, LANE_CURRENT_V, LANE_RESULT, LANE_LOGITS, LANE_IO_COUNT
};
static const char *const lane_tensor_names[LANE_IO_COUNT] = {
    "input", "positions", "cos-table", "sin-table", "mask", "past-key", "past-value",
    "k-rope", "v-projection", "output", "logits"
};
typedef struct LaneIo {
    QnnTensor inputs[LANE_CURRENT_K], outputs[LANE_IO_COUNT - LANE_CURRENT_K];
    void *buffers[LANE_IO_COUNT];
    u8 *guards[LANE_IO_COUNT];
    QnnMemHandle past_handles[2];
    u32 lanes, output_count;
} LaneIo;

#ifndef GEMMA_TRANSLATE
__declspec(dllimport) void *GetCurrentProcess(void);
__declspec(dllimport) int GetProcessTimes(void *, u64 *, u64 *, u64 *, u64 *);

static int lane_cpu_time(u64 *cpu) {
    u64 created, exited, kernel, user;
    if (!GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user)) {
        text("Cannot measure lane process CPU time\n"); return 0;
    }
    *cpu = kernel + user;
    return 1;
}

static int lane_graph(GemmaBlock *graph, const QnnInterfaceV2 *api, QnnContextHandle context,
                      GemmaBlockHost host, u32 lanes, const char *name, int with_head) {
    u64 code = api->graph_create(context, name, 0, &graph->graph);
    if (code) { status(name, code); return 0; }
    graph->internal = 3;
    graph->independent_lanes = lanes > 1 ? lanes : 0;
    if (with_head) join(weight_prefix, "language_model.model.layers.33.", "");
    if (!gemma_block_build_shape(graph, api, context, host, 8, lanes, LANE_CACHE)) return 0;
    if (with_head) {
        join(weight_prefix, "language_model.model.", "");
        if (!gemma_block_decode_logits(graph)) return 0;
    }
    code = api->graph_finalize(graph->graph, 0, 0);
    if (code) status(name, code);
    return code == 0;
}

static int lane_bind(LaneIo *io, GemmaBlock *graph, QnnContextHandle context, i32 fd, u64 *offset, int with_head) {
    io->lanes = graph->tokens;
    u32 io_count = with_head ? LANE_IO_COUNT : LANE_LOGITS;
    io->output_count = io_count - LANE_CURRENT_K;
    for (u32 i = 0; i < io_count; ++i) {
        const char *name = lane_tensor_names[i];
        GemmaBlockTensor *entry = block_tensor(graph, name);
        QnnTensor *tensor = i < LANE_CURRENT_K ? &io->inputs[i] : &io->outputs[i - LANE_CURRENT_K];
        if (!entry || !entry->bytes ||
            entry->tensor.data.v1.type != (i < LANE_CURRENT_K ? QNN_TENSOR_TYPE_APP_WRITE : QNN_TENSOR_TYPE_APP_READ)) {
            text("Invalid lane tensor: "); text(name); text("\n"); return 0;
        }
        *tensor = entry->tensor;
        if (i >= LANE_PAST_K && i <= LANE_CURRENT_V) {
            if (!register_buffer(graph->api, context, tensor, name, fd, LANE_SHARED_BYTES, *offset, entry->bytes)) return 0;
            io->buffers[i] = shared + *offset;
            io->guards[i] = shared + *offset + entry->bytes;
            *offset += ((entry->bytes + 4095U) & ~4095ULL) + 4096;
            if (*offset > LANE_SHARED_BYTES) { text("Lane shared arena too small\n"); return 0; }
            memset(io->guards[i], 0xa5, 4096);
        } else {
            io->buffers[i] = allocate(0, entry->bytes);
            if (!io->buffers[i]) { text("Cannot allocate lane tensor\n"); return 0; }
            tensor->data.v1.memory.client_buffer.data = io->buffers[i];
            tensor->data.v1.memory.client_buffer.data_size = entry->bytes;
        }
    }
    return 1;
}

static const float *lane_fixture(const char *name, u32 step, u32 values) {
    u32 bytes = 0;
    const float *data = fixture(name, step, &bytes);
    if (data && bytes == values * sizeof(float)) return data;
    text("Invalid lane fixture: "); text(name); text("\n");
    return 0;
}

static const float *lane_prompt_fixture(const char *name, u32 values) {
    char path[80]; GemmaArtifactHeader header;
    join(path, "fixture/prompt/", name);
    const void *data = artifact(path, &header);
    if (data && header.kind == GEMMA_ARTIFACT_KIND_FIXTURE && header.payload_size == values * sizeof(float)) return data;
    text("Invalid lane prompt fixture: "); text(name); text("\n");
    return 0;
}
#endif

static void lane_set_mask(LaneIo *io, u32 lane, u32 position) {
    u16 *mask = (u16 *)io->buffers[LANE_MASK] + lane * LANE_QUERY_HEADS * (LANE_CACHE + 1);
    for (u32 head = 0; head < LANE_QUERY_HEADS; ++head)
        for (u32 slot = 0; slot <= LANE_CACHE; ++slot)
            mask[head * (LANE_CACHE + 1) + slot] = slot < position || slot == LANE_CACHE ? 0 : 0xfbffU;
}

#ifndef GEMMA_TRANSLATE
static void lane_set_row(LaneIo *io, u32 lane, u32 position, const float *hidden) {
    ((float *)io->buffers[LANE_POSITION])[lane] = (float)position;
    u16 *input = (u16 *)io->buffers[LANE_HIDDEN] + lane * FFN_WIDTH;
    for (u32 i = 0; i < FFN_WIDTH; ++i) input[i] = half(hidden[i]);
    lane_set_mask(io, lane, position);
}
#endif

static const u16 *lane_current(const LaneIo *io, u32 kind, u32 lane, u32 head) {
    u32 index = kind == LANE_CURRENT_K ? head * io->lanes + lane : lane * LANE_KV_HEADS + head;
    return (const u16 *)io->buffers[kind] + index * LANE_HEAD;
}

static u16 *lane_history(const LaneIo *io, u32 kind, u32 lane, u32 head) {
    return (u16 *)io->buffers[kind] + (lane * LANE_KV_HEADS + head) * LANE_CACHE * LANE_HEAD;
}

static void lane_rope(LaneIo *io, const float *cosine, const float *sine) {
    for (u32 i = 0; i < LANE_CACHE * 128; ++i) {
        ((u16 *)io->buffers[LANE_COS])[i] = half(cosine[i]);
        ((u16 *)io->buffers[LANE_SIN])[i] = half(sine[i]);
    }
}

#ifndef GEMMA_TRANSLATE
static void lane_seed_history(LaneIo *io, u32 lane, u32 sequence, u32 position,
                              const float *keys, const float *values, u32 history_rows) {
    for (u32 head = 0; head < LANE_KV_HEADS; ++head) {
        u16 *key = lane_history(io, LANE_PAST_K, lane, head), *value = lane_history(io, LANE_PAST_V, lane, head);
        for (u32 slot = 0; slot < position; ++slot) {
            u32 source = (head * history_rows + (slot + sequence) % history_rows) * LANE_HEAD;
            for (u32 i = 0; i < LANE_HEAD; ++i) {
                key[slot * LANE_HEAD + i] = half(keys[source + i]);
                value[slot * LANE_HEAD + i] = half(values[source + i]);
            }
        }
    }
}

static void lane_seed(LaneIo *io, u32 lane, u32 sequence, u32 position, const float *hidden,
                      const float *cosine, const float *sine, const float *keys, const float *values, u32 history_rows) {
    lane_rope(io, cosine, sine);
    lane_seed_history(io, lane, sequence, position, keys, values, history_rows);
    lane_set_row(io, lane, position, hidden + sequence * FFN_WIDTH);
}

static int lane_execute(const GemmaBlock *graph, LaneIo *io) {
    u64 code = graph->api->graph_execute(graph->graph, io->inputs, LANE_CURRENT_K, io->outputs,
                                         io->output_count, 0, 0);
    if (code) status("Lane graph execution", code);
    return code == 0;
}

static int lane_compare_values(const u16 *a, const u16 *b, u32 count, u32 *differences) {
    for (u32 i = 0; i < count; ++i) {
        if ((a[i] & 0x7c00U) == 0x7c00U || (b[i] & 0x7c00U) == 0x7c00U) {
            text("Nonfinite lane output\n"); return 0;
        }
        *differences += a[i] != b[i];
    }
    return 1;
}

static int lane_compare(const LaneIo *serial, const LaneIo *paired, u32 lane, u32 *differences) {
    for (u32 kind = LANE_CURRENT_K; kind <= LANE_CURRENT_V; ++kind)
        for (u32 head = 0; head < LANE_KV_HEADS; ++head)
            if (!lane_compare_values(lane_current(serial, kind, 0, head), lane_current(paired, kind, lane, head),
                                     LANE_HEAD, &differences[kind - LANE_CURRENT_K])) return 0;
    if (!lane_compare_values(serial->buffers[LANE_RESULT], (const u16 *)paired->buffers[LANE_RESULT] + lane * FFN_WIDTH,
                             FFN_WIDTH, &differences[2])) return 0;
    return !serial->buffers[LANE_LOGITS] ||
        lane_compare_values(serial->buffers[LANE_LOGITS], (const u16 *)paired->buffers[LANE_LOGITS] + lane * LANE_VOCAB,
                            LANE_VOCAB, &differences[3]);
}

static int lane_isolation(const GemmaBlock *graph, LaneIo *paired, const LaneIo *serial, const u32 *positions) {
    u16 *result = paired->buffers[LANE_RESULT];
    u16 baseline[2 * FFN_WIDTH];
    memcpy(baseline, result, sizeof(baseline));
    for (u32 changed = 0; changed < 2; ++changed) {
        u32 count = positions[changed] * LANE_HEAD;
        for (u32 kind = LANE_PAST_K; kind <= LANE_PAST_V; ++kind) {
            for (u32 head = 0; head < LANE_KV_HEADS; ++head) {
                u16 *history = lane_history(paired, kind, changed, head);
                for (u32 i = 0; i < count; ++i) history[i] = 0x4000U;
            }
            if (!lane_execute(graph, paired)) return 0;
            u32 differences[2] = {0};
            for (u32 lane = 0; lane < 2; ++lane)
                if (!lane_compare_values(baseline + lane * FFN_WIDTH, result + lane * FFN_WIDTH, FFN_WIDTH,
                                         &differences[lane])) return 0;
            if (!differences[changed] || differences[1 - changed]) { text("FAIL lane isolation\n"); return 0; }
            for (u32 head = 0; head < LANE_KV_HEADS; ++head)
                memcpy(lane_history(paired, kind, changed, head), lane_history(&serial[changed], kind, 0, head),
                       count * sizeof(u16));
        }
        for (u32 kind = LANE_PAST_K; kind <= LANE_PAST_V; ++kind)
            for (u32 head = 0; head < LANE_KV_HEADS; ++head) {
                u16 *slot = lane_history(paired, kind, changed, head) + count;
                for (u32 i = 0; i < LANE_HEAD; ++i) slot[i] = 0x4000U;
            }
        if (!lane_execute(graph, paired)) return 0;
        u32 differences = 0;
        if (!lane_compare_values(baseline, result, 2 * FFN_WIDTH, &differences) || differences) {
            text("FAIL lane history mask\n"); return 0;
        }
        for (u32 kind = LANE_PAST_K; kind <= LANE_PAST_V; ++kind)
            for (u32 head = 0; head < LANE_KV_HEADS; ++head)
                memset(lane_history(paired, kind, changed, head) + count, 0, LANE_HEAD * sizeof(u16));
    }
    if (!lane_execute(graph, paired)) return 0;
    u32 differences = 0;
    if (!lane_compare_values(baseline, result, 2 * FFN_WIDTH, &differences) || differences) {
        text("FAIL lane cache restoration\n"); return 0;
    }
    text("PASS bidirectional lane cache isolation and restoration\n");
    return 1;
}

#endif
static void lane_append(LaneIo *io, u32 lane, u32 position) {
    for (u32 head = 0; head < LANE_KV_HEADS; ++head)
        for (u32 kind = 0; kind < 2; ++kind)
            memcpy(lane_history(io, LANE_PAST_K + kind, lane, head) + position * LANE_HEAD,
                   lane_current(io, LANE_CURRENT_K + kind, lane, head), LANE_HEAD * sizeof(u16));
}
#ifndef GEMMA_TRANSLATE
static void lane_advance(LaneIo *io, u32 lane, u32 position, const float *next) {
    lane_append(io, lane, position);
    lane_set_row(io, lane, position + 1, next);
}

static int lane_measure(GemmaBlock *graphs, LaneIo *io, const u32 *positions, const float *hidden) {
    u64 times[LANE_REPEATS][2], cpu[2] = {0};
    u32 differences[4] = {0};
    if (!lane_execute(&graphs[0], &io[0]) || !lane_execute(&graphs[0], &io[1]) ||
        !lane_execute(&graphs[1], &io[2]) || !lane_isolation(&graphs[1], &io[2], io, positions)) return 0;
    for (u32 lane = 0; lane < 2; ++lane) {
        if (!lane_compare(&io[lane], &io[2], lane, differences)) return 0;
        lane_advance(&io[lane], 0, positions[lane], hidden + (lane + 1) * FFN_WIDTH);
        lane_advance(&io[2], lane, positions[lane], hidden + (lane + 1) * FFN_WIDTH);
    }
    u32 cached_first_step_differences = differences[0] + differences[1] + differences[2] + differences[3];
    for (u32 repeat = 0; repeat < LANE_WARMUPS + LANE_REPEATS; ++repeat) {
        for (u32 pass = 0; pass < 2; ++pass) {
            u32 mode = (pass + repeat) % 2, measured = repeat >= LANE_WARMUPS;
            u64 cpu_before, cpu_after;
            if (measured && !lane_cpu_time(&cpu_before)) return 0;
            u64 started = now();
            if (mode ? !lane_execute(&graphs[1], &io[2]) :
                (!lane_execute(&graphs[0], &io[0]) || !lane_execute(&graphs[0], &io[1]))) return 0;
            u64 elapsed = now() - started;
            if (measured) {
                if (!lane_cpu_time(&cpu_after)) return 0;
                times[repeat - LANE_WARMUPS][mode] = elapsed;
                cpu[mode] += cpu_after - cpu_before;
            }
        }
        for (u32 lane = 0; lane < 2; ++lane)
            if (!lane_compare(&io[lane], &io[2], lane, differences)) return 0;
    }
    for (u32 i = 0; i < 3; ++i)
        for (u32 j = LANE_PAST_K; j <= LANE_CURRENT_V; ++j)
            for (u32 byte = 0; byte < 4096; ++byte)
                if (io[i].guards[j][byte] != 0xa5U) { text("FAIL lane buffer guard\n"); return 0; }
    for (u32 repeat = 0; repeat < LANE_REPEATS; ++repeat) {
        text("Lane pair us: "); number(times[repeat][0] * 1000000U / (u64)frequency);
        text(" "); number(times[repeat][1] * 1000000U / (u64)frequency); text("\n");
    }
    status("Lane serial CPU us", cpu[0] / 10);
    status("Lane paired CPU us", cpu[1] / 10);
    status("Lane first-step differing values", cached_first_step_differences);
    status("Lane compared FP16 values", (1 + LANE_WARMUPS + LANE_REPEATS) * 2 * (FFN_WIDTH + 2 * LANE_KV_HEADS * LANE_HEAD));
    status("Lane differing key values", differences[0]);
    status("Lane differing value values", differences[1]);
    status("Lane differing hidden values", differences[2]);
    if (io[2].buffers[LANE_LOGITS]) {
        status("Lane compared logits", (1 + LANE_WARMUPS + LANE_REPEATS) * 2U * LANE_VOCAB);
        status("Lane differing logits", differences[3]);
    }
    return !differences[0] && !differences[1] && !differences[2] && !differences[3];
}

static int lane_benchmark(const QnnInterfaceV2 *api, QnnContextHandle context, GemmaBlockHost host, i32 fd, int with_head) {
    u32 history_rows = with_head ? 256 : 3, history_values = LANE_KV_HEADS * history_rows * LANE_HEAD;
    const float *cosine = with_head ? lane_prompt_fixture("local-cos", GEMMA_BLOCK_CACHE * 128) :
        lane_fixture("cos-table", 2, GEMMA_BLOCK_CACHE * 128);
    const float *sine = with_head ? lane_prompt_fixture("local-sin", GEMMA_BLOCK_CACHE * 128) :
        lane_fixture("sin-table", 2, GEMMA_BLOCK_CACHE * 128);
    const float *keys = with_head ? lane_prompt_fixture("layer-33/k-rope", history_values) : lane_fixture("k-rope", 0, history_values);
    const float *values = with_head ? lane_prompt_fixture("layer-33/v-projection", history_values) : lane_fixture("v-projection", 0, history_values);
    const float *hidden = with_head ? lane_prompt_fixture("input", 256 * FFN_WIDTH) : lane_fixture("input", 1, 3 * FFN_WIDTH);
    if (!cosine || !sine || !keys || !values || !hidden) return 0;
    static GemmaBlock graphs[2];
    LaneIo io[3] = {0};
    u64 offset = 0;
    if (!lane_graph(&graphs[0], api, context, host, 1, "lane_serial", with_head) ||
        !lane_graph(&graphs[1], api, context, host, 2, "lane_paired", with_head)) return 0;
    for (u32 i = 0; i < 3; ++i)
        if (!lane_bind(&io[i], &graphs[i == 2], context, fd, &offset, with_head)) return 0;
    if (with_head) hidden += 64 * FFN_WIDTH;
    const u32 positions[2] = {32, 113};
    for (u32 lane = 0; lane < 2; ++lane) {
        lane_seed(&io[lane], 0, lane, positions[lane], hidden, cosine, sine, keys, values, history_rows);
        lane_seed(&io[2], lane, lane, positions[lane], hidden, cosine, sine, keys, values, history_rows);
    }
    GemmaPower power = {0};
    int ok = gemma_power_init(&power, api) && gemma_power_begin(&power);
    if (!ok) text("Cannot acquire W8 lane performance vote\n");
    if (ok) ok = lane_measure(graphs, io, positions, hidden);
    return gemma_power_end(&power) && ok;
}
#endif
#endif

static void log_callback(const char *format, u32 level, u64 timestamp, va_list args) {
    (void)timestamp;
    if (level <= QNN_LOG_LEVEL_ERROR) {
        text("QNN: ");
        while (*format) {
            char character[2] = {*format++, 0};
            if (character[0] == '%') {
                u32 wide = 0;
                if (*format == 'l') { ++wide; ++format; if (*format == 'l') { ++wide; ++format; } }
                if (*format == 'd' || *format == 'i') {
                    long long value = wide == 2 ? va_arg(args, long long) : va_arg(args, int);
                    if (value < 0) { text("-"); number(0ULL - (u64)value); } else number((u64)value);
                } else if (*format == 'u' || *format == 'x') number(wide == 2 ? va_arg(args, u64) : va_arg(args, u32));
                else if (*format == 's') { const char *value = va_arg(args, const char *); text(value ? value : "(null)"); }
                else if (*format == 'c') { character[0] = (char)va_arg(args, int); text(character); }
                else { text("%"); if (*format) { character[0] = *format; text(character); } }
                if (*format) ++format;
            } else text(character);
        }
        text("\n");
    }
}

static int position_regression(const QnnInterfaceV2 *api, QnnContextHandle context, GemmaBlockHost host) {
    QnnTensor inputs[16], outputs[6];
    GemmaBlock *blocks[2] = {&block, &prompt_blocks[1]};
    GemmaArtifactHeader header;
    u32 inputs_used = 0, outputs_used = 0, block_index, index, step;
    u64 code, previous_key = 0;
    const float *embedding = artifact("fixture/prompt/input", &header);
    if (!embedding || header.payload_size != 256U * 2560U * 4U) return 0;
    join(weight_prefix, "language_model.model.layers.0.", "");
    code = api->graph_create(context, "gemma_position_regression", 0, &block.graph);
    if (code) return 0;
    for (block_index = 0; block_index < 2; ++block_index) {
        GemmaBlock *current = blocks[block_index];
        current->graph = block.graph; current->internal = 2;
        join(current->prefix, block_index ? "second." : "first.", "");
        if (block_index) current->shared_inputs[0] = &block.tensors[1].tensor;
        if (!gemma_block_build_shape(current, api, context, host, 4, 128, 512)) return 0;
    }
    code = api->graph_finalize(block.graph, 0, 0);
    if (code) { status("position regression finalize", code); return 0; }
    for (block_index = 0; block_index < 2; ++block_index) {
        GemmaBlock *current = blocks[block_index];
        for (index = 0; index < current->count; ++index) {
            GemmaBlockTensor *entry = &current->tensors[index];
            const char *name = entry->name + length(current->prefix);
            u32 element;
            if (entry->borrowed || (entry->tensor.data.v1.type != QNN_TENSOR_TYPE_APP_WRITE &&
                entry->tensor.data.v1.type != QNN_TENSOR_TYPE_APP_READ)) continue;
            entry->buffer = allocate(0, entry->bytes); if (!entry->buffer) return 0;
            entry->tensor.data.v1.memory.client_buffer.data = entry->buffer;
            entry->tensor.data.v1.memory.client_buffer.data_size = entry->bytes;
            if (equal(name, "input")) for (element = 0; element < 128 * 2560; ++element)
                ((u16 *)entry->buffer)[element] = half(embedding[element]);
            if (equal(name, "cos-table") || equal(name, "sin-table")) {
                const float *table = artifact(equal(name, "cos-table") ? "fixture/prompt/local-cos" : "fixture/prompt/local-sin", &header);
                if (!table || header.payload_size != 2048U * 128U * 4U) return 0;
                for (element = 0; element < 512 * 128; ++element) ((u16 *)entry->buffer)[element] = half(table[element]);
            }
            if (entry->tensor.data.v1.type == QNN_TENSOR_TYPE_APP_WRITE) {
                if (inputs_used == 16) return 0;
                inputs[inputs_used++] = entry->tensor;
            } else {
                if (outputs_used == 6) return 0;
                outputs[outputs_used++] = entry->tensor;
            }
        }
    }
    if (inputs_used != 13 || outputs_used != 6 || !blocks[1]->tensors[1].borrowed ||
        blocks[1]->tensors[1].tensor.data.v1.id != block.tensors[1].tensor.data.v1.id) return 0;
    for (step = 0; step < 2; ++step) {
        float *positions = find_tensor("positions")->buffer;
        u64 key_hash;
        for (index = 0; index < 128; ++index) positions[index] = step * 128 + index;
        code = api->graph_execute(block.graph, inputs, inputs_used, outputs, outputs_used, 0, 0);
        if (code) { status("position regression execute", code); return 0; }
        for (index = 0; index < 3; ++index) {
            QnnClientBuffer *first = &outputs[index].data.v1.memory.client_buffer;
            QnnClientBuffer *second = &outputs[index + 3].data.v1.memory.client_buffer;
            u32 element;
            if (first->data_size != second->data_size) return 0;
            for (element = 0; element < first->data_size / 2; ++element) {
                u16 actual = ((const u16 *)first->data)[element];
                if ((actual & 0x7c00U) == 0x7c00U || actual != ((const u16 *)second->data)[element]) return 0;
            }
        }
        key_hash = fingerprint(find_tensor("k-rope")->buffer, 4 * 128 * 256 * 2);
        {
            const u16 *normalized = find_tensor("k-rmsnorm")->buffer;
            const u16 *rotated = find_tensor("k-rope")->buffer;
            const u16 *cosine = find_tensor("cos-table")->buffer, *sine = find_tensor("sin-table")->buffer;
            double error_sum = 0, reference_sum = 0;
            for (index = 0; index < 4 * 128 * 256; ++index) {
                u32 column = index % 256, token = (index / 256) % 128;
                float other = gemma_numeric_f16(normalized[index - column + (column + 128) % 256]);
                float expected = gemma_numeric_f16(half(gemma_numeric_f16(normalized[index]) * gemma_numeric_f16(cosine[(u32)positions[token] * 128 + column % 128]))) +
                    gemma_numeric_f16(half((column < 128 ? -other : other) * gemma_numeric_f16(sine[(u32)positions[token] * 128 + column % 128])));
                float error;
                expected = gemma_numeric_f16(half(expected));
                error = gemma_numeric_f16(rotated[index]) - expected;
                error_sum += (double)error * error; reference_sum += (double)expected * expected;
            }
            status("RoPE primitive relative MSE ppm", (u64)(1e6 * error_sum / (reference_sum + 1e-20)));
            if (error_sum > 0.000625 * reference_sum + 0.000001 * 4 * 128 * 256) return 0;
        }
        if (step && key_hash == previous_key) return 0;
        previous_key = key_hash;
    }
    text("PASS shared-position two-block regression\n");
    return 1;
}

static const char *prompt_graph_name = "gemma_prompt";
static int prompt_bundle;
static u32 prompt_layer_begin, prompt_layer_end = 34;
static const u32 partition_bounds[] = {0, 12, 24, 34};
static const char *partition_graphs[3][2] = {
    {"gemma_prompt_p0", "gemma_decode_p0"}, {"gemma_prompt_p1", "gemma_decode_p1"},
    {"gemma_prompt_p2", "gemma_decode_p2"}
};
static const char *partition_suffixes[] = {".part-0.bundle.context", ".part-1.bundle.context", ".part-2.bundle.context"};
static int prompt_partitioned;
static u32 prompt_partition;

static void partition_scope(u32 index) {
    prompt_partition = index;
    prompt_layer_begin = prompt_partitioned ? partition_bounds[index] : 0;
    prompt_layer_end = prompt_partitioned ? partition_bounds[index + 1] : 34;
}

static u32 partition_for_layer(u32 index) {
    return !prompt_partitioned || index < 12 ? 0 : index < 24 ? 1 : 2;
}

static const char *bundle_graph_name(u32 decode) {
    return prompt_partitioned ? partition_graphs[prompt_partition][decode] : decode ? "gemma_decode" : "gemma_prompt";
}

static const char *bundle_suffix(void) {
    return prompt_partitioned ? partition_suffixes[prompt_partition] : ".bundle.context";
}

static int prompt_build(const QnnInterfaceV2 *api, QnnContextHandle context, GemmaBlockHost host, u32 bucket, int independent) {
    QnnGraphHandle graph = 0; u32 index; u64 started = now(), code;
    code = api->graph_create(context, prompt_graph_name, 0, &graph);
    status("prompt graphCreate", code); if (code) return 0;
    for (index = prompt_layer_begin; index < prompt_layer_end; ++index) {
        GemmaBlock *current = &prompt_blocks[index];
        char suffix[8] = {(char)('0' + index / 10), (char)('0' + index % 10), '.', 0};
        char layer_text[8];
        join(layer_text, index < 10 ? suffix + 1 : suffix, "");
        join(weight_prefix, "language_model.model.layers.", layer_text);
        join(current->prefix, "layer-", suffix);
        current->graph = graph; current->internal = index + 1 == prompt_layer_end && prompt_layer_end != 34 ? 3 : 1;
        current->independent_lanes = independent ? prompt_rows : 0;
        if (index != prompt_layer_begin && index != prompt_layer_begin + 5) {
            u32 owner = prompt_layer_begin + ((index + 1) % 6 ? 0 : 5), tensor_index;
            static const char *names[4] = {"positions", "cos-table", "sin-table", "mask"};
            for (tensor_index = 0; tensor_index < prompt_blocks[owner].count; ++tensor_index) {
                GemmaBlockTensor *entry = &prompt_blocks[owner].tensors[tensor_index]; u32 shared_index;
                for (shared_index = 0; shared_index < 4; ++shared_index)
                    if (equal(entry->name + 9, names[shared_index])) current->shared_inputs[shared_index] = &entry->tensor;
            }
        }
        if (index != prompt_layer_begin) {
            current->shared_inputs[0] = &prompt_blocks[prompt_layer_begin].tensors[1].tensor;
            current->hidden_input = &prompt_blocks[index - 1].tensors[prompt_blocks[index - 1].count - 1].tensor;
        }
        if (!gemma_block_build_shape(current, api, context, host, bits, prompt_rows, bucket)) return 0;
        status("prompt layer built", index);
    }
    join(weight_prefix, "language_model.model.", "");
    if (prompt_layer_end == 34 &&
        !(independent ? gemma_block_decode_logits(&prompt_blocks[33]) : gemma_block_logits(&prompt_blocks[33]))) return 0;
    timing("prompt construction us", started);
    started = now(); code = api->graph_finalize(graph, 0, 0);
    status("prompt graphFinalize", code); timing("prompt finalization us", started);
    return code == 0;
}

#if !defined(GEMMA_TRANSLATE) || defined(GEMMA_GUI)
enum {
    PROBE_FIRST_LAYER = 24, PROBE_LAYERS = GEMMA_TRANSLATEGEMMA_4B_DECODER_LAYERS - PROBE_FIRST_LAYER,
    PROBE_GLOBAL_OWNER = 5, PROBE_FIXTURE_ROWS = 256,
    PROBE_LAYER_BYTES = 4 * LANE_CACHE_VALUES * sizeof(u16) + 16 * 4096,
    PROBE_SHARED_BYTES = PROBE_LAYERS * PROBE_LAYER_BYTES,
    RESIDENT_SHARED_BYTES = GEMMA_TRANSLATEGEMMA_4B_DECODER_LAYERS * PROBE_LAYER_BYTES
};
typedef struct ProbeGraph {
    QnnGraphHandle graph;
    QnnTensor inputs[32], outputs[25];
    u32 dimensions[32 + 25][4];
    char names[32 + 25][80];
    u32 input_count, output_count;
} ProbeGraph;
typedef struct PartitionProbe {
    LaneIo layers[GEMMA_TRANSLATEGEMMA_4B_DECODER_LAYERS];
    ProbeGraph graphs[3];
    u32 first_partition, arms;
} PartitionProbe;

static int partition_probe_bind(PartitionProbe *probe, const QnnInterfaceV2 *api, QnnContextHandle context,
                                i32 fd, u64 *offset, u64 bytes, u32 width, u32 partition,
                                const PartitionProbe *paired, u32 lane) {
    u32 begin = partition_bounds[partition], end = partition_bounds[partition + 1];
    ProbeGraph *graph = &probe->graphs[partition];
    graph->graph = prompt_blocks[begin].graph;
    for (u32 index = begin; index < end; ++index) {
        GemmaBlock *layer_block = &prompt_blocks[index];
        LaneIo *io = &probe->layers[index];
        io->lanes = width;
        for (u32 j = 0; j < layer_block->count; ++j) {
            GemmaBlockTensor *entry = &layer_block->tensors[j];
            u32 type = entry->tensor.data.v1.type;
            if (entry->borrowed || (type != QNN_TENSOR_TYPE_APP_WRITE && type != QNN_TENSOR_TYPE_APP_READ)) continue;
            const char *name = entry->name + 9;
            u32 kind = 0;
            while (kind < LANE_IO_COUNT && !equal(name, lane_tensor_names[kind])) ++kind;
            if (!entry->bytes || (kind == LANE_IO_COUNT && !equal(name, "last-token"))) {
                text("Unexpected partition tensor: "); text(name); text("\n"); return 0;
            }
            QnnTensor *tensor;
            u32 slot;
            if (type == QNN_TENSOR_TYPE_APP_WRITE) {
                if (graph->input_count == sizeof(graph->inputs) / sizeof(*graph->inputs)) {
                    text("Partition input table full\n"); return 0;
                }
                slot = graph->input_count;
                tensor = &graph->inputs[graph->input_count++];
            } else {
                if (graph->output_count == sizeof(graph->outputs) / sizeof(*graph->outputs)) {
                    text("Partition output table full\n"); return 0;
                }
                slot = sizeof(graph->inputs) / sizeof(*graph->inputs) + graph->output_count;
                tensor = &graph->outputs[graph->output_count++];
            }
            *tensor = entry->tensor;
            // Binding the other width replaces prompt_blocks; live descriptors own their shapes and names.
            memcpy(graph->dimensions[slot], entry->dimensions, sizeof(entry->dimensions));
            memcpy(graph->names[slot], entry->name, sizeof(entry->name));
            tensor->data.v1.dimensions = graph->dimensions[slot];
            tensor->data.v1.name = graph->names[slot];
            void *buffer;
            if (paired && (kind == LANE_PAST_K || kind == LANE_PAST_V)) {
                if (!paired->layers[index].buffers[kind]) { text("Missing paired cache for serial binding\n"); return 0; }
                u8 *alias = (u8 *)paired->layers[index].buffers[kind] + lane * LANE_CACHE_VALUES * sizeof(u16);
                if (!register_buffer(api, context, tensor, name, fd, bytes, (u64)(alias - shared), entry->bytes)) return 0;
                buffer = alias;
            } else if (kind >= LANE_PAST_K && kind <= LANE_CURRENT_V) {
                u64 next = *offset + ((entry->bytes + 4095U) & ~4095ULL) + 4096;
                if (next > bytes) { text("Partition shared arena exhausted\n"); return 0; }
                if (!register_buffer(api, context, tensor, name, fd, bytes, *offset, entry->bytes)) return 0;
                buffer = shared + *offset;
                io->guards[kind] = shared + *offset + entry->bytes;
                memset(io->guards[kind], 0xa5, 4096);
                *offset = next;
            } else {
                buffer = allocate(0, entry->bytes);
                if (!buffer) { text("Cannot allocate partition I/O\n"); return 0; }
                tensor->data.v1.memory.client_buffer.data = buffer;
                tensor->data.v1.memory.client_buffer.data_size = entry->bytes;
            }
            if (kind < LANE_IO_COUNT) io->buffers[kind] = buffer;
            if (kind == LANE_PAST_K || kind == LANE_PAST_V)
                io->past_handles[kind - LANE_PAST_K] = tensor->data.v1.memory.memory_handle;
        }
        for (u32 kind = LANE_PAST_K; kind <= LANE_CURRENT_V; ++kind)
            if (!io->buffers[kind]) { text("Missing partition KV view\n"); return 0; }
    }
    if (graph->input_count != 2 * (end - begin) + 8U + (partition == 2 && width == 1) ||
        graph->output_count != 2 * (end - begin) + 1U) {
        status("Partition input count", graph->input_count); status("Partition output count", graph->output_count);
        return 0;
    }
    return 1;
}

static int partition_probe_execute_arm(const QnnInterfaceV2 *api, PartitionProbe *probe, u32 width) {
    for (u32 partition = probe->first_partition; partition < 3; ++partition) {
        ProbeGraph *graph = &probe->graphs[partition];
        u64 code = api->graph_execute(graph->graph, graph->inputs, graph->input_count, graph->outputs,
                                      graph->output_count, 0, 0);
        if (code) { status("Partition execute", code); status("Failed probe partition", partition); return 0; }
        if (partition < 2) {
            u32 boundary = partition_bounds[partition + 1];
            memcpy(probe->layers[boundary].buffers[LANE_HIDDEN], probe->layers[boundary - 1].buffers[LANE_RESULT],
                   width * FFN_WIDTH * sizeof(u16));
        }
    }
    return 1;
}

#ifndef GEMMA_TRANSLATE
static int partition_probe_execute(const QnnInterfaceV2 *api, PartitionProbe *probes, u32 width) {
    for (u32 arm = 0; arm < probes[0].arms; ++arm)
        if (!partition_probe_execute_arm(api, &probes[arm], width)) return 0;
    return 1;
}

static int partition_probe_hash_arm(PartitionProbe *probe, u32 row, u8 digest[32]) {
    CryptoSha256Context hash;
    crypto_sha256_init(&hash);
    for (u32 index = partition_bounds[probe->first_partition]; index < GEMMA_TRANSLATEGEMMA_4B_DECODER_LAYERS; ++index)
        for (u32 kind = LANE_CURRENT_K; kind <= LANE_CURRENT_V; ++kind)
            for (u32 head = 0; head < LANE_KV_HEADS; ++head) {
                const u16 *data = lane_current(&probe->layers[index], kind, row, head);
                for (u32 i = 0; i < LANE_HEAD; ++i)
                    if ((data[i] & 0x7c00U) == 0x7c00U) { text("Nonfinite partition KV output\n"); return 0; }
                crypto_sha256_update(&hash, (const u8 *)data, LANE_HEAD * sizeof(u16));
            }
    const u16 *logits = (const u16 *)probe->layers[33].buffers[LANE_LOGITS] + row * LANE_VOCAB;
    for (u32 i = 0; i < LANE_VOCAB; ++i)
        if ((logits[i] & 0x7c00U) == 0x7c00U) { text("Nonfinite partition logit\n"); return 0; }
    crypto_sha256_update(&hash, (const u8 *)logits, LANE_VOCAB * sizeof(u16));
    crypto_sha256_final(&hash, digest);
    return 1;
}

static int partition_probe_hash(PartitionProbe *probes, u32 width, u32 lane, u8 digest[32]) {
    return partition_probe_hash_arm(&probes[lane / width], lane % width, digest);
}

static void partition_probe_log_hash(u32 step, u32 lane, const u8 digest[32]) {
    static const char digits[] = "0123456789abcdef";
    char output[65];
    for (u32 i = 0; i < 32; ++i) {
        output[2 * i] = digits[digest[i] >> 4]; output[2 * i + 1] = digits[digest[i] & 15];
    }
    output[64] = 0;
    text("Partition step "); number(step); text(" lane "); number(lane); text(": "); text(output); text("\n");
}

static int partition_digest_equal(const u8 *left, const u8 *right) {
    for (u32 i = 0; i < 32; ++i) if (left[i] != right[i]) return 0;
    return 1;
}

static int partition_probe_isolation(const QnnInterfaceV2 *api, PartitionProbe *probe, const u32 positions[2],
                                     const u8 baseline[2][32]) {
    u16 *saved = allocate(0, LANE_CACHE_VALUES * sizeof(u16));
    if (!saved) { text("Cannot allocate partition isolation scratch\n"); return 0; }
    for (u32 changed = 0; changed < 2; ++changed) {
        LaneIo *io = &probe->layers[changed ? 33 : partition_bounds[probe->first_partition]];
        u32 values = positions[changed] * LANE_HEAD;
        for (u32 kind = LANE_PAST_K; kind <= LANE_PAST_V; ++kind) {
            for (u32 head = 0; head < LANE_KV_HEADS; ++head) {
                u16 *history = lane_history(io, kind, changed, head);
                memcpy(saved + head * values, history, values * sizeof(u16));
                for (u32 i = 0; i < values; ++i) history[i] = 0x4000U;
            }
            if (!partition_probe_execute(api, probe, 2)) return 0;
            for (u32 lane = 0; lane < 2; ++lane) {
                u8 digest[32];
                if (!partition_probe_hash(probe, 2, lane, digest) ||
                    partition_digest_equal(digest, baseline[lane]) != (lane != changed)) {
                    text("FAIL partition lane isolation\n"); return 0;
                }
            }
            for (u32 head = 0; head < LANE_KV_HEADS; ++head)
                memcpy(lane_history(io, kind, changed, head), saved + head * values, values * sizeof(u16));
        }
    }
    if (!partition_probe_execute(api, probe, 2)) return 0;
    for (u32 lane = 0; lane < 2; ++lane) {
        u8 digest[32];
        if (!partition_probe_hash(probe, 2, lane, digest) || !partition_digest_equal(digest, baseline[lane])) {
            text("FAIL partition cache restoration\n"); return 0;
        }
    }
    text("PASS partition K/V isolation and restoration\n");
    return 1;
}

static void partition_probe_set_row(PartitionProbe *probe, u32 row, u32 position, const float *hidden) {
    for (u32 partition = probe->first_partition; partition < 3; ++partition) {
        u32 begin = partition_bounds[partition];
        lane_set_row(&probe->layers[begin], row, position, hidden);
        lane_set_mask(&probe->layers[begin + PROBE_GLOBAL_OWNER], row, position);
    }
}

static void partition_probe_rows(PartitionProbe *probes, u32 width, const u32 *positions, const float *hidden, u32 step) {
    for (u32 lane = 0; lane < probes[0].arms * width; ++lane) {
        PartitionProbe *probe = &probes[lane / width];
        u32 row = lane % width, position = positions[lane];
        if (step)
            for (u32 index = partition_bounds[probe->first_partition]; index < 34; ++index)
                lane_append(&probe->layers[index], row, position);
        partition_probe_set_row(probe, row, position + step, hidden + (lane * 2 + step) * FFN_WIDTH);
    }
}

static int partition_probe_measure(const QnnInterfaceV2 *api, PartitionProbe *probes, u32 width,
                                   const u32 *positions, const float *hidden) {
    u8 baseline[4][32];
    u32 rows = probes[0].arms * width;
    for (u32 step = 0; step < 2; ++step) {
        partition_probe_rows(probes, width, positions, hidden, step);
        if (!partition_probe_execute(api, probes, width)) return 0;
        for (u32 lane = 0; lane < rows; ++lane) {
            if (!partition_probe_hash(probes, width, lane, baseline[lane])) return 0;
            partition_probe_log_hash(step, lane, baseline[lane]);
        }
        if (!step && width == 2 && !partition_probe_isolation(api, probes, positions, baseline)) return 0;
    }
    for (u32 repeat = 0; repeat < LANE_WARMUPS; ++repeat)
        if (!partition_probe_execute(api, probes, width)) return 0;
    u64 times[LANE_REPEATS], cpu_before, cpu_after;
    if (!lane_cpu_time(&cpu_before)) return 0;
    for (u32 repeat = 0; repeat < LANE_REPEATS; ++repeat) {
        u64 started = now();
        if (!partition_probe_execute(api, probes, width)) return 0;
        times[repeat] = now() - started;
    }
    if (!lane_cpu_time(&cpu_after)) return 0;
    for (u32 lane = 0; lane < rows; ++lane) {
        u8 digest[32];
        if (!partition_probe_hash(probes, width, lane, digest) || !partition_digest_equal(digest, baseline[lane])) {
            text("FAIL partition warm replay digest\n"); return 0;
        }
    }
    for (u32 arm = 0; arm < probes[0].arms; ++arm)
        for (u32 index = partition_bounds[probes[arm].first_partition]; index < 34; ++index)
            for (u32 kind = LANE_PAST_K; kind <= LANE_CURRENT_V; ++kind)
                for (u32 i = 0; i < 4096; ++i)
                    if (probes[arm].layers[index].guards[kind][i] != 0xa5U) { text("FAIL partition buffer guard\n"); return 0; }
    for (u32 repeat = 0; repeat < LANE_REPEATS; ++repeat)
        status(rows == 4 ? "Partition four rows us" : "Partition two rows us", times[repeat] * 1000000U / (u64)frequency);
    status("Partition host CPU us", (cpu_after - cpu_before) / 10);
    text("PASS partition carry, finite outputs, replay and buffer guards\n");
    return 1;
}

static int partition_probe_seed(PartitionProbe *probes, u32 width, const u32 *positions, int histories) {
    for (u32 layer_index = partition_bounds[probes[0].first_partition]; histories && layer_index < 34; ++layer_index) {
        char path[48], stem[16], digits[] = {(char)('0' + layer_index / 10), (char)('0' + layer_index % 10), '/', 0};
        join(stem, "layer-", layer_index < 10 ? digits + 1 : digits);
        join(path, stem, "k-rope");
        const float *keys = lane_prompt_fixture(path, LANE_KV_HEADS * PROBE_FIXTURE_ROWS * LANE_HEAD);
        join(path, stem, "v-projection");
        const float *values = lane_prompt_fixture(path, LANE_KV_HEADS * PROBE_FIXTURE_ROWS * LANE_HEAD);
        if (!keys || !values) return 0;
        for (u32 lane = 0; lane < probes[0].arms * width; ++lane)
            lane_seed_history(&probes[lane / width].layers[layer_index], lane % width, lane,
                              positions[lane], keys, values, PROBE_FIXTURE_ROWS);
    }
    for (u32 kind = 0; kind < 2; ++kind) {
        const float *cosine = lane_prompt_fixture(kind ? "global-cos" : "local-cos", GEMMA_BLOCK_CACHE * 128);
        const float *sine = lane_prompt_fixture(kind ? "global-sin" : "local-sin", GEMMA_BLOCK_CACHE * 128);
        if (!cosine || !sine) return 0;
        for (u32 arm = 0; arm < probes[0].arms; ++arm)
            for (u32 partition = probes[0].first_partition; partition < 3; ++partition)
                lane_rope(&probes[arm].layers[partition_bounds[partition] + kind * PROBE_GLOBAL_OWNER], cosine, sine);
    }
    return 1;
}

static int partition_probe_seed_and_measure(const QnnInterfaceV2 *api, PartitionProbe *probes, u32 width) {
    const float *hidden = lane_prompt_fixture("input", PROBE_FIXTURE_ROWS * FFN_WIDTH);
    const u32 positions[] = {32, 113, 49, 83};
    if (!hidden || !partition_probe_seed(probes, width, positions, 1)) return 0;
    GemmaPower power = {0};
    int ok = gemma_power_init(&power, api) && gemma_power_begin(&power);
    if (ok) ok = partition_probe_measure(api, probes, width, positions, hidden + 64 * FFN_WIDTH);
    else text("Cannot acquire W8 partition performance vote\n");
    return gemma_power_end(&power) && ok;
}

static int partition_probe_replay(const QnnInterfaceV2 *api, QnnContextHandle context, i32 fd, u32 width) {
    static PartitionProbe probes[2];
    probes[0].arms = 3 - width;
    u64 offset = 0;
    for (u32 arm = 0; arm < 3 - width; ++arm) {
        probes[arm].first_partition = 2;
        if (!partition_probe_bind(&probes[arm], api, context, fd, &offset, PROBE_SHARED_BYTES, width, 2, 0, 0)) return 0;
    }
    return partition_probe_seed_and_measure(api, probes, width);
}

static int partition_probe_run(const QnnInterfaceV2 *api, QnnContextHandle context, GemmaBlockHost host, i32 fd, u32 width) {
    prompt_layer_begin = PROBE_FIRST_LAYER; prompt_layer_end = PROBE_FIRST_LAYER + PROBE_LAYERS;
    prompt_rows = width; prompt_graph_name = "gemma_partition_probe";
    status("Partition probe width", width);
    if (!prompt_build(api, context, host, LANE_CACHE, width == 2)) return 0;
    while (allocation_count)
        if (!VirtualFree(allocations[--allocation_count], 0, 0x8000U)) { text("Cannot release partition construction buffers\n"); return 0; }
    return partition_probe_replay(api, context, fd, width);
}
#endif
#endif

typedef struct PromptIo {
    u32 layer, id, type, dtype, rank, dimensions[4];
    char name[80];
} PromptIo;
typedef struct PromptHeader {
    u32 magic, version, bucket, tokens, bits, count;
    QnnApiVersion qnn;
    u64 binary_size;
    char repository[64], revision[48], graph[32];
    PromptIo io[320];
    u8 digest[32];
} PromptHeader;
static PromptHeader prompt_header;
static QnnTensor prompt_inputs[256], prompt_outputs[80];
static u32 prompt_input_count, prompt_output_count;
static const float *prompt_expected_key[34], *prompt_expected_value[34], *prompt_embedding, *prompt_logits[2];
static u64 prompt_shared_bytes;

static GemmaBlockTensor *prompt_tensor(u32 layer_index, const char *name) {
    u32 begin = partition_bounds[partition_for_layer(layer_index)];
    if (equal(name, "positions")) layer_index = begin;
    else if (equal(name, "cos-table") || equal(name, "sin-table") || equal(name, "mask"))
        layer_index = begin + ((layer_index + 1) % 6 ? 0 : 5);
    GemmaBlock *current = &prompt_blocks[layer_index]; u32 index;
    for (index = 0; index < current->count; ++index)
        if (equal(current->tensors[index].name + 9, name)) return &current->tensors[index];
    return 0;
}

static int transfer_file(void *file, void *buffer, u64 bytes, int write) {
    u64 offset = 0;
    while (offset < bytes) {
        u32 count = bytes - offset > 1048576 ? 1048576 : (u32)(bytes - offset), transferred = 0;
        int ok = write ? WriteFile(file, (u8 *)buffer + offset, count, &transferred, 0) :
                         ReadFile(file, (u8 *)buffer + offset, count, &transferred, 0);
        if (!ok || !transferred) return 0;
        offset += transferred;
    }
    return 1;
}

static void prompt_digest(PromptHeader *header, void *binary, u8 digest[32]) {
    CryptoSha256Context hash;
    crypto_sha256_init(&hash);
    crypto_sha256_update(&hash, (const u8 *)header, __builtin_offsetof(PromptHeader, digest));
    crypto_sha256_update(&hash, binary, header->binary_size);
    crypto_sha256_final(&hash, digest);
}

static int prompt_io_schema(u32 layer_index, u32 kind, u32 bucket, PromptIo *entry) {
    static const char *names[] = {"input", "positions", "cos-table", "sin-table", "mask",
        "past-key", "past-value", "k-rope", "v-projection", "last-token", "logits", "selected-token", "finite-logits", "output"};
    char prefix[] = "layer-00.";
    if (layer_index < prompt_layer_begin || layer_index >= prompt_layer_end || kind >= 14 ||
        (kind < 2 && layer_index != prompt_layer_begin) ||
        (kind >= 2 && kind <= 4 && layer_index != prompt_layer_begin && layer_index != prompt_layer_begin + 5) ||
        (kind >= 9 && kind <= 12 && layer_index != 33) ||
        (kind == 13 && (prompt_layer_end == 34 || layer_index + 1 != prompt_layer_end))) return 0;
    memset(entry, 0, sizeof(*entry));
    prefix[6] = (char)('0' + layer_index / 10); prefix[7] = (char)('0' + layer_index % 10);
    join(entry->name, prefix, names[kind]); entry->layer = layer_index;
    entry->type = kind == 7 || kind == 8 || kind >= 10 ? QNN_TENSOR_TYPE_APP_READ : QNN_TENSOR_TYPE_APP_WRITE;
    entry->dtype = kind == 1 || kind == 9 ? QNN_DATATYPE_FLOAT_32 : QNN_DATATYPE_FLOAT_16;
    entry->rank = 2;
    if (kind == 0) { entry->dimensions[0] = 128; entry->dimensions[1] = 2560; }
    else if (kind == 1) { entry->dimensions[0] = 1; entry->dimensions[1] = 128; }
    else if (kind <= 3) { entry->dimensions[0] = bucket; entry->dimensions[1] = 128; }
    else if (kind == 4) { entry->rank = 3; entry->dimensions[0] = 8; entry->dimensions[1] = 128; entry->dimensions[2] = bucket + 128; }
    else if (kind <= 6) { entry->rank = 3; entry->dimensions[0] = 4; entry->dimensions[1] = bucket; entry->dimensions[2] = 256; }
    else if (kind == 7) { entry->rank = 4; entry->dimensions[0] = 1; entry->dimensions[1] = 4; entry->dimensions[2] = 128; entry->dimensions[3] = 256; }
    else if (kind == 8) { entry->rank = 3; entry->dimensions[0] = 4; entry->dimensions[1] = 128; entry->dimensions[2] = 256; }
    else if (kind == 9) { entry->rank = 1; entry->dimensions[0] = 1; }
    else { entry->dimensions[0] = 1; entry->dimensions[1] = 262208; }
    if (kind == 0) entry->dimensions[0] = prompt_rows;
    if (kind == 1 || kind == 4 || kind == 8) entry->dimensions[1] = prompt_rows;
    if (kind == 4) entry->dimensions[2] = bucket + prompt_rows;
    if (kind == 7) entry->dimensions[2] = prompt_rows;
    if (kind == 11 || kind == 12) {
        memset(entry->dimensions, 0, sizeof(entry->dimensions));
        entry->rank = 1; entry->dimensions[0] = 1;
        if (kind == 11) entry->dtype = QNN_DATATYPE_INT_32;
    }
    if (kind == 13) { entry->dimensions[0] = prompt_rows; entry->dimensions[1] = 2560; }
    if (prompt_rows == 2 || prompt_rows == 4) {
        if (kind == 4) {
            entry->dimensions[0] = 8 * prompt_rows; entry->dimensions[1] = 1; entry->dimensions[2] = bucket + 1;
        } else if (kind == 5 || kind == 6) entry->dimensions[0] = 4 * prompt_rows;
        else if (kind == 8) { entry->dimensions[0] = 4 * prompt_rows; entry->dimensions[1] = 1; }
        else if (kind == 10) entry->dimensions[0] = prompt_rows;
        else if (kind == 9) return 0;
    }
    return 1;
}

static int prompt_header_valid(const PromptHeader *header, u32 bucket, u64 file_size) {
    u32 index, previous, layer_index, kind, dimension, expected_count = 0;
    PromptIo expected;
    if ((bucket != 512 && bucket != 1024 && bucket != 2048) || header->magic != 0x37504d47 ||
        (prompt_rows == 2 || prompt_rows == 4 ? header->version != 6 : (header->version != 4 && header->version != 5)) ||
        header->bucket != bucket || header->tokens != prompt_rows ||
        (bits != 4 && bits != 8) || header->bits != bits ||
        header->count > 320 || !header->binary_size || header->binary_size > 8589934592ULL ||
        file_size != sizeof(*header) + header->binary_size || header->repository[63] || header->revision[47] || header->graph[31] ||
        !equal(header->repository, gemma_model_translategemma_4b()->repository) ||
        !equal(header->revision, gemma_model_translategemma_4b()->revision) || !equal(header->graph, prompt_graph_name)) return 0;
    for (index = 0; index < sizeof(runtime_version); ++index)
        if (((const u8 *)&header->qnn)[index] != ((const u8 *)&runtime_version)[index]) return 0;
    for (index = 0; index < header->count; ++index) {
        if (header->io[index].name[79]) return 0;
        for (previous = 0; previous < index; ++previous)
            if (header->io[index].id == header->io[previous].id || equal(header->io[index].name, header->io[previous].name)) return 0;
    }
    for (layer_index = 0; layer_index < 34; ++layer_index) for (kind = 0; kind < 14; ++kind) {
        const PromptIo *actual = 0;
        if ((kind == 11 || kind == 12) && header->version != 5) continue;
        if (!prompt_io_schema(layer_index, kind, bucket, &expected)) continue;
        ++expected_count;
        for (index = 0; index < header->count; ++index)
            if (equal(header->io[index].name, expected.name)) { actual = &header->io[index]; break; }
        if (!actual || actual->layer != expected.layer || actual->type != expected.type ||
            actual->dtype != expected.dtype || actual->rank != expected.rank) return 0;
        for (dimension = 0; dimension < 4; ++dimension)
            if (actual->dimensions[dimension] != expected.dimensions[dimension]) return 0;
    }
    return expected_count == header->count;
}

static int prompt_payload_valid(PromptHeader *header, void *binary) {
    u8 digest[32]; u32 index;
    prompt_digest(header, binary, digest);
    for (index = 0; index < 32; ++index) if (digest[index] != header->digest[index]) return 0;
    return 1;
}

static int prompt_envelope_regression(void) {
    PromptHeader *header = &prompt_header, *original = allocate(0, sizeof(*original));
    u8 payload[16] = {0}; u32 bucket, layer_index, kind, test, passed = 0;
    u32 original_bits = bits;
    if (!original) return 0;
    for (bits = 4; bits <= 8; bits *= 2)
    for (prompt_rows = 1; prompt_rows <= 128; prompt_rows *= 128) for (bucket = 512; bucket <= 2048; bucket *= 2) {
        memset(header, 0, sizeof(*header));
        header->magic = 0x37504d47; header->version = 4; header->bucket = bucket;
        header->tokens = prompt_rows; header->bits = bits; header->qnn = runtime_version; header->binary_size = sizeof(payload);
        join(header->repository, gemma_model_translategemma_4b()->repository, "");
        join(header->revision, gemma_model_translategemma_4b()->revision, ""); join(header->graph, prompt_graph_name, "");
        for (layer_index = 0; layer_index < 34; ++layer_index) for (kind = 0; kind < 14; ++kind)
            if (kind != 11 && kind != 12)
            if (prompt_io_schema(layer_index, kind, bucket, &header->io[header->count])) {
                header->io[header->count].id = header->count + 1; ++header->count;
            }
        prompt_digest(header, payload, header->digest);
        if (!prompt_header_valid(header, bucket, sizeof(*header) + sizeof(payload)) || !prompt_payload_valid(header, payload)) return 0;
        memcpy(original, header, sizeof(*header));
        for (test = 0; test < 23; ++test) {
            u64 file_size = sizeof(*header) + sizeof(payload);
            memcpy(header, original, sizeof(*header));
            switch (test) {
                case 0: header->magic ^= 1; break;
                case 1: header->version = 3; break;
                case 2: header->bucket = bucket == 512 ? 1024 : 512; break;
                case 3: header->tokens = 127; break;
                case 4: header->bits = bits == 4 ? 8 : 4; break;
                case 5: header->count = 321; break;
                case 6: header->binary_size = 0; break;
                case 7: header->binary_size = ~(u64)0; break;
                case 8: --file_size; break;
                case 9: ++file_size; break;
                case 10: memset(header->repository, 'x', sizeof(header->repository)); break;
                case 11: header->revision[0] ^= 1; break;
                case 12: memset(header->graph, 'x', sizeof(header->graph)); break;
                case 13: ((u8 *)&header->qnn)[0] ^= 1; break;
                case 14: memset(header->io[0].name, 'x', sizeof(header->io[0].name)); break;
                case 15: header->io[0].layer = 34; break;
                case 16: header->io[0].rank = 5; break;
                case 17: header->io[0].dimensions[0] = 0xffffffffU; break;
                case 18: header->io[0].dtype = QNN_DATATYPE_INT_32; break;
                case 19: header->io[0].type = QNN_TENSOR_TYPE_NATIVE; break;
                case 20: header->io[1].id = header->io[0].id; break;
                case 21: memcpy(header->io[1].name, header->io[0].name, sizeof(header->io[0].name)); break;
                default: header->io[0].dimensions[3] = 1; break;
            }
            if (test != 6 && test != 7) prompt_digest(header, payload, header->digest);
            if (prompt_header_valid(header, bucket, file_size)) return 0;
            ++passed;
        }
        memcpy(header, original, sizeof(*header)); header->digest[0] ^= 1;
        if (prompt_payload_valid(header, payload)) return 0;
        ++passed;
        memcpy(header, original, sizeof(*header)); payload[0] ^= 1;
        if (prompt_payload_valid(header, payload)) return 0;
        payload[0] ^= 1; ++passed;
    }
    bits = original_bits; prompt_rows = 128;
    memset(header, 0, sizeof(*header));
    status("PASS prompt envelope corruption cases", passed);
    return 1;
}

static int prompt_bind(const QnnInterfaceV2 *api, QnnContextHandle context, const PromptHeader *header) {
    memset(prompt_blocks + prompt_layer_begin, 0, (prompt_layer_end - prompt_layer_begin) * sizeof(*prompt_blocks));
    if (api->graph_retrieve(context, header->graph, &prompt_blocks[prompt_layer_begin].graph)) return 0;
    for (u32 index = 0; index < header->count; ++index) {
        const PromptIo *descriptor = &header->io[index];
        GemmaBlock *current = &prompt_blocks[descriptor->layer];
        if (current->count == GEMMA_BLOCK_TENSORS) return 0;
        GemmaBlockTensor *entry = &current->tensors[current->count++];
        u64 size = descriptor->dtype == QNN_DATATYPE_FLOAT_16 ? 2 : 4;
        memcpy(entry->name, descriptor->name, sizeof(entry->name));
        memcpy(entry->dimensions, descriptor->dimensions, sizeof(entry->dimensions));
        entry->tensor.version = QNN_TENSOR_VERSION_1;
        entry->tensor.data.v1.id = descriptor->id; entry->tensor.data.v1.name = entry->name;
        entry->tensor.data.v1.type = descriptor->type; entry->tensor.data.v1.data_type = descriptor->dtype;
        entry->tensor.data.v1.rank = descriptor->rank; entry->tensor.data.v1.dimensions = entry->dimensions;
        entry->tensor.data.v1.quantize_params.encoding_definition = QNN_DEFINITION_UNDEFINED;
        entry->tensor.data.v1.quantize_params.quantization_encoding = QNN_QUANTIZATION_ENCODING_UNDEFINED;
        for (u32 dimension = 0; dimension < descriptor->rank; ++dimension) size *= descriptor->dimensions[dimension];
        if (!size || size > 0xffffffffU) return 0;
        entry->bytes = (u32)size;
    }
    return 1;
}

static int prompt_restore(const QnnInterfaceV2 *api, QnnBackendHandle backend, QnnDeviceHandle device,
                           QnnContextHandle *context, u32 bucket) {
    u32 layer_index, index; u64 bytes = 0, written = 0, code, started;
    void *binary = 0, *file; char path[1100]; int ok = 0;
    PromptHeader *header = &prompt_header;
    join(path, binding_path, prompt_rows == 1 ? ".decode.context" : ".context");
    if (prompt_blocks[0].count) {
    header->magic = 0x37504d47; header->version = 4; header->bucket = bucket; header->tokens = prompt_rows; header->bits = bits;
    header->qnn = runtime_version;
    join(header->repository, gemma_model_translategemma_4b()->repository, "");
    join(header->revision, gemma_model_translategemma_4b()->revision, "");
    join(header->graph, "gemma_prompt", "");
    for (layer_index = 0; layer_index < 34; ++layer_index) for (index = 0; index < prompt_blocks[layer_index].count; ++index) {
        GemmaBlockTensor *entry = &prompt_blocks[layer_index].tensors[index];
        PromptIo *descriptor;
        if (entry->borrowed || (entry->tensor.data.v1.type != QNN_TENSOR_TYPE_APP_WRITE && entry->tensor.data.v1.type != QNN_TENSOR_TYPE_APP_READ)) continue;
        if (header->count == 320) return 0;
        descriptor = &header->io[header->count++];
        descriptor->layer = layer_index; descriptor->id = entry->tensor.data.v1.id;
        descriptor->type = entry->tensor.data.v1.type; descriptor->dtype = entry->tensor.data.v1.data_type;
        descriptor->rank = entry->tensor.data.v1.rank;
        memcpy(descriptor->dimensions, entry->dimensions, sizeof(descriptor->dimensions));
        memcpy(descriptor->name, entry->name, sizeof(descriptor->name));
    }
    code = api->context_get_binary_size(*context, &bytes); status("prompt binary size status", code);
    status("prompt binary bytes", bytes);
    if (code || !bytes || bytes > 8589934592ULL) return 0;
    binary = VirtualAlloc(0, bytes, 0x3000U, 4U); if (!binary) return 0;
    code = api->context_get_binary(*context, binary, bytes, &written);
    if (code || bytes != written) goto done;
    header->binary_size = bytes;
    prompt_digest(header, binary, header->digest);
    file = CreateFileA(path, 0x40000000U, 0, 0, 2, 0x80U, 0);
    if (file == (void *)(u64)-1) goto done;
    ok = transfer_file(file, header, sizeof(*header), 1) && transfer_file(file, binary, bytes, 1);
    if (!CloseHandle(file)) ok = 0;
    if (!ok) goto done;
    code = api->context_free(*context, 0); if (code) { ok = 0; goto done; } *context = 0;
    VirtualFree(binary, 0, 0x8000U); binary = 0;
    } else {
        long long file_size;
        file = CreateFileA(path, 0x80000000U, 1, 0, 3, 0x80U, 0);
        if (file == (void *)(u64)-1) return 0;
        ok = transfer_file(file, header, sizeof(*header), 0) && SetFilePointerEx(file, 0, &file_size, 2);
        if (!CloseHandle(file)) ok = 0;
        bytes = header->binary_size;
        if (!ok || !prompt_header_valid(header, bucket, (u64)file_size)) return 0;
        if (api->context_free(*context, 0)) return 0;
        *context = 0;
    }
    PROFILE_START(context_read_started);
    binary = VirtualAlloc(0, bytes, 0x3000U, 4U); if (!binary) { ok = 0; goto done; }
    file = CreateFileA(path, 0x80000000U, 1, 0, 3, 0x80U, 0);
    if (file == (void *)(u64)-1) { ok = 0; goto done; }
    ok = transfer_file(file, header, sizeof(*header), 0) && transfer_file(file, binary, bytes, 0);
    if (!CloseHandle(file)) ok = 0;
    PROFILE_END(PROFILE_CONTEXT_READ, context_read_started);
    PROFILE_START(context_hash_started);
    if (!ok || !prompt_header_valid(header, bucket, sizeof(*header) + bytes) ||
        !prompt_payload_valid(header, binary)) { ok = 0; goto done; }
    PROFILE_END(PROFILE_CONTEXT_HASH, context_hash_started);
    PROFILE_START(context_create_started);
    started = now(); code = api->context_create_from_binary(backend, device, 0, binary, bytes, context, 0);
    PROFILE_END(PROFILE_CONTEXT_CREATE, context_create_started);
    status("prompt restore", code); timing("prompt restore us", started);
    if (code) { ok = 0; goto done; }
    ok = prompt_bind(api, *context, header);
done:
    if (binary) VirtualFree(binary, 0, 0x8000U);
    return ok;
}

typedef struct PromptBundle {
    u32 magic, version;
    PromptHeader graphs[2];
    u8 digest[32];
} PromptBundle;
static PromptBundle prompt_bundle_header;
static PromptBundle partition_headers[3];
static QnnContextHandle partition_contexts[3];
static GemmaBlockTensor *bundle_past[68];

static void bundle_digest(const PromptBundle *header, const void *binary, u8 digest[32]) {
    CryptoSha256Context hash;
    crypto_sha256_init(&hash);
    crypto_sha256_update(&hash, (const u8 *)header, __builtin_offsetof(PromptBundle, digest));
    crypto_sha256_update(&hash, binary, header->graphs[0].binary_size);
    crypto_sha256_final(&hash, digest);
}

static int bundle_valid(const PromptBundle *header, u64 file_size) {
    int ok = header->magic == 0x38424d47 && header->version == 1 &&
        header->graphs[0].binary_size == header->graphs[1].binary_size &&
        header->graphs[0].binary_size <= 8589934592ULL &&
        file_size == sizeof(*header) + header->graphs[0].binary_size;
    for (u32 graph = 0; ok && graph < 2; ++graph) {
        prompt_rows = graph ? 1 : 128;
        prompt_graph_name = bundle_graph_name(graph);
        ok = prompt_header_valid(&header->graphs[graph], 512, sizeof(PromptHeader) + header->graphs[graph].binary_size);
    }
    prompt_rows = 128; prompt_graph_name = bundle_graph_name(0);
    return ok;
}

static void bundle_capture(PromptHeader *header) {
    memset(header, 0, sizeof(*header));
    header->magic = 0x37504d47; header->version = 4; header->bucket = 512;
    header->tokens = prompt_rows; header->bits = bits; header->qnn = runtime_version;
#ifdef GEMMA_NPU_SELECTION
    header->version = 5;
#endif
    if (prompt_rows == 2 || prompt_rows == 4) header->version = 6;
    join(header->repository, gemma_model_translategemma_4b()->repository, "");
    join(header->revision, gemma_model_translategemma_4b()->revision, "");
    join(header->graph, prompt_graph_name, "");
    for (u32 layer_index = 0; layer_index < 34; ++layer_index) {
        for (u32 index = 0; index < prompt_blocks[layer_index].count; ++index) {
            GemmaBlockTensor *entry = &prompt_blocks[layer_index].tensors[index];
            if (entry->borrowed || (entry->tensor.data.v1.type != QNN_TENSOR_TYPE_APP_WRITE &&
                entry->tensor.data.v1.type != QNN_TENSOR_TYPE_APP_READ)) continue;
            if (header->count == 320) return;
            PromptIo *descriptor = &header->io[header->count++];
            descriptor->layer = layer_index; descriptor->id = entry->tensor.data.v1.id;
            descriptor->type = entry->tensor.data.v1.type; descriptor->dtype = entry->tensor.data.v1.data_type;
            descriptor->rank = entry->tensor.data.v1.rank;
            memcpy(descriptor->dimensions, entry->dimensions, sizeof(descriptor->dimensions));
            memcpy(descriptor->name, entry->name, sizeof(descriptor->name));
        }
    }
}

typedef struct SelectionHeader {
    u32 magic, version;
    QnnApiVersion qnn;
    u64 binary_size;
    u32 ids[3];
    u8 digest[32];
} SelectionHeader;
_Static_assert(sizeof(SelectionHeader) == 88 && __builtin_offsetof(SelectionHeader, digest) == 52 &&
               __builtin_offsetof(SelectionHeader, binary_size) == 32, "Selection cache ABI");

static void selection_digest(const SelectionHeader *header, const void *binary, u8 digest[32]) {
    CryptoSha256Context hash;
    crypto_sha256_init(&hash);
    crypto_sha256_update(&hash, (const u8 *)header, __builtin_offsetof(SelectionHeader, digest));
    crypto_sha256_update(&hash, binary, header->binary_size);
    crypto_sha256_final(&hash, digest);
}

static int selection_write(const QnnInterfaceV2 *api, QnnContextHandle context, u32 input, const QnnTensor outputs[2]) {
    SelectionHeader header = {0};
    header.magic = 0x31534d47; header.version = 1; header.qnn = runtime_version;
    header.ids[0] = block.tensors[input].tensor.data.v1.id;
    header.ids[1] = outputs[0].data.v1.id; header.ids[2] = outputs[1].data.v1.id;
    if (api->context_get_binary_size(context, &header.binary_size) || !header.binary_size ||
        header.binary_size > 16777216) return 0;
    void *binary = allocate(0, header.binary_size); u64 written = 0;
    if (!binary || api->context_get_binary(context, binary, header.binary_size, &written) ||
        written != header.binary_size) return 0;
    selection_digest(&header, binary, header.digest);
    char path[1100]; join(path, binding_path, ".selection.context");
    void *file = CreateFileA(path, 0x40000000U, 0, 0, 2, 0x80U, 0);
    if (file == (void *)(u64)-1) return 0;
    int ok = transfer_file(file, &header, sizeof(header), 1) && transfer_file(file, binary, header.binary_size, 1);
    if (!CloseHandle(file)) ok = 0;
    status("selection binary bytes", header.binary_size);
    return ok;
}

static int selection_regression(const QnnInterfaceV2 *api, QnnContextHandle context, GemmaBlockHost host) {
    memset(&block, 0, sizeof(block)); block.api = api; block.host = host; block.internal = 1;
    if (api->graph_create(context, "selection_test", 0, &block.graph)) return 0;
    const u32 shape[] = {1, 262208};
    u16 *values = allocate(0, 262208 * sizeof(u16));
    if (!values) return 0;
    u32 input = gemma_block_tensor(&block, "test-logits", QNN_TENSOR_TYPE_APP_WRITE, QNN_DATATYPE_FLOAT_16, shape, 2, 0);
    if (!gemma_block_select(&block, input) || api->graph_finalize(block.graph, 0, 0)) return 0;
    QnnTensor outputs[2]; u32 count = 0;
    for (u32 index = 0; index < block.count; ++index) {
        GemmaBlockTensor *entry = &block.tensors[index];
        if (entry->tensor.data.v1.type != QNN_TENSOR_TYPE_APP_READ) continue;
        if (count == 2) return 0;
        entry->buffer = allocate(0, entry->bytes);
        if (!entry->buffer) return 0;
        entry->tensor.data.v1.memory.client_buffer.data = entry->buffer;
        entry->tensor.data.v1.memory.client_buffer.data_size = entry->bytes;
        outputs[count++] = entry->tensor;
    }
    block.tensors[input].tensor.data.v1.memory.client_buffer.data = values;
    block.tensors[input].tensor.data.v1.memory.client_buffer.data_size = 262208 * sizeof(u16);
    if (count != 2) return 0;
    for (u32 test = 0; test < 6; ++test) {
        memset(values, 0, 262208 * sizeof(u16));
        u32 expected = test == 1 ? 262207 : test == 2 ? 106 : 0;
        if (test == 1 || test == 2) values[expected] = 0x3c00;
        if (test == 2) values[262207] = 0x3c00;
        if (test >= 3) values[99] = test == 3 ? 0x7c00 : test == 4 ? 0xfc00 : 0x7e00;
        if (api->graph_execute(block.graph, &block.tensors[input].tensor, 1, outputs, 2, 0, 0)) return 0;
        u16 finite = *(u16 *)outputs[1].data.v1.memory.client_buffer.data;
        u32 selected = *(u32 *)outputs[0].data.v1.memory.client_buffer.data;
        if (finite != (test < 3 ? 0x3c00 : 0) || (test < 3 && selected != expected)) {
            status("selection failed case", test); status("selected", selected); status("finite", finite); return 0;
        }
    }
    memset(values, 0, 262208 * sizeof(u16)); values[106] = 0x3c00;
    u64 started = now();
    for (u32 repeat = 0; repeat < 100; ++repeat) {
        if (api->graph_execute(block.graph, &block.tensors[input].tensor, 1, outputs, 2, 0, 0) ||
            *(u32 *)outputs[0].data.v1.memory.client_buffer.data != 106 ||
            *(u16 *)outputs[1].data.v1.memory.client_buffer.data != 0x3c00) return 0;
    }
    timing("selection 100 executions us", started);
    if (equal(failure_point, "build-selection") && !selection_write(api, context, input, outputs)) return 0;
    text("PASS NPU selection ties, boundary IDs and nonfinite rejection\n");
    return 1;
}

static int bundle_regression(void) {
    PromptBundle *header = &prompt_bundle_header;
    PromptBundle *original = allocate(0, sizeof(*original));
    u8 payload[16] = {0}, digest[32];
    if (!original) return 0;
    memset(header, 0, sizeof(*header)); header->magic = 0x38424d47; header->version = 1;
    for (u32 graph = 0; graph < 2; ++graph) {
        PromptHeader *schema = &header->graphs[graph];
        prompt_rows = graph ? 1 : 128;
        schema->magic = 0x37504d47; schema->version = 5; schema->bucket = 512;
        schema->tokens = prompt_rows; schema->bits = bits; schema->qnn = runtime_version;
        schema->binary_size = sizeof(payload);
        join(schema->repository, gemma_model_translategemma_4b()->repository, "");
        join(schema->revision, gemma_model_translategemma_4b()->revision, "");
        join(schema->graph, graph ? "gemma_decode" : "gemma_prompt", "");
        for (u32 layer_index = 0; layer_index < 34; ++layer_index) for (u32 kind = 0; kind < 13; ++kind) {
            if (prompt_io_schema(layer_index, kind, 512, &schema->io[schema->count])) {
                schema->io[schema->count].id = schema->count + 1; ++schema->count;
            }
        }
    }
    bundle_digest(header, payload, header->digest);
    if (!bundle_valid(header, sizeof(*header) + sizeof(payload))) return 0;
    memcpy(original, header, sizeof(*header));
    for (u32 test = 0; test < 13; ++test) {
        memcpy(header, original, sizeof(*header));
        u64 size = sizeof(*header) + sizeof(payload);
        switch (test) {
            case 0: header->magic ^= 1; break;
            case 1: header->version = 2; break;
            case 2: header->graphs[1].binary_size++; break;
            case 3: header->graphs[0].binary_size = ~(u64)0; break;
            case 4: header->graphs[1].tokens = 128; break;
            case 5: header->graphs[1].graph[0] ^= 1; break;
            case 6: header->graphs[0].count--; break;
            case 7: header->graphs[1].io[147].dtype = QNN_DATATYPE_INT_32; break;
            case 8: header->graphs[1].io[146].dimensions[0] = 2; break;
            case 9: header->graphs[1].io[1].id = header->graphs[1].io[0].id; break;
            case 10: --size; break;
            case 11: header->graphs[1].bits = bits == 4 ? 8 : 4; break;
            default: ++size; break;
        }
        if (bundle_valid(header, size)) { status("bundle rejection failed case", test); return 0; }
    }
    memcpy(header, original, sizeof(*header)); payload[0] = 1;
    bundle_digest(header, payload, digest);
    int changed = 0;
    for (u32 index = 0; index < 32; ++index) if (digest[index] != header->digest[index]) changed = 1;
    if (!changed) return 0;
    payload[0] = 0; header->graphs[1].io[0].id++;
    bundle_digest(header, payload, digest); changed = 0;
    for (u32 index = 0; index < 32; ++index) if (digest[index] != header->digest[index]) changed = 1;
    if (!changed) return 0;
    memset(header, 0, sizeof(*header));
    text("PASS bundle schema and integrity corruption cases: 15\n");
    return 1;
}

static int bundle_create_shared(const QnnInterfaceV2 *api, QnnBackendHandle backend, QnnDeviceHandle device,
                                 QnnContextHandle *context) {
    struct { u32 option; union { u8 enabled; u64 reserved[2]; } value; } sharing = {1, {.enabled = 1}};
    struct { u32 option; const void *custom; } config = {0, &sharing};
    const QnnContextConfig *configs[] = {(const QnnContextConfig *)&config, 0};
    if (*context && api->context_free(*context, 0)) return 0;
    *context = 0;
    u64 code = api->context_create(backend, device, configs, context);
    if (code) status("shared-weight context create", code);
    return !code;
}

#if !defined(GEMMA_TRANSLATE) || defined(GEMMA_GUI)
typedef struct ResidentProbeBundle {
    u32 magic, partition;
    PromptHeader graphs[3];
    u8 digest[32];
} ResidentProbeBundle;
#ifndef GEMMA_TRANSLATE
static ResidentProbeBundle resident_probe_bundle;
#else
static ResidentProbeBundle gui_pair_bundles[3];
static int gui_pair_assets;
#endif
static const char *const resident_paired_names[] = {
    "gemma_decode_pair_p0", "gemma_decode_pair_p1", "gemma_decode_pair_p2"
};
static const char *const resident_probe_suffixes[] = {".p0.paired-probe", ".p1.paired-probe", ".p2.paired-probe"};
#ifndef GEMMA_TRANSLATE
static const char *const resident_quad_suffixes[] = {".p0.quad-probe", ".p1.quad-probe", ".p2.quad-probe"};
#endif

static void resident_probe_scope(u32 partition, u32 graph) {
    prompt_partitioned = 1;
    partition_scope(partition);
    prompt_rows = graph == 0 ? 128 : graph;
    prompt_graph_name = graph >= 2 ? resident_paired_names[partition] : bundle_graph_name(graph);
}

static int resident_probe_header_valid(const ResidentProbeBundle *header, u32 partition, u64 size, int quad) {
    if (header->magic != (quad ? 0x31525147U : 0x31525047U) || header->partition != partition ||
        header->graphs[0].binary_size > 2ULL * 1024 * 1024 * 1024 ||
        size != sizeof(*header) + header->graphs[0].binary_size) return 0;
    for (u32 graph = quad ? 2 : 0; graph < 3; ++graph) {
        resident_probe_scope(partition, quad ? 4 : graph);
        if (header->graphs[graph].binary_size != header->graphs[0].binary_size ||
            !prompt_header_valid(&header->graphs[graph], LANE_CACHE, sizeof(PromptHeader) + header->graphs[graph].binary_size))
            return 0;
    }
    return 1;
}
#endif

#ifndef GEMMA_TRANSLATE
static int resident_probe_build(const QnnInterfaceV2 *api, QnnBackendHandle backend, QnnDeviceHandle device,
                               QnnContextHandle *context, GemmaBlockHost host, u32 partition, int quad) {
    ResidentProbeBundle *header = &resident_probe_bundle;
    if (!bundle_create_shared(api, backend, device, context)) return 0;
    header->magic = quad ? 0x31525147U : 0x31525047U; header->partition = partition;
    for (u32 graph = quad ? 2 : 0; graph < 3; ++graph) {
        resident_probe_scope(partition, quad ? 4 : graph);
        memset(prompt_blocks, 0, sizeof(prompt_blocks));
        if (!prompt_build(api, *context, host, LANE_CACHE, graph == 2)) return 0;
        bundle_capture(&header->graphs[graph]);
        while (allocation_count)
            if (!VirtualFree(allocations[--allocation_count], 0, 0x8000U)) return 0;
    }
    u64 bytes = 0, written = 0;
    if (api->context_get_binary_size(*context, &bytes) || !bytes || bytes > 2ULL * 1024 * 1024 * 1024) {
        text("Invalid resident probe binary size\n"); return 0;
    }
    status("Resident probe payload bytes", bytes);
    for (u32 graph = 0; graph < 3; ++graph) header->graphs[graph].binary_size = bytes;
    if (!resident_probe_header_valid(header, partition, sizeof(*header) + bytes, quad)) {
        text("Invalid resident probe I/O schema\n"); return 0;
    }
    void *binary = VirtualAlloc(0, bytes, 0x3000U, 4U);
    if (!binary) { text("Cannot allocate resident serialization buffer\n"); return 0; }
    int ok = !api->context_get_binary(*context, binary, bytes, &written) && bytes == written;
    if (ok) {
        CryptoSha256Context hash;
        crypto_sha256_init(&hash);
        crypto_sha256_update(&hash, (const u8 *)header, __builtin_offsetof(ResidentProbeBundle, digest));
        crypto_sha256_update(&hash, binary, bytes);
        crypto_sha256_final(&hash, header->digest);
        char path[1100]; join(path, binding_path, quad ? resident_quad_suffixes[partition] : resident_probe_suffixes[partition]);
        void *file = CreateFileA(path, 0x40000000U, 0, 0, 1, 0x80U, 0);
        if (file == (void *)(u64)-1) ok = 0;
        else {
            ok = transfer_file(file, header, sizeof(*header), 1) && transfer_file(file, binary, bytes, 1);
            if (!CloseHandle(file)) ok = 0;
        }
    }
    if (!VirtualFree(binary, 0, 0x8000U)) ok = 0;
    if (!ok) text("Cannot serialize resident probe candidate; discard partial output\n");
    return ok;
}

static int partition_probe_sharing(const QnnInterfaceV2 *api, QnnBackendHandle backend, QnnDeviceHandle device,
                                    QnnContextHandle *context, GemmaBlockHost host) {
    static const char paired_graph[] = "gemma_decode_pair_p2";
    if (!bundle_create_shared(api, backend, device, context)) return 0;
    prompt_partitioned = 1;
    partition_scope(2);
    for (u32 graph = 0; graph < 3; ++graph) {
        prompt_rows = graph == 0 ? 128 : graph;
        prompt_graph_name = graph == 2 ? paired_graph : bundle_graph_name(graph);
        memset(prompt_blocks, 0, sizeof(prompt_blocks));
        if (!prompt_build(api, *context, host, LANE_CACHE, graph == 2)) return 0;
        while (allocation_count)
            if (!VirtualFree(allocations[--allocation_count], 0, 0x8000U)) {
                text("Cannot release shared-weight construction buffers\n"); return 0;
            }
    }
    u64 bytes = 0, code = api->context_get_binary_size(*context, &bytes);
    if (code || !bytes || bytes > 2ULL * 1024 * 1024 * 1024) {
        status("shared-weight binary size query", code);
        status("shared-weight binary size rejected", bytes);
        return 0;
    }
    status("Partition prefill, serial and paired shared-weight binary bytes", bytes);
    status("Deployed bundle envelope bytes", sizeof(PromptBundle));
    void *binary = VirtualAlloc(0, bytes, 0x3000U, 4U);
    if (!binary) { text("Cannot allocate shared-weight serialization buffer\n"); return 0; }
    u64 written = 0;
    code = api->context_get_binary(*context, binary, bytes, &written);
    status("Partition shared-weight serialize", code);
    int ok = !code && bytes == written;
    if (ok && api->context_free(*context, 0)) {
        text("Cannot release compiled shared-weight context before restore\n"); ok = 0;
    } else if (ok) {
        *context = 0;
        code = api->context_create_from_binary(backend, device, 0, binary, bytes, context, 0);
        status("Partition shared-weight restore", code);
        ok = !code;
    }
    if (!VirtualFree(binary, 0, 0x8000U)) { text("Cannot release shared-weight serialization buffer\n"); ok = 0; }
    if (!ok) return 0;
    for (u32 graph = 0; graph < 3; ++graph) {
        QnnGraphHandle restored = 0;
        code = api->graph_retrieve(*context, graph == 2 ? paired_graph : bundle_graph_name(graph), &restored);
        if (code || !restored) { status("Partition shared-weight graph retrieve", code); return 0; }
        if (graph == 2) prompt_blocks[PROBE_FIRST_LAYER].graph = restored;
    }
    return 1;
}
#endif

static int bundle_build(const QnnInterfaceV2 *api, QnnBackendHandle backend, QnnDeviceHandle device,
                         QnnContextHandle *context, GemmaBlockHost host) {
    if (!bundle_create_shared(api, backend, device, context)) return 0;
    PromptBundle *header = &prompt_bundle_header;
    memset(header, 0, sizeof(*header)); header->magic = 0x38424d47; header->version = 1;
    for (u32 graph = 0; graph < 2; ++graph) {
        prompt_rows = graph ? 1 : 128;
        prompt_graph_name = bundle_graph_name(graph);
        memset(prompt_blocks, 0, sizeof(prompt_blocks));
        if (!prompt_build(api, *context, host, 512, 0)) return 0;
        bundle_capture(&header->graphs[graph]);
        while (allocation_count) if (!VirtualFree(allocations[--allocation_count], 0, 0x8000U)) return 0;
    }
    u64 bytes = 0, written = 0;
    if (api->context_get_binary_size(*context, &bytes) || !bytes || bytes > 8589934592ULL) return 0;
    header->graphs[0].binary_size = bytes; header->graphs[1].binary_size = bytes;
    if (!bundle_valid(header, sizeof(*header) + bytes)) return 0;
    void *binary = VirtualAlloc(0, bytes, 0x3000U, 4U);
    if (!binary) return 0;
    int ok = !api->context_get_binary(*context, binary, bytes, &written) && written == bytes;
    if (ok) {
        char path[1100]; join(path, binding_path, bundle_suffix());
        bundle_digest(header, binary, header->digest);
        void *file = CreateFileA(path, 0x40000000U, 0, 0, 2, 0x80U, 0);
        if (file == (void *)(u64)-1) ok = 0;
        else {
            ok = transfer_file(file, header, sizeof(*header), 1) && transfer_file(file, binary, bytes, 1);
            if (!CloseHandle(file)) ok = 0;
        }
    }
    if (!VirtualFree(binary, 0, 0x8000U)) ok = 0;
    status("bundle binary bytes", bytes);
    return ok;
}

typedef struct BundleReader {
    void *file, *ready;
    u8 *binary;
    u64 bytes;
    int ok;
} BundleReader;

static u32 bundle_reader(void *argument) {
    BundleReader *reader = argument;
    const u64 chunk = 8388608;
    reader->ok = 1;
    for (u64 offset = 0; offset < reader->bytes; offset += chunk) {
        u64 count = reader->bytes - offset < chunk ? reader->bytes - offset : chunk;
        if (reader->ok && !transfer_file(reader->file, reader->binary + offset, count, 0)) reader->ok = 0;
        if (!ReleaseSemaphore(reader->ready, 1, 0)) ExitProcess(1);
    }
    return 0;
}

static int file_read_hash(void *file, const void *prefix, u64 prefix_size, void *binary, u64 bytes, u8 digest[32]) {
    BundleReader reader = {file, 0, binary, bytes, 0};
    reader.ready = CreateSemaphoreA(0, 0, 1024, 0);
    if (!reader.ready) return 0;
    void *thread = CreateThread(0, 0, bundle_reader, &reader, 0, 0);
    if (!thread) { CloseHandle(reader.ready); return 0; }
    CryptoSha256Context hash;
    crypto_sha256_init(&hash);
    if (prefix_size) crypto_sha256_update(&hash, prefix, prefix_size);
    int ok = 1;
    for (u64 offset = 0; offset < reader.bytes; offset += 8388608) {
        u64 count = reader.bytes - offset < 8388608 ? reader.bytes - offset : 8388608;
        if (WaitForSingleObject(reader.ready, 0xffffffffU) != 0) { ok = 0; break; }
        crypto_sha256_update(&hash, (u8 *)binary + offset, count);
    }
    if (WaitForSingleObject(thread, 0xffffffffU) != 0) ExitProcess(1);
    if (!reader.ok) ok = 0;
    crypto_sha256_final(&hash, digest);
    if (!CloseHandle(thread)) ok = 0;
    if (!CloseHandle(reader.ready)) ok = 0;
    return ok;
}

static int bundle_read_hash(void *file, const PromptBundle *header, void *binary, u8 digest[32]) {
    return file_read_hash(file, header, __builtin_offsetof(PromptBundle, digest), binary,
                          header->graphs[0].binary_size, digest);
}

#ifndef GEMMA_TRANSLATE
static int resident_probe_restore(const QnnInterfaceV2 *api, QnnBackendHandle backend, QnnDeviceHandle device,
                                  u32 partition, u32 width) {
    ResidentProbeBundle *header = &resident_probe_bundle;
    char path[1100]; long long size = 0;
    int quad = width == 4;
    join(path, binding_path, quad ? resident_quad_suffixes[partition] : resident_probe_suffixes[partition]);
    void *file = CreateFileA(path, 0x80000000U, 1, 0, 3, 0x80U, 0);
    if (file == (void *)(u64)-1) { text("Cannot open resident probe context: "); text(path); text("\n"); return 0; }
    int ok = SetFilePointerEx(file, 0, &size, 2) && SetFilePointerEx(file, 0, 0, 0) &&
        transfer_file(file, header, sizeof(*header), 0) && resident_probe_header_valid(header, partition, (u64)size, quad);
    u64 bytes = ok ? header->graphs[0].binary_size : 0;
    void *binary = ok ? VirtualAlloc(0, bytes, 0x3000U, 4U) : 0;
    u8 digest[32];
    ok = binary && file_read_hash(file, header, __builtin_offsetof(ResidentProbeBundle, digest), binary, bytes, digest) &&
        partition_digest_equal(digest, header->digest);
    if (!CloseHandle(file)) ok = 0;
    if (!ok) text("Resident context header, payload verification or staging failed\n");
    if (ok) {
        u64 code = api->context_create_from_binary(backend, device, 0, binary, bytes, &partition_contexts[partition], 0);
        status("Resident probe QNN restore", code);
        ok = !code;
    }
    if (binary && !VirtualFree(binary, 0, 0x8000U)) ok = 0;
    if (!ok) return 0;
    for (u32 graph = quad ? 2 : 0; graph < 3; ++graph) {
        resident_probe_scope(partition, quad ? 4 : graph);
        if (quad || graph == width) {
            if (!prompt_bind(api, partition_contexts[partition], &header->graphs[graph])) {
                text("Cannot bind resident probe decode graph\n"); return 0;
            }
        } else {
            QnnGraphHandle other = 0;
            u64 code = api->graph_retrieve(partition_contexts[partition], prompt_graph_name, &other);
            if (code || !other) { status("Cannot retrieve resident probe inactive graph", code); return 0; }
        }
    }
    return 1;
}

static int resident_mixed_validate(const QnnInterfaceV2 *api, PartitionProbe *paired, PartitionProbe *serial) {
    const float *hidden = lane_prompt_fixture("input", PROBE_FIXTURE_ROWS * FFN_WIDTH);
    const u32 initial[] = {32, 113};
    u32 positions[] = {initial[0], initial[1]};
    if (!hidden || !partition_probe_seed(paired, 2, initial, 1) || !partition_probe_seed(serial, 1, initial, 0)) return 0;
    hidden += 64 * FFN_WIDTH;
    u8 previous[2][32];
    for (u32 step = 0; step < 4; ++step) {
        for (u32 lane = 0; lane < 2; ++lane) {
            const float *input = hidden + (lane * 8 + positions[lane] - initial[lane]) * FFN_WIDTH;
            partition_probe_set_row(paired, lane, positions[lane], input);
            partition_probe_set_row(&serial[lane], 0, positions[lane], input);
        }
        if (!partition_probe_execute_arm(api, paired, 2)) return 0;
        for (u32 lane = 0; lane < 2; ++lane) {
            u8 expected[32], actual[32];
            if (!partition_probe_execute_arm(api, &serial[lane], 1) ||
                !partition_probe_hash_arm(paired, lane, expected) ||
                !partition_probe_hash_arm(&serial[lane], 0, actual) || !partition_digest_equal(expected, actual)) {
                status("Mixed-width parity failed at step", step); return 0;
            }
            if (step && partition_digest_equal(previous[lane], actual) != (step > 1 && lane != step - 2)) {
                status("Mixed-width active/idle lane failed at step", step); return 0;
            }
            memcpy(previous[lane], actual, sizeof(actual));
            partition_probe_log_hash(step, lane, actual);
        }
        if (!step) {
            for (u32 lane = 0; lane < 2; ++lane) {
                for (u32 index = 0; index < 34; ++index) lane_append(&paired->layers[index], lane, positions[lane]);
                ++positions[lane];
            }
        } else if (step < 3) {
            u32 lane = step - 1;
            for (u32 index = 0; index < 34; ++index) lane_append(&serial[lane].layers[index], 0, positions[lane]);
            ++positions[lane];
        }
    }
    for (u32 mode = 0; mode < 3; ++mode) {
        PartitionProbe *probe = mode == 2 ? paired : &serial[mode];
        for (u32 index = 0; index < 34; ++index)
            for (u32 kind = LANE_PAST_K; kind <= LANE_CURRENT_V; ++kind)
                if (probe->layers[index].guards[kind])
                    for (u32 i = 0; i < 4096; ++i)
                        if (probe->layers[index].guards[kind][i] != 0xa5U) {
                            text("FAIL mixed-width buffer guard\n"); return 0;
                        }
    }
    text("PASS mixed-width cache carry without history copies\n");
    return 1;
}

static int resident_probe_run(const QnnInterfaceV2 *api, QnnBackendHandle backend, QnnDeviceHandle device,
                              QnnContextHandle *context, i32 fd, u32 width, u32 rows, int mixed) {
    if (*context && api->context_free(*context, 0)) return 0;
    *context = 0;
    status("Resident probe width", width);
    static PartitionProbe probes[2], serial[2];
    probes[0].arms = rows / width;
    serial[0].arms = 2;
    u64 arena_bytes = RESIDENT_SHARED_BYTES * (rows / 2);
    u64 offset = 0, started = now();
    for (u32 partition = 0; partition < 3; ++partition) {
        status("Resident probe restoring partition", partition);
        if (!resident_probe_restore(api, backend, device, partition, width)) return 0;
        for (u32 arm = 0; arm < probes[0].arms; ++arm)
            if (!partition_probe_bind(&probes[arm], api, partition_contexts[partition],
                                      fd, &offset, arena_bytes, width, partition, 0, 0)) return 0;
        if (mixed) {
            resident_probe_scope(partition, 1);
            if (!prompt_bind(api, partition_contexts[partition], &resident_probe_bundle.graphs[1])) {
                text("Cannot bind mixed-width serial graph\n"); return 0;
            }
            for (u32 lane = 0; lane < 2; ++lane)
                if (!partition_probe_bind(&serial[lane], api, partition_contexts[partition], fd, &offset,
                                          RESIDENT_SHARED_BYTES, 1, partition, &probes[0], lane)) return 0;
        }
    }
    timing("Resident probe restore and bind us", started);
    status("Resident probe mapped bytes", offset);
    if (mixed) {
        GemmaPower power = {0};
        int ok = gemma_power_init(&power, api) && gemma_power_begin(&power);
        if (!ok) text("Cannot acquire mixed-width performance vote\n");
        if (ok) ok = resident_mixed_validate(api, &probes[0], serial);
        return gemma_power_end(&power) && ok;
    }
    return partition_probe_seed_and_measure(api, probes, width);
}
#endif

static int bundle_reader_regression(void) {
    PromptBundle header = {0};
    header.graphs[0].binary_size = 8388608 + 97;
    u8 *binary = allocate(0, header.graphs[0].binary_size + 1), expected[32], actual[32];
    if (!binary) return 0;
    if (bundle_read_hash((void *)(u64)-1, &header, binary, actual)) return 0;
    char path[1100]; join(path, binding_path, ".reader-test");
    void *file = CreateFileA(path, 0xc0000000U, 0, 0, 2, 0x04000100U, 0);
    if (file == (void *)(u64)-1) return 0;
    for (u64 index = 0; index < header.graphs[0].binary_size; ++index) binary[index] = (u8)(index * 31 + 7);
    bundle_digest(&header, binary, expected);
    int ok = transfer_file(file, binary, header.graphs[0].binary_size, 1) && SetFilePointerEx(file, 0, 0, 0);
    memset(binary, 0, header.graphs[0].binary_size);
    if (ok) ok = bundle_read_hash(file, &header, binary, actual);
    for (u32 index = 0; index < 32; ++index) if (actual[index] != expected[index]) ok = 0;
    if (ok) {
        crypto_sha256_hash(binary, header.graphs[0].binary_size, expected);
        memset(binary, 0, header.graphs[0].binary_size);
        ok = SetFilePointerEx(file, 0, 0, 0) &&
            file_read_hash(file, 0, 0, binary, header.graphs[0].binary_size, actual);
        for (u32 index = 0; index < 32; ++index) if (actual[index] != expected[index]) ok = 0;
    }
    if (ok) {
        header.graphs[0].binary_size++;
        ok = SetFilePointerEx(file, 0, 0, 0) && !bundle_read_hash(file, &header, binary, actual);
    }
    if (!CloseHandle(file)) ok = 0;
    if (ok) text("PASS overlapped reader multi-chunk digest, invalid handle and short read\n");
    return ok;
}

static int artifact_reader_regression(void) {
    const char *name = "language_model.model.embed_tokens.weight";
    u8 encoded[256], payload[2562]; u32 checks = 0;
    for (u32 precision = 4; precision <= 8; precision += 4) {
        GemmaArtifactHeader header = {0}, decoded;
        header.kind = GEMMA_ARTIFACT_KIND_TENSOR;
        header.element_type = precision == 4 ? GEMMA_ARTIFACT_ELEMENT_S4 : GEMMA_ARTIFACT_ELEMENT_S8;
        header.quantization = GEMMA_ARTIFACT_QUANTIZATION_SYMMETRIC_GROUP;
        header.layout = GEMMA_ARTIFACT_LAYOUT_ROW_MAJOR;
        header.rank = 2; header.group_size = 2560; header.quantization_axis = 1;
        header.dimensions[0] = 1; header.dimensions[1] = 2560; header.element_count = 2560;
        header.data_size = 2560 * precision / 8; header.scale_offset = header.data_size;
        header.scale_count = 1; header.payload_size = header.data_size + 2;
        header.tensor_id = gemma_artifact_tensor_id(name);
        gemma_artifact_model_sha256(gemma_model_translategemma_4b(), header.model_sha256);
        gemma_artifact_name_sha256(name, header.name_sha256);
        for (u32 byte = 0; byte < header.payload_size; ++byte) payload[byte] = (u8)(byte * 17 + 3);
        crypto_sha256_hash(payload, header.payload_size, header.payload_sha256);
        gemma_artifact_encode_header(encoded, &header);
        char path[1100]; join(path, binding_path, ".artifact-test");
        void *file = CreateFileA(path, 0xc0000000U, 0, 0, 2, 0x04000100U, 0);
        if (file == (void *)(u64)-1) return 0;
        int ok = transfer_file(file, encoded, sizeof(encoded), 1) && transfer_file(file, payload, header.payload_size, 1);
        const u8 *actual = ok ? artifact_read_hashed(file, name, &decoded) : 0;
        if (!actual) ok = 0;
        if (ok) for (u32 byte = 0; byte < header.payload_size; ++byte) if (actual[byte] != payload[byte]) ok = 0;
        ++checks;
        const u32 offsets[] = {0,8,12,16,20,24,28,32,36,40,44,48,56,64,72,80,88,96,104,160,192,224,256,
                               256 + (u32)header.payload_size - 1};
        for (u32 index = 0; ok && index < sizeof(offsets) / sizeof(offsets[0]); ++index) {
            u32 offset = offsets[index];
            u8 original = offset < 256 ? encoded[offset] : payload[offset - 256], changed = original ^ 1;
            ok = SetFilePointerEx(file, offset, 0, 0) && transfer_file(file, &changed, 1, 1) &&
                !artifact_read_hashed(file, name, &decoded) &&
                SetFilePointerEx(file, offset, 0, 0) && transfer_file(file, &original, 1, 1);
            ++checks;
        }
        if (ok && artifact_read_hashed(file, "wrong tensor", &decoded)) ok = 0;
        ++checks;
        if (!CloseHandle(file)) ok = 0;
        if (!ok) return 0;
    }
    text("PASS overlapped W4/W8 artifact integrity checks: "); number(checks); text("\n");
    return 1;
}

typedef struct BundleStage {
    PromptBundle *header;
    void *file, *binary, *thread;
    const void *hash_prefix;
    const u8 *digest;
    u64 prefix_size;
    int read_ok;
} BundleStage;

static int bundle_stage_open(BundleStage *stage, PromptBundle *header) {
    char path[1100]; long long file_size = 0;
    const char *suffix = bundle_suffix();
#ifdef GEMMA_GUI
    u32 partition = prompt_partition;
    ResidentProbeBundle *paired = gui_pair_assets ? &gui_pair_bundles[partition] : 0;
    if (paired) suffix = resident_probe_suffixes[partition];
#endif
    join(path, binding_path, suffix);
    stage->header = header;
    void *file = CreateFileA(path, 0x80000000U, 1, 0, 3, 0x80U, 0);
    if (file == (void *)(u64)-1) { text("Cannot open QNN bundle: "); text(path); text("\n"); return 0; }
    stage->file = file;
    int ok = SetFilePointerEx(file, 0, &file_size, 2) && SetFilePointerEx(file, 0, 0, 0);
#ifdef GEMMA_GUI
    if (paired) {
        ok = ok && transfer_file(file, paired, sizeof(*paired), 0) &&
            resident_probe_header_valid(paired, partition, (u64)file_size, 0);
        if (ok) memcpy(header->graphs, paired->graphs, sizeof(header->graphs));
        stage->hash_prefix = paired; stage->digest = paired->digest;
        stage->prefix_size = __builtin_offsetof(ResidentProbeBundle, digest);
        resident_probe_scope(partition, 0);
    } else
#endif
    {
        ok = ok && transfer_file(file, header, sizeof(*header), 0) && bundle_valid(header, (u64)file_size);
        stage->hash_prefix = header; stage->digest = header->digest;
        stage->prefix_size = __builtin_offsetof(PromptBundle, digest);
    }
    if (!ok) {
        text("Invalid QNN bundle header: "); text(path); text("\n"); return 0;
    }
    return 1;
}

static int bundle_stage_allocate(BundleStage *stage) {
    stage->binary = VirtualAlloc(0, stage->header->graphs[0].binary_size, 0x3000U, 4U);
    if (!stage->binary) text("Cannot allocate verified QNN bundle buffer\n");
    return stage->binary != 0;
}

static u32 bundle_stage_read(void *argument) {
    BundleStage *stage = argument;
    u8 digest[32];
    if (!file_read_hash(stage->file, stage->hash_prefix, stage->prefix_size, stage->binary,
                        stage->header->graphs[0].binary_size, digest)) return 0;
    for (u32 index = 0; index < 32; ++index)
        if (digest[index] != stage->digest[index]) return 0;
    stage->read_ok = 1;
    return 0;
}

static int bundle_stage_wait(BundleStage *stage) {
    if (!stage->thread) return 1;
    if (WaitForSingleObject(stage->thread, 0xffffffffU) != 0) ExitProcess(1);
    int ok = CloseHandle(stage->thread);
    stage->thread = 0;
    return ok;
}

static int bundle_stage_discard(BundleStage *stage) {
    int ok = bundle_stage_wait(stage);
    if (stage->file && !CloseHandle(stage->file)) ok = 0;
    if (stage->binary && !VirtualFree(stage->binary, 0, 0x8000U)) ok = 0;
    if (!ok) text("Cannot release QNN bundle staging resources\n");
    memset(stage, 0, sizeof(*stage));
    return ok;
}

static int bundle_stage_restore(const QnnInterfaceV2 *api, QnnBackendHandle backend, QnnDeviceHandle device,
                                  QnnContextHandle *context, BundleStage *stage) {
    if (!stage->read_ok) {
        text("QNN bundle read or SHA-256 verification failed\n");
        return 0;
    }
    PROFILE_START(context_create_started);
    if (*context && api->context_free(*context, 0)) return 0;
    *context = 0;
    u64 code = api->context_create_from_binary(backend, device, 0, stage->binary,
                                              stage->header->graphs[0].binary_size, context, 0);
    status("bundle restore", code);
    int ok = !code && prompt_bind(api, *context, &stage->header->graphs[0]);
    PROFILE_END(PROFILE_CONTEXT_CREATE, context_create_started);
    return ok;
}

static int bundle_stage_sync(BundleStage *stage, PromptBundle *header) {
    PROFILE_START(context_read_started);
    u64 load_started = now();
    int ok = bundle_stage_open(stage, header) && bundle_stage_allocate(stage);
    if (ok) {
        if (!serial_bundle_read) {
            bundle_stage_read(stage);
            text("bundle context_read includes overlapped SHA-256\n");
        } else {
            u64 bytes = header->graphs[0].binary_size;
            ok = transfer_file(stage->file, stage->binary, bytes, 0);
            PROFILE_END(PROFILE_CONTEXT_READ, context_read_started);
            PROFILE_START(context_hash_started);
            if (ok) {
                u8 digest[32];
                bundle_digest(header, stage->binary, digest);
                stage->read_ok = 1;
                for (u32 index = 0; index < 32; ++index)
                    if (digest[index] != header->digest[index]) stage->read_ok = 0;
            }
            PROFILE_END(PROFILE_CONTEXT_HASH, context_hash_started);
            timing("bundle read/hash us", load_started);
            return ok;
        }
    }
    PROFILE_END(PROFILE_CONTEXT_READ, context_read_started);
    timing("bundle read/hash us", load_started);
    return ok;
}

static int bundle_restore(const QnnInterfaceV2 *api, QnnBackendHandle backend, QnnDeviceHandle device,
                           QnnContextHandle *context) {
    BundleStage stage = {0};
    int ok = bundle_stage_sync(&stage, &prompt_bundle_header) &&
        bundle_stage_restore(api, backend, device, context, &stage);
    return bundle_stage_discard(&stage) && ok;
}

__declspec(dllimport) int GlobalMemoryStatusEx(void *);
static int bundle_prefetch_budget(u64 next_bytes) {
    struct {
        u32 size, load;
        u64 physical, available, pagefile, available_pagefile, virtual_bytes, available_virtual, extended;
    } memory = {0};
    const u64 reserve = 2ULL * 1024 * 1024 * 1024;
    memory.size = sizeof(memory);
    return next_bytes <= reserve && GlobalMemoryStatusEx(&memory) &&
        memory.available >= next_bytes + reserve && memory.available_pagefile >= next_bytes + reserve;
}

static int partitions_bind(const QnnInterfaceV2 *api, u32 decode) {
    prompt_rows = decode ? 1 : 128;
    for (u32 partition = 0; partition < 3; ++partition) {
        partition_scope(partition);
        if (!prompt_bind(api, partition_contexts[partition], &partition_headers[partition].graphs[decode])) return 0;
    }
    partition_scope(0); prompt_graph_name = bundle_graph_name(decode);
    return 1;
}

static int partitions_restore(const QnnInterfaceV2 *api, QnnBackendHandle backend, QnnDeviceHandle device,
                              QnnContextHandle *context) {
    if (*context && api->context_free(*context, 0)) return 0;
    *context = 0;
    if (prefetch_bundle_read) {
        BundleStage current = {0}, next = {0};
        int ok = 1;
        for (u32 partition = 0; ok && partition < 3; ++partition) {
            partition_scope(partition); status("restoring partition", partition);
            if (!current.header && !bundle_stage_sync(&current, &partition_headers[partition])) { ok = 0; break; }
            if (!current.read_ok) { text("QNN bundle read or SHA-256 verification failed\n"); ok = 0; break; }
            if (partition + 1 < 3) {
                partition_scope(partition + 1);
                ok = bundle_stage_open(&next, &partition_headers[partition + 1]);
                if (!ok) break;
                if (bundle_prefetch_budget(next.header->graphs[0].binary_size)) {
                    ok = bundle_stage_allocate(&next);
                    if (!ok) break;
                    next.thread = CreateThread(0, 0, bundle_stage_read, &next, 0, 0);
                    if (!next.thread) { text("Cannot start QNN bundle prefetch\n"); ok = 0; break; }
                    status("bundle prefetch started", partition + 1);
                } else {
                    status("bundle prefetch skipped by memory budget", partition + 1);
                    if (!bundle_stage_discard(&next)) { ok = 0; break; }
                }
                partition_scope(partition);
            }
            ok = bundle_stage_restore(api, backend, device, &partition_contexts[partition], &current);
            if (!bundle_stage_discard(&current)) ok = 0;
            // The worker owns &next until it is joined; don't move its argument while it is live.
            if (next.thread) {
                PROFILE_START(wait_started);
                u64 started = now();
                if (!bundle_stage_wait(&next)) ok = 0;
                PROFILE_END(PROFILE_CONTEXT_READ, wait_started);
                timing("bundle prefetch wait us", started);
                if (!next.read_ok) { text("QNN prefetch read or SHA-256 verification failed\n"); ok = 0; }
            }
            current = next;
            memset(&next, 0, sizeof(next));
        }
        if (!bundle_stage_discard(&current)) ok = 0;
        if (!bundle_stage_discard(&next)) ok = 0;
        if (!ok) return 0;
        memcpy(&prompt_bundle_header, &partition_headers[2], sizeof(prompt_bundle_header));
        return partitions_bind(api, 0);
    }
    for (u32 partition = 0; partition < 3; ++partition) {
        partition_scope(partition); status("restoring partition", partition);
        if (!bundle_restore(api, backend, device, &partition_contexts[partition])) return 0;
        memcpy(&partition_headers[partition], &prompt_bundle_header, sizeof(prompt_bundle_header));
    }
    return partitions_bind(api, 0);
}

static const float *prompt_fixture(const char *suffix, u32 elements) {
    char name[192]; GemmaArtifactHeader header; const void *data;
    join(name, "fixture/prompt/", suffix); data = artifact(name, &header);
    if (!data || header.kind != GEMMA_ARTIFACT_KIND_FIXTURE || header.payload_size != (u64)elements * 4) return 0;
    return data;
}

static int prompt_buffers(const QnnInterfaceV2 *api, QnnContextHandle context, i32 fd, u32 bucket) {
    u32 layer_index, index, element; u64 offset = 0;
    const float *tables[4];
    tables[0] = prompt_fixture("local-cos", 2048 * 128); tables[1] = prompt_fixture("local-sin", 2048 * 128);
    tables[2] = prompt_fixture("global-cos", 2048 * 128); tables[3] = prompt_fixture("global-sin", 2048 * 128);
    for (index = 0; index < 4; ++index) if (!tables[index]) return 0;
#ifndef GEMMA_TRANSLATE
    prompt_embedding = prompt_fixture("input", 256 * 2560);
    prompt_logits[0] = prompt_fixture("logits-253", 262208); prompt_logits[1] = prompt_fixture("logits-256", 262208);
    if (!prompt_embedding || !prompt_logits[0] || !prompt_logits[1]) return 0;
#endif
    for (layer_index = 0; layer_index < 34; ++layer_index) {
#ifndef GEMMA_TRANSLATE
        char name[80], digits[8] = {(char)('0' + layer_index / 10), (char)('0' + layer_index % 10), '/', 0};
        char stem[32];
        join(stem, "layer-", layer_index < 10 ? digits + 1 : digits);
        join(name, stem, "k-rope"); prompt_expected_key[layer_index] = prompt_fixture(name, 4 * 256 * 256);
        join(name, stem, "v-projection"); prompt_expected_value[layer_index] = prompt_fixture(name, 4 * 256 * 256);
        if (!prompt_expected_key[layer_index] || !prompt_expected_value[layer_index]) return 0;
    #endif
        for (index = 0; index < prompt_blocks[layer_index].count; ++index) {
            GemmaBlockTensor *entry = &prompt_blocks[layer_index].tensors[index]; const char *name_part = entry->name + 9;
            int cache = equal(name_part, "past-key") || equal(name_part, "past-value");
            int current = equal(name_part, "k-rope") || equal(name_part, "v-projection");
            if (cache && prompt_bundle && prompt_rows == 1) {
                GemmaBlockTensor *past = bundle_past[layer_index * 2 + (equal(name_part, "past-value") ? 1 : 0)];
                if (!past || past->bytes != entry->bytes) return 0;
                entry->buffer = past->buffer;
                entry->tensor.data.v1.memory_type = QNN_TENSORMEMTYPE_MEMHANDLE;
                entry->tensor.data.v1.memory.memory_handle = past->tensor.data.v1.memory.memory_handle;
            } else if (cache || current) {
                QnnMemDescriptor descriptor = {0}; QnnHtpMemDescriptor custom = {0}; u64 code;
                if (memory_count == 272 || offset + entry->bytes + 4096 > prompt_shared_bytes) return 0;
                entry->buffer = shared + offset;
                descriptor.shape.rank = entry->tensor.data.v1.rank; descriptor.shape.dimensions = entry->dimensions;
                descriptor.data_type = QNN_DATATYPE_FLOAT_16; descriptor.memory_type = QNN_MEM_TYPE_CUSTOM;
                descriptor.memory.custom_info = &custom; custom.type = QNN_HTP_MEM_SHARED_BUFFER; custom.size = prompt_shared_bytes;
                custom.config.shared_buffer.fd = fd; custom.config.shared_buffer.offset = offset;
                code = api->mem_register(prompt_partitioned ? partition_contexts[partition_for_layer(layer_index)] : context,
                                         &descriptor, 1, &memory_handles[memory_count]);
                if (code) { status("prompt memRegister", code); return 0; }
                entry->tensor.data.v1.memory_type = QNN_TENSORMEMTYPE_MEMHANDLE;
                entry->tensor.data.v1.memory.memory_handle = memory_handles[memory_count++];
                memset(entry->buffer, 0, entry->bytes); offset += ((entry->bytes + 4095U) & ~4095ULL) + 4096;
            } else {
                entry->buffer = allocate(0, entry->bytes); if (!entry->buffer) return 0;
                entry->tensor.data.v1.memory.client_buffer.data = entry->buffer;
                entry->tensor.data.v1.memory.client_buffer.data_size = entry->bytes;
            }
            if (entry->tensor.data.v1.type == QNN_TENSOR_TYPE_APP_WRITE) {
                if (prompt_input_count == 256) return 0; prompt_inputs[prompt_input_count++] = entry->tensor;
            } else {
                if (prompt_output_count == 80) return 0; prompt_outputs[prompt_output_count++] = entry->tensor;
            }
        }
        for (index = 0; index < 2; ++index) {
            u16 *target = prompt_tensor(layer_index, index ? "sin-table" : "cos-table")->buffer;
            const float *source = tables[index + ((layer_index + 1) % 6 ? 0 : 2)];
            for (element = 0; element < bucket * 128; ++element) target[element] = half(source[element]);
        }
    }
    return offset == prompt_shared_bytes;
}

static int prompt_compare(const char *name, const u16 *actual, const float *expected,
                           u32 heads, u32 rows, u32 actual_stride, u32 expected_stride, u32 width) {
    u32 head, row, column; double error_sum = 0, reference_sum = 0; float maximum = 0, reference_maximum = 0;
    for (head = 0; head < heads; ++head) for (row = 0; row < rows; ++row) for (column = 0; column < width; ++column) {
        float observed = gemma_numeric_f16(actual[(head * actual_stride + row) * width + column]);
        float reference = expected[(head * expected_stride + row) * width + column], error = observed - reference;
        if (!(observed >= -65504 && observed <= 65504 && reference >= -65504 && reference <= 65504)) return 0;
        error_sum += (double)error * error; reference_sum += (double)reference * reference;
        if (error < 0) error = -error; if (reference < 0) reference = -reference;
        if (error > maximum) maximum = error; if (reference > reference_maximum) reference_maximum = reference;
    }
    text(name); text(" relative_mse_ppm="); number((u64)(1e6 * error_sum / (reference_sum + 1e-20))); text("\n");
    return error_sum <= 0.000625 * reference_sum + 0.000001 * heads * rows * width && maximum <= 0.15f * reference_maximum + 0.02f;
}

static int prompt_execute(const QnnInterfaceV2 *api, u32 bucket, u32 valid, int verify, u64 *elapsed) {
    u32 layer_index, start, head, row, key, element; u64 started = now(), code;
    for (layer_index = 0; layer_index < 34; ++layer_index) {
        memset(prompt_tensor(layer_index, "past-key")->buffer, 0, 4U * bucket * 512);
        memset(prompt_tensor(layer_index, "past-value")->buffer, 0, 4U * bucket * 512);
    }
    for (start = 0; start < valid; start += prompt_chunk) {
        u32 count = valid - start < prompt_chunk ? valid - start : prompt_chunk;
        u16 *embedding = prompt_tensor(0, "input")->buffer;
        float *positions = prompt_tensor(0, "positions")->buffer;
        for (element = 0; element < 128 * 2560; ++element)
            embedding[element] = element < count * 2560 ? half(prompt_embedding[start * 2560 + element]) : 0;
        for (row = 0; row < 128; ++row) positions[row] = row < count ? start + row : 0;
        for (layer_index = 0; layer_index <= 5; layer_index += 5) {
            u16 *mask = prompt_tensor(layer_index, "mask")->buffer;
            for (head = 0; head < 8; ++head) for (row = 0; row < 128; ++row) for (key = 0; key < bucket + 128; ++key) {
                u32 absolute = key < bucket ? key : start + key - bucket;
                int occupied = key < bucket ? key < start : key < bucket + count;
                int visible = occupied && gemma_numeric_visible(layer_index, positions[row], absolute);
                mask[(head * 128 + row) * (bucket + 128) + key] = visible ? 0 : 0xfbffU;
            }
        }
        *(float *)prompt_tensor(33, "last-token")->buffer = (float)(count - 1);
        code = api->graph_execute(prompt_blocks[0].graph, prompt_inputs, prompt_input_count, prompt_outputs, prompt_output_count, 0, 0);
        if (code) { status("prompt execute", code); return 0; }
        for (layer_index = 0; layer_index < 34; ++layer_index) {
            u32 kind;
            for (kind = 0; kind < 2; ++kind) {
                GemmaBlockTensor *current = prompt_tensor(layer_index, kind ? "v-projection" : "k-rope");
                GemmaBlockTensor *past = prompt_tensor(layer_index, kind ? "past-value" : "past-key");
                for (element = 0; element < 4096; ++element)
                    if (((u8 *)current->buffer)[current->bytes + element] != 0xa5 || ((u8 *)past->buffer)[past->bytes + element] != 0xa5) return 0;
                for (head = 0; head < 4; ++head)
                    memcpy((u16 *)past->buffer + (head * bucket + start) * 256,
                           (const u16 *)current->buffer + head * 128 * 256, count * 512);
            }
        }
    }
    *elapsed = (now() - started) * 1000000U / (u64)frequency;
    if (verify) {
        for (layer_index = 0; layer_index < 34; ++layer_index) {
            status("prompt compare layer", layer_index);
            int key_ok = prompt_compare("key", prompt_tensor(layer_index, "past-key")->buffer, prompt_expected_key[layer_index], 4, valid, bucket, 256, 256);
            int value_ok = prompt_compare("value", prompt_tensor(layer_index, "past-value")->buffer, prompt_expected_value[layer_index], 4, valid, bucket, 256, 256);
            if (!key_ok || !value_ok) return 0;
        }
        if (!prompt_compare("logits", prompt_tensor(33, "logits")->buffer, prompt_logits[valid == 256], 1, 1, 1, 1, 262208)) return 0;
    }
    return 1;
}

void mainCRTStartup(void) {
    PROFILE_START(total_started);
    PROFILE_START(arguments_started);
    typedef u64 (*Providers)(const QnnInterfaceProviderV2 ***, u32 *);
    typedef void *(*RpcAlloc)(i32, u32, i32);
    typedef void (*RpcFree)(void *);
    typedef i32 (*RpcFd)(void *);
    void *module = 0, *rpc_module = 0; RpcFree rpc_free = 0;
    const QnnInterfaceProviderV2 **providers; const QnnInterfaceV2 *api = 0;
    QnnLogHandle log = 0; QnnBackendHandle backend = 0; QnnDeviceHandle device = 0; QnnContextHandle context = 0;
    Providers get_providers; RpcAlloc rpc_alloc; RpcFd rpc_fd; u32 count, index, step, result = 1, cleanup_errors = 0, prompt_bucket = 0;
    u64 code, started; GemmaBlockHost host = {0, allocate, weight, status};
    int lane_probe = 0;
#ifndef GEMMA_TRANSLATE
    int resident_build = 0;
#endif
    if (!read_bindings() || !QueryPerformanceFrequency(&frequency)) {
#ifdef GEMMA_TRANSLATE
        text("Invalid request or assets; run translate.exe --help\n");
#endif
        goto cleanup;
    }
    PROFILE_END(PROFILE_ARGUMENTS, arguments_started);
    PROFILE_START(qnn_init_started);
    if (layer == 34 && equal(failure_point, "envelope-regression")) {
        u32 binding_bits = bits;
        result = prompt_envelope_regression() && bundle_reader_regression() && artifact_reader_regression() ? 0 : 1;
        for (bits = 4; !result && bits <= 8; bits *= 2) if (!bundle_regression()) result = 1;
        bits = binding_bits;
        prompt_partitioned = 1;
        for (u32 partition = 0; !result && partition < 3; ++partition) {
            partition_scope(partition); prompt_graph_name = bundle_graph_name(0);
            if (!prompt_envelope_regression()) result = 1;
        }
        prompt_partitioned = 0; partition_scope(0); prompt_graph_name = bundle_graph_name(0);
        goto cleanup;
    }
#ifdef GEMMA_TRANSLATE
    text("TranslateGemma 4B W"); number(bits); text(" NPU prototype\n");
#else
    text(layer == 34 ? "Gemma Stage 7 W" : "Gemma Stage 6 W"); number(bits); text(" layer "); number(layer); text("\n");
#endif
    module = LoadLibraryA("QnnHtp.dll"); if (!module) goto cleanup;
    get_providers = (Providers)GetProcAddress(module, "QnnInterface_getProviders");
    if (!get_providers || get_providers(&providers, &count)) goto cleanup;
    for (index = 0; index < count; ++index) if (providers[index]->prefix.api_version.core_api_version.major == 2 &&
        providers[index]->prefix.api_version.core_api_version.minor == 39) {
            api = &providers[index]->api; runtime_version = providers[index]->prefix.api_version; break;
        }
    if (!api) goto cleanup;
    code = api->log_create(log_callback, QNN_LOG_LEVEL_ERROR, &log); if (code) goto cleanup;
    code = api->backend_create(log, 0, &backend); if (code) goto cleanup;
    code = api->device_create(log, 0, &device); if (code) goto cleanup;
    code = api->context_create(backend, device, 0, &context); if (code) goto cleanup;
    PROFILE_END(PROFILE_QNN_INIT, qnn_init_started);
#ifndef GEMMA_TRANSLATE
    if (equal(failure_point, "benchmark-ffn")) {
        result = ffn_benchmark(api, context, host) ? 0 : 1;
        goto cleanup;
    }
    if (equal(failure_point, "resident-build-p0") || equal(failure_point, "resident-build-p1") ||
        equal(failure_point, "resident-build-p2") || equal(failure_point, "resident-quad-p0") ||
        equal(failure_point, "resident-quad-p1") || equal(failure_point, "resident-quad-p2")) {
        if (bits != 8 || layer != 34) { text("Resident probe requires W8 model bindings\n"); goto cleanup; }
        int quad = failure_point[9] == 'q';
        resident_build = 1;
        result = resident_probe_build(api, backend, device, &context, host,
            (u32)(failure_point[length(failure_point) - 1] - '0'), quad) ? 0 : 1;
        goto cleanup;
    }
    lane_probe = equal(failure_point, "resident-four-quad") ? 10 :
        equal(failure_point, "resident-four-pair") ? 9 :
        equal(failure_point, "resident-replay-mixed") ? 8 :
        equal(failure_point, "resident-replay-1") ? 6 :
        equal(failure_point, "resident-replay-2") ? 7 :
        equal(failure_point, "benchmark-partition-sharing") ? 5 :
        equal(failure_point, "benchmark-lane-partition-1") ? 3 :
        equal(failure_point, "benchmark-lane-partition-2") ? 4 :
        equal(failure_point, "benchmark-lane-tail") ? 2 : equal(failure_point, "benchmark-lanes");
    if (lane_probe && (bits != 8 || (layer == 34) != (lane_probe >= 2))) {
        text("Lane benchmark requires the matching W8 layer, tail or partition binding\n"); goto cleanup;
    }
#endif
    if (layer == 34 && (equal(failure_point, "selection-regression") || equal(failure_point, "build-selection"))) {
        result = selection_regression(api, context, host) ? 0 : 1;
        goto cleanup;
    }
    if (layer == 34 && equal(failure_point, "position-regression")) {
        result = position_regression(api, context, host) ? 0 : 1;
        goto cleanup;
    }
    if (layer == 34 && equal(failure_point, "build-bundle-512")) {
        result = bundle_build(api, backend, device, &context, host) && bundle_restore(api, backend, device, &context) ? 0 : 1;
        if (!result) text("PASS bundle built and restored; execution validation remains required\n");
        goto cleanup;
    }
    if (layer == 34 && equal(failure_point, "build-partitions-512")) {
        prompt_partitioned = 1;
        for (u32 partition = 0; partition < 3; ++partition) {
            partition_scope(partition); status("building partition", partition);
            if (!bundle_build(api, backend, device, &context, host) ||
                !bundle_restore(api, backend, device, &context)) goto cleanup;
        }
        result = 0; text("PASS partition bundles built and individually restored; execution remains required\n");
        goto cleanup;
    }
    if (layer == 34 && !lane_probe) {
        int restore_only = failure_point[0] == 'r';
        if (equal(failure_point, "build-decode-512")) prompt_rows = 1;
        if (equal(failure_point, "decode-check-512")) { restore_only = 1; prompt_chunk = 1; }
        prompt_bucket = equal(failure_point, "build-decode-512") || equal(failure_point, "prompt-512") || equal(failure_point, "restore-512") || equal(failure_point, "decode-check-512") ? 512 :
            equal(failure_point, "prompt-1024") || equal(failure_point, "restore-1024") ? 1024 :
            equal(failure_point, "prompt-2048") || equal(failure_point, "restore-2048") ? 2048 : 0;
        if (!prompt_bucket || (!restore_only && !prompt_build(api, context, host, prompt_bucket, 0))) goto cleanup;
#ifndef GEMMA_TRANSLATE
        while (allocation_count) if (!VirtualFree(allocations[--allocation_count], 0, 0x8000U)) ++cleanup_errors;
        text("Released construction weight buffers\n");
#endif
        PROFILE_START(restore_started);
        if (cleanup_errors || !(prompt_partitioned ? partitions_restore(api, backend, device, &context) :
            prompt_bundle ? bundle_restore(api, backend, device, &context) :
            prompt_restore(api, backend, device, &context, prompt_bucket))) goto cleanup;
        PROFILE_END(PROFILE_RESTORE, restore_started);
        if (equal(failure_point, "build-decode-512")) { text("PASS decode context built and restored\n"); result = 0; goto cleanup; }
    } else if (!lane_probe) {
    if (fail_at("context")) goto cleanup;
    started = now(); if (!gemma_block_build(&block, api, context, host, bits)) goto cleanup;
    timing("graph construction us", started); status("tensors", block.count);
    if (fail_at("graph")) goto cleanup;
    started = now(); code = api->graph_finalize(block.graph, 0, 0); status("graphFinalize", code);
    timing("graph finalization us", started); if (code) goto cleanup;
    if (fail_at("finalized")) goto cleanup;
    }
    PROFILE_START(rpc_started);
    rpc_module = LoadLibraryA("libcdsprpc.dll"); if (!rpc_module) rpc_module = LoadLibraryA("libadsprpc.dll");
    if (!rpc_module) goto cleanup;
    rpc_alloc = (RpcAlloc)GetProcAddress(rpc_module, "rpcmem_alloc");
    rpc_free = (RpcFree)GetProcAddress(rpc_module, "rpcmem_free");
    rpc_fd = (RpcFd)GetProcAddress(rpc_module, "rpcmem_to_fd");
    if (!rpc_alloc || !rpc_free || !rpc_fd) goto cleanup;
#ifndef GEMMA_TRANSLATE
    if (lane_probe) {
        u32 bytes = lane_probe >= 9 ? 2 * RESIDENT_SHARED_BYTES :
            lane_probe >= 6 ? RESIDENT_SHARED_BYTES : lane_probe >= 3 ? PROBE_SHARED_BYTES : LANE_SHARED_BYTES;
        shared = rpc_alloc(25, 1, (i32)bytes);
        if (!shared || (u64)shared % 4096U) { text("Cannot allocate aligned lane arena\n"); goto cleanup; }
        i32 fd = rpc_fd(shared);
        if (fd < 0) { text("Cannot map lane arena\n"); goto cleanup; }
        memset(shared, 0, bytes);
        if (lane_probe >= 6) {
            result = resident_probe_run(api, backend, device, &context, fd,
                lane_probe == 10 ? 4U : lane_probe == 6 ? 1U : 2U, lane_probe >= 9 ? 4U : 2U,
                lane_probe == 8) ? 0 : 1;
        } else if (lane_probe == 5) {
            result = partition_probe_sharing(api, backend, device, &context, host) &&
                partition_probe_replay(api, context, fd, 2) ? 0 : 1;
            if (!result) text("PASS final partition shared-weight restore and replay\n");
        } else
            result = (lane_probe >= 3 ? partition_probe_run(api, context, host, fd, (u32)lane_probe - 2) :
                      lane_benchmark(api, context, host, fd, lane_probe == 2)) ? 0 : 1;
        goto cleanup;
    }
#endif
    if (prompt_bucket) {
        u64 elapsed, runs[3], swap; u32 repeat;
        prompt_shared_bytes = 34ULL * (2U * (4U * prompt_bucket * 512U + 4096U) + 2U * (4U * 128U * 512U + 4096U));
        shared = rpc_alloc(25, 1, (i32)prompt_shared_bytes);
        if (!shared || (u64)shared % 4096) goto cleanup;
        memset(shared, 0xa5, prompt_shared_bytes);
        PROFILE_END(PROFILE_RPC, rpc_started);
    #ifdef GEMMA_TRANSLATE
        result = (u32)translate_run(api, backend, device, context, rpc_fd(shared));
        result = result == 1 ? 0 : result == 2 ? 2 : 1;
        goto cleanup;
    #endif
        if (!prompt_buffers(api, context, rpc_fd(shared), prompt_bucket)) goto cleanup;
        if (!prompt_execute(api, prompt_bucket, 253, 1, &elapsed)) goto cleanup;
        status("padded prompt us", elapsed);
        if (prompt_chunk == 1) { text("PASS incremental KV/logits\n"); result = 0; goto cleanup; }
        if (!prompt_execute(api, prompt_bucket, 256, 1, &elapsed)) goto cleanup;
        status("full prompt us", elapsed);
        for (repeat = 0; repeat < 3; ++repeat) {
            u64 hash = fingerprint(prompt_tensor(33, "logits")->buffer, 262208 * 2);
            if (!prompt_execute(api, prompt_bucket, 256, 0, &runs[repeat]) ||
                hash != fingerprint(prompt_tensor(33, "logits")->buffer, 262208 * 2)) goto cleanup;
            status("warm prompt us", runs[repeat]);
        }
        for (index = 0; index < 3; ++index) for (repeat = index + 1; repeat < 3; ++repeat)
            if (runs[repeat] < runs[index]) { swap = runs[index]; runs[index] = runs[repeat]; runs[repeat] = swap; }
        status("warm prompt tokens per second", 256000000ULL / runs[1]);
        if (runs[1] > 853333ULL) { text("FAIL prompt throughput below 300 tokens/s\n"); goto cleanup; }
        result = 0; goto cleanup;
    }
    shared = rpc_alloc(25, 1, SHARED_BYTES); if (!shared) goto cleanup;
    if ((u64)shared % 4096U) goto cleanup;
    memset(shared, 0xa5, SHARED_BYTES);
    if (!register_tensor(api, context, "past-key", rpc_fd(shared), 0)) goto cleanup;
    if (fail_at("registered")) goto cleanup;
    if (!register_tensor(api, context, "past-value", rpc_fd(shared), REGION_BYTES) ||
        !register_tensor(api, context, "k-rope", rpc_fd(shared), 2U * REGION_BYTES) ||
        !register_tensor(api, context, "v-projection", rpc_fd(shared), 2U * REGION_BYTES + ROW_REGION_BYTES)) goto cleanup;
    memset(find_tensor("past-key")->buffer, 0, CACHE_BYTES); memset(find_tensor("past-value")->buffer, 0, CACHE_BYTES);
    for (index = 0; index < 2048; ++index) cache_positions[index] = 0xffffffffU;
    if (!prepare_buffers()) goto cleanup;
    for (step = 0; step < 2; ++step) {
        u64 hashes[GEMMA_BLOCK_TENSORS], cache_hash;
        if (!prepare_step(step)) goto cleanup;
        cache_hash = cache_fingerprint();
        started = now(); code = api->graph_execute(block.graph, runtime_inputs, input_count, runtime_outputs, output_count, 0, 0);
        status("graphExecute", code); timing(step == 0 ? "first execution us" : "cached execution us", started);
        if (code || !guards_valid() || cache_hash != cache_fingerprint()) goto cleanup;
        if (fail_at("executed")) goto cleanup;
        if (!compare(step) || !compare_attention(step)) goto cleanup;
        for (index = 0; index < block.count; ++index) if (block.tensors[index].tensor.data.v1.type == QNN_TENSOR_TYPE_APP_READ)
            hashes[index] = fingerprint(block.tensors[index].buffer, block.tensors[index].bytes);
        for (index = 0; index < 3; ++index) {
            u32 tap;
            started = now(); code = api->graph_execute(block.graph, runtime_inputs, input_count, runtime_outputs, output_count, 0, 0);
            timing("warm execution us", started);
            if (code || !guards_valid() || cache_hash != cache_fingerprint()) goto cleanup;
            for (tap = 0; tap < block.count; ++tap) if (block.tensors[tap].tensor.data.v1.type == QNN_TENSOR_TYPE_APP_READ &&
                hashes[tap] != fingerprint(block.tensors[tap].buffer, block.tensors[tap].bytes)) goto cleanup;
        }
        if (step) {
            GemmaBlockTensor *attention = find_tensor("gqa");
            u64 original = fingerprint(attention->buffer, attention->bytes);
            u16 *mask = find_tensor("mask")->buffer;
            u32 row, column;
            for (row = 0; row < 24; ++row) for (column = 0; column < 2048; ++column) mask[row * 2051 + column] = 0xfbffU;
            code = api->graph_execute(block.graph, runtime_inputs, input_count, runtime_outputs, output_count, 0, 0);
            if (code || original == fingerprint(attention->buffer, attention->bytes) ||
                !guards_valid() || cache_hash != cache_fingerprint() || !prepare_step(step)) goto cleanup;
            code = api->graph_execute(block.graph, runtime_inputs, input_count, runtime_outputs, output_count, 0, 0);
            if (code || original != fingerprint(attention->buffer, attention->bytes) ||
                !guards_valid() || cache_hash != cache_fingerprint()) goto cleanup;
            text("PASS cached-row influence and restored replay\n");
        }
        cache_new_rows();
    }
    status("host KV copy bytes per step", 2U * ROW_BYTES);
    text("DDR traffic: unavailable (no hardware traffic counter requested)\n");
    if (failure_point[0]) goto cleanup;
    result = 0;
cleanup:
    ; PROFILE_START(cleanup_started);
    u64 cleanup_stage = now();
    if (api) {
        while (memory_count) { --memory_count; code = api->mem_deregister(&memory_handles[memory_count], 1); if (code) ++cleanup_errors; }
        timing("cleanup deregister us", cleanup_stage); cleanup_stage = now();
    #ifdef GEMMA_TRANSLATE
        if (!translate_release(api, rpc_free)) ++cleanup_errors;
    #endif
        for (u32 partition = 0; partition < 3; ++partition)
            if (partition_contexts[partition] && api->context_free(partition_contexts[partition], 0)) ++cleanup_errors;
        if (context && api->context_free(context, 0)) ++cleanup_errors;
        timing("cleanup contexts us", cleanup_stage); cleanup_stage = now();
    }
    if (shared && rpc_free) rpc_free(shared);
    if (rpc_module && !FreeLibrary(rpc_module)) ++cleanup_errors;
    if (api) {
        if (device && api->device_free(device)) ++cleanup_errors;
        if (backend && api->backend_free(backend)) ++cleanup_errors;
        if (log && api->log_free(log)) ++cleanup_errors;
    }
    if (module && !FreeLibrary(module)) ++cleanup_errors;
    timing("cleanup backend us", cleanup_stage); cleanup_stage = now();
    while (allocation_count) if (!VirtualFree(allocations[--allocation_count], 0, 0x8000U)) ++cleanup_errors;
    timing("cleanup allocations us", cleanup_stage);
    PROFILE_END(PROFILE_CLEANUP, cleanup_started);
    PROFILE_END(PROFILE_TOTAL, total_started);
#ifdef GEMMA_TRANSLATE_PROFILE
    if (frequency) {
        static const char *names[PROFILE_COUNT] = {
            "total", "arguments", "qnn_init", "restore_total", "context_read", "context_hash", "context_create",
            "rpc", "embedding_load", "buffers", "artifact_read", "artifact_hash",
            "prefill_prepare", "prefill_execute", "prefill_kv", "decode_prepare", "decode_execute", "decode_kv",
            "argmax", "output", "cleanup", "decode_setup", "cache_reset", "cache_transfer"
        };
        for (u32 phase = 0; phase < PROFILE_COUNT; ++phase) {
            text("PROFILE "); text(names[phase]); text(" us="); number(profile_ticks[phase] * 1000000 / (u64)frequency);
            text(" calls="); number(profile_calls[phase]); text("\n");
        }
        status("PROFILE first_token_us", profile_first_token ? (profile_first_token - total_started) * 1000000 / (u64)frequency : 0);
        status("PROFILE decode_min_us", profile_decode_min == ~(u64)0 ? 0 : profile_decode_min * 1000000 / (u64)frequency);
        status("PROFILE decode_max_us", profile_decode_max * 1000000 / (u64)frequency);
    }
#endif
    status("cleanup errors", cleanup_errors);
    if (cleanup_errors) result = 1;
    if (!result && lane_probe)
        text(lane_probe >= 6 ? "PASS W8 co-resident partition probe\n" :
             lane_probe >= 3 ? "PASS W8 final partition probe\n" : "PASS W8 independent lane parity\n");
    if (!result && !lane_probe && layer != 34)
        text(equal(failure_point, "benchmark-ffn") ? "PASS W8 FFN batched row parity\n" :
            "PASS block intermediates, cached rows, guard regions and warm determinism\n");
    if (!result && !lane_probe && layer == 34)
#ifndef GEMMA_TRANSLATE
    text(prompt_chunk == 1 ? "PASS incremental decode cleanup\n" : equal(failure_point, "envelope-regression") ? "PASS envelope regression cleanup\n" :
        equal(failure_point, "position-regression") ? "PASS position regression cleanup\n" :
        equal(failure_point, "selection-regression") || equal(failure_point, "build-selection") ? "PASS selection regression cleanup\n" :
        resident_build ? "PASS resident probe partition serialized\n" :
        equal(failure_point, "build-bundle-512") || equal(failure_point, "build-partitions-512") ||
        equal(failure_point, "build-decode-512") ? "PASS context build cleanup\n" :
        "PASS prompt restore, KV/logits, padding, determinism and throughput\n");
#else
    text("Translation complete\n");
#endif
#ifdef GEMMA_TRANSLATE
    status("translator result", result);
#else
    status("block runner result", result);
#endif
#ifdef GEMMA_TRANSLATE
    translate_quiet_finish();
#endif
#ifdef GEMMA_GUI
    gui_finished(result);
#else
    ExitProcess(result);
#endif
}