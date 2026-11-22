#include "probe_support.h"

__declspec(dllimport) void *GetCurrentProcess(void);
__declspec(dllimport) int GetProcessTimes(void *, u64 *, u64 *, u64 *, u64 *);
__declspec(dllimport) void *VirtualAlloc(void *, u64, u32, u32);
__declspec(dllimport) int VirtualFree(void *, u64, u32);
__declspec(dllimport) void *CreateFileA(const char *, u32, u32, void *, u32, u32, void *);
__declspec(dllimport) int CloseHandle(void *);
__declspec(dllimport) int GetFileSizeEx(void *, long long *);
__declspec(dllimport) u32 GetLastError(void);

#ifndef IMAGE_PARTITION_BLOCKS
#define IMAGE_PARTITION_BLOCKS 2
#endif
enum { WIDTH = 4096, MLP = 12288, HEADS = 32, DEPTH = 128, PREFIX = 32, MAX_ROWS = 1024,
       MATRIX_COUNT = 7, MAX_BLOCKS = IMAGE_PARTITION_BLOCKS, MAX_INPUTS = 1 + 4 + 2 * MAX_BLOCKS,
       PREFIX_INPUTS = 5, CACHE_OUTPUTS = 2 * MAX_BLOCKS,
       TENSORS = 80 * MAX_BLOCKS, TIMED_GROUP = 8, RUNS = 2 * TIMED_GROUP };
static _Float16 modulation[2][4][WIDTH], rope_cos[MAX_ROWS * DEPTH / 2],
    rope_sin[MAX_ROWS * DEPTH / 2], input[MAX_ROWS * WIDTH], reference[2][MAX_ROWS * WIDTH],
    ones[WIDTH], zero[WIDTH], attention_scale = 0.08838834765f;
static _Float16 prompt_hidden[PREFIX * WIDTH], prompt_modulation[4][WIDTH],
    prompt_cos[PREFIX * DEPTH / 2], prompt_sin[PREFIX * DEPTH / 2], causal_mask[PREFIX * PREFIX];
static i32 positions[MAX_ROWS];
static u32 rows, blocks, input_count, has_prefill;

typedef struct Matrix {
    u32 features, channels;
    i8 *packed;
    QnnScaleOffset scales[MLP];
} Matrix;
typedef struct Block {
    Matrix matrices[MATRIX_COUNT];
    _Float16 norms[2][DEPTH], cache[2][PREFIX * WIDTH];
} Block;
static Block layers[MAX_BLOCKS];

typedef struct Builder {
    const QnnInterfaceV2 *api;
    QnnGraphHandle graph;
    QnnTensor tensors[TENSORS];
    u32 dims[TENSORS][4];
    u32 param_values[8 * MAX_BLOCKS][4], param_count;
    char names[TENSORS][12];
    u32 count;
    int failed;
} Builder;
static Builder builder, prompt_builder;
static u32 prompt_args[PREFIX_INPUTS], prompt_outputs[CACHE_OUTPUTS];

static int fixture(int restoring) {
    static const u8 magic[] = {'Q', 'W', 'B', 'L', 'K', '0', '0'};
    u8 signature[8];
    u32 prefix_rows;
    if (!probe_read(signature, sizeof(signature)) || !probe_read(&rows, sizeof(rows)) ||
        !probe_read(&prefix_rows, sizeof(prefix_rows)) || (rows != 256 && rows != 1024) || prefix_rows != PREFIX)
        return 0;
    for (u32 i = 0; i < sizeof(magic); ++i) if (signature[i] != magic[i]) return 0;
    if (signature[7] != '1' && signature[7] != '2' && signature[7] != '3') return 0;
    has_prefill = signature[7] == '3';
    blocks = has_prefill ? 2 : signature[7] - '0';
    input_count = 5 + 2 * blocks;
    if (restoring && blocks != 2) return 0;
    u32 image_bytes = rows * WIDTH * sizeof(*input);
    if (blocks == 1 && !probe_read(layers[0].norms, sizeof(layers[0].norms))) return 0;
    if (!probe_read(modulation, blocks * sizeof(modulation[0])) ||
        !probe_read(rope_cos, rows * DEPTH) || !probe_read(rope_sin, rows * DEPTH) ||
        !probe_read(input, image_bytes)) return 0;
    if (blocks == 1 && !probe_read(layers[0].cache, sizeof(layers[0].cache))) return 0;
    for (u32 i = 0; i < blocks; ++i)
        if (!probe_read(reference[i], image_bytes)) return 0;
    if (has_prefill && (!probe_read(prompt_modulation, sizeof(prompt_modulation)) ||
        !probe_read(prompt_cos, sizeof(prompt_cos)) || !probe_read(prompt_sin, sizeof(prompt_sin)) ||
        !probe_read(prompt_hidden, sizeof(prompt_hidden)))) return 0;
    if (blocks == 2)
        for (u32 i = 0; i < blocks; ++i)
            if (!probe_read(layers[i].norms, sizeof(layers[i].norms)) ||
                !probe_read(layers[i].cache, sizeof(layers[i].cache))) return 0;
    if (restoring) return 1;
    for (u32 i = 0; i < WIDTH; ++i) ones[i] = 1;
    for (u32 i = 0; i < rows; ++i) positions[i] = (i32)i;
    for (u32 query = 0; query < PREFIX; ++query)
        for (u32 key = query + 1; key < PREFIX; ++key) causal_mask[query * PREFIX + key] = -8192;
    for (u32 layer = 0; layer < blocks; ++layer)
    for (u32 i = 0; i < MATRIX_COUNT; ++i) {
        Matrix *w = &layers[layer].matrices[i];
        w->features = i == 6 ? MLP : WIDTH;
        w->channels = i == 4 || i == 5 ? MLP : WIDTH;
        float scales[MLP];
        if (!probe_read(scales, w->channels * sizeof(*scales))) return 0;
        for (u32 col = 0; col < w->channels; ++col) {
            if (!(scales[col] > 0 && scales[col] <= 65504)) return 0;
            w->scales[col].scale = scales[col];
        }
        u32 bytes = w->features * w->channels;
        w->packed = VirtualAlloc(0, bytes, 0x3000, 4);
        if (!w->packed || !probe_read(w->packed, bytes)) return 0;
    }
    return probe_input_end();
}

static u32 tensor(Builder *b, u32 type, u32 dtype, u32 rank, const u32 *shape,
                   void *data, Matrix *matrix) {
    if (b->failed) return 0;
    if (b->count == TENSORS || !rank || rank > 4) {
        text("Block tensor table or rank limit exceeded\n"); b->failed = 1; return 0;
    }
    u32 id = b->count++;
    QnnTensor *t = &b->tensors[id];
    t->version = QNN_TENSOR_VERSION_1;
    char *name = b->names[id];
    name[0] = 't'; name[1] = (char)('0' + id / 100);
    name[2] = (char)('0' + id / 10 % 10); name[3] = (char)('0' + id % 10);
    t->data.v1.name = name;
    t->data.v1.type = type;
    t->data.v1.data_type = dtype;
    t->data.v1.rank = rank;
    t->data.v1.dimensions = b->dims[id];
    u32 bytes = dtype == QNN_DATATYPE_SFIXED_POINT_8 ? 1U : dtype == QNN_DATATYPE_FLOAT_16 ? 2U : 4U;
    for (u32 i = 0; i < rank; ++i) { b->dims[id][i] = shape[i]; bytes *= shape[i]; }
    QnnQuantizeParams *quant = &t->data.v1.quantize_params;
    quant->encoding_definition = matrix ? QNN_DEFINITION_DEFINED : QNN_DEFINITION_UNDEFINED;
    quant->quantization_encoding = matrix ? QNN_QUANTIZATION_ENCODING_AXIS_SCALE_OFFSET : QNN_QUANTIZATION_ENCODING_UNDEFINED;
    if (matrix) {
        quant->encoding.axis_scale_offset.scale_offset_count = matrix->channels;
        quant->encoding.axis_scale_offset.scale_offsets = matrix->scales;
    }
    if (type == QNN_TENSOR_TYPE_STATIC)
        t->data.v1.memory.client_buffer = (QnnClientBuffer){data, bytes};
    b->failed = !status(name, b->api->tensor_create_graph_tensor(b->graph, t));
    return id;
}

static u32 half_tensor(Builder *b, u32 type, u32 rank, const u32 *shape, void *data) {
    return tensor(b, type, QNN_DATATYPE_FLOAT_16, rank, shape, data, 0);
}

static QnnParam parameter(Builder *b, const char *name, const u32 *values, u32 count) {
    QnnParam param = {0};
    if (b->param_count == sizeof(b->param_values) / sizeof(*b->param_values) || !count || count > 4) {
        text("Block parameter table limit exceeded\n");
        b->failed = 1; return param;
    }
    u32 *storage = b->param_values[b->param_count++];
    for (u32 i = 0; i < count; ++i) storage[i] = values[i];
    u32 id = tensor(b, QNN_TENSOR_TYPE_STATIC, QNN_DATATYPE_UINT_32, 1, &count, storage, 0);
    param.name = name;
    param.type = QNN_PARAMTYPE_TENSOR;
    param.value.tensor = b->tensors[id];
    return param;
}

static QnnParam scalar(const char *name, u32 dtype, u32 value) {
    QnnParam output = {0};
    output.name = name;
    output.type = QNN_PARAMTYPE_SCALAR;
    output.value.scalar.data_type = dtype;
    output.value.scalar.value.uint32_value = value;
    return output;
}

static u32 op(Builder *b, const char *operation, const u32 *ids, u32 inputs, u32 rank, const u32 *shape,
              u32 type, QnnParam *params, u32 param_count) {
    u32 result = half_tensor(b, type, rank, shape, 0);
    if (b->failed) return 0;
    QnnTensor tensors[4];
    for (u32 i = 0; i < inputs; ++i) tensors[i] = b->tensors[ids[i]];
    QnnOpConfig config = {0};
    config.version = QNN_OPCONFIG_VERSION_1;
    config.data.v1 = (QnnOpConfigV1){
        .name = b->tensors[result].data.v1.name, .package_name = "qti.aisw", .type_name = operation,
        .parameter_count = param_count, .parameters = params, .input_count = inputs, .inputs = tensors,
        .output_count = 1, .outputs = b->tensors + result
    };
    b->failed = !status(operation, b->api->graph_add_node(b->graph, config));
    return result;
}

static u32 unary(Builder *b, const char *type, u32 a, u32 rank, const u32 *shape) {
    return op(b, type, &a, 1, rank, shape, QNN_TENSOR_TYPE_NATIVE, 0, 0);
}

static u32 binary(Builder *b, const char *type, u32 a, u32 c, u32 rank, const u32 *shape) {
    return op(b, type, (u32[]){a, c}, 2, rank, shape, QNN_TENSOR_TYPE_NATIVE, 0, 0);
}

static u32 transpose(Builder *b, u32 input_id, const u32 *shape, const u32 *perm) {
    QnnParam param = parameter(b, "perm", perm, 3);
    return op(b, "Transpose", &input_id, 1, 3, shape, QNN_TENSOR_TYPE_NATIVE, &param, 1);
}

static u32 project(Builder *b, u32 input_id, Matrix *w) {
    u32 id = tensor(b, QNN_TENSOR_TYPE_STATIC, QNN_DATATYPE_SFIXED_POINT_8, 2,
                   (u32[]){w->channels, w->features}, w->packed, w);
    QnnParam param = scalar("transpose_in1", QNN_DATATYPE_BOOL_8, 1);
    return op(b, "MatMul", (u32[]){input_id, id}, 2, 2, (u32[]){b->dims[input_id][0], w->channels},
              QNN_TENSOR_TYPE_NATIVE, &param, 1);
}

static u32 rotary(Builder *b, u32 x, u32 weight, u32 cosine, u32 sine, u32 offset, u32 tokens,
                   QnnParam epsilon, QnnParam axis) {
    const u32 flat[] = {tokens, HEADS, DEPTH}, by_head[] = {HEADS, tokens, DEPTH}, rope[] = {1, HEADS, tokens, DEPTH};
    x = unary(b, "Reshape", x, 3, flat);
    QnnParam norm[] = {epsilon, axis};
    x = op(b, "RmsNorm", (u32[]){x, weight}, 2, 3, flat, QNN_TENSOR_TYPE_NATIVE, norm, 2);
    x = transpose(b, x, by_head, (u32[]){1, 0, 2});
    x = unary(b, "Reshape", x, 4, rope);
    QnnParam options[] = {scalar("interleaved", QNN_DATATYPE_BOOL_8, 1),
                          scalar("rotary_embedding_dim", QNN_DATATYPE_UINT_32, DEPTH)};
    x = op(b, "RotaryEmbedding", (u32[]){x, cosine, sine, offset}, 4, 4, rope, QNN_TENSOR_TYPE_NATIVE, options, 2);
    return unary(b, "Reshape", x, 3, by_head);
}

static u32 block(Builder *b, u32 hidden, const u32 *cache, const u32 *mod, Block *layer, int final, u32 *kv_out) {
    u32 tokens = kv_out ? PREFIX : rows, key_tokens = tokens + (cache ? PREFIX : 0);
    const u32 h[] = {tokens, WIDTH}, wide[] = {tokens, MLP}, head[] = {HEADS, tokens, DEPTH};
    const u32 combined[] = {HEADS, key_tokens, DEPTH};
    const u32 scores[] = {HEADS, tokens, key_tokens};
    u32 gain = half_tensor(b, QNN_TENSOR_TYPE_STATIC, 1, (u32[]){WIDTH}, ones);
    u32 bias = half_tensor(b, QNN_TENSOR_TYPE_STATIC, 1, (u32[]){WIDTH}, zero);
    QnnParam epsilon = scalar("epsilon", QNN_DATATYPE_FLOAT_32, 0);
    epsilon.value.scalar.value.float_value = 1e-6f;
    QnnParam norm[] = {epsilon, parameter(b, "axes", (u32[]){1}, 1)};
    u32 x = op(b, "LayerNorm", (u32[]){hidden, gain, bias}, 3, 2, h, QNN_TENSOR_TYPE_NATIVE, norm, 2);
    x = binary(b, "ElementWiseMultiply", x, mod[0], 2, h);
    Matrix *w = layer->matrices;
    int last_prefill = kv_out && final;
    u32 q = last_prefill ? 0 : project(b, x, w), k = project(b, x, w + 1), v = project(b, x, w + 2);
    QnnParam head_axis = parameter(b, "axes", (u32[]){2}, 1);
    u32 cosine = half_tensor(b, QNN_TENSOR_TYPE_STATIC, 2, (u32[]){tokens, DEPTH / 2}, kv_out ? prompt_cos : rope_cos);
    u32 sine = half_tensor(b, QNN_TENSOR_TYPE_STATIC, 2, (u32[]){tokens, DEPTH / 2}, kv_out ? prompt_sin : rope_sin);
    u32 offset = tensor(b, QNN_TENSOR_TYPE_STATIC, QNN_DATATYPE_INT_32, 2, (u32[]){1, tokens}, positions, 0);
    u32 q_gain = last_prefill ? 0 : half_tensor(b, QNN_TENSOR_TYPE_STATIC, 1, (u32[]){DEPTH}, layer->norms[0]);
    u32 k_gain = half_tensor(b, QNN_TENSOR_TYPE_STATIC, 1, (u32[]){DEPTH}, layer->norms[1]);
    if (!last_prefill) q = rotary(b, q, q_gain, cosine, sine, offset, tokens, epsilon, head_axis);
    k = rotary(b, k, k_gain, cosine, sine, offset, tokens, epsilon, head_axis);
    v = unary(b, "Reshape", v, 3, (u32[]){tokens, HEADS, DEPTH});
    v = transpose(b, v, head, (u32[]){1, 0, 2});
    if (kv_out) {
        kv_out[0] = op(b, "Reshape", &k, 1, 3, head, QNN_TENSOR_TYPE_APP_READ, 0, 0);
        kv_out[1] = op(b, "Reshape", &v, 1, 3, head, QNN_TENSOR_TYPE_APP_READ, 0, 0);
        if (last_prefill) return hidden;
    } else {
        QnnParam cat = scalar("axis", QNN_DATATYPE_UINT_32, 1);
        k = op(b, "Concat", (u32[]){cache[0], k}, 2, 3, combined, QNN_TENSOR_TYPE_NATIVE, &cat, 1);
        v = op(b, "Concat", (u32[]){cache[1], v}, 2, 3, combined, QNN_TENSOR_TYPE_NATIVE, &cat, 1);
    }
    QnnParam transposed_key = scalar("transpose_in1", QNN_DATATYPE_BOOL_8, 1);
    u32 score = op(b, "MatMul", (u32[]){q, k}, 2, 3, scores, QNN_TENSOR_TYPE_NATIVE, &transposed_key, 1);
    u32 scale = half_tensor(b, QNN_TENSOR_TYPE_STATIC, 1, (u32[]){1}, &attention_scale);
    score = binary(b, "ElementWiseMultiply", score, scale, 3, scores);
    if (kv_out) {
        u32 mask = half_tensor(b, QNN_TENSOR_TYPE_STATIC, 3, (u32[]){1, PREFIX, PREFIX}, causal_mask);
        score = binary(b, "ElementWiseAdd", score, mask, 3, scores);
    }
    score = unary(b, "Softmax", score, 3, scores);
    u32 mixed = binary(b, "MatMul", score, v, 3, head);
    mixed = transpose(b, mixed, (u32[]){tokens, HEADS, DEPTH}, (u32[]){1, 0, 2});
    mixed = project(b, unary(b, "Reshape", mixed, 2, h), w + 3);
    mixed = binary(b, "ElementWiseMultiply", mixed, mod[1], 2, h);
    u32 residual = binary(b, "ElementWiseAdd", hidden, mixed, 2, h);
    x = op(b, "LayerNorm", (u32[]){residual, gain, bias}, 3, 2, h, QNN_TENSOR_TYPE_NATIVE, norm, 2);
    x = binary(b, "ElementWiseMultiply", x, mod[2], 2, h);
    u32 gate = project(b, x, w + 4), up = project(b, x, w + 5);
    u32 silu = binary(b, "ElementWiseMultiply", gate, unary(b, "Sigmoid", gate, 2, wide), 2, wide);
    x = project(b, binary(b, "ElementWiseMultiply", silu, up, 2, wide), w + 6);
    x = binary(b, "ElementWiseMultiply", x, mod[3], 2, h);
    return op(b, "ElementWiseAdd", (u32[]){residual, x}, 2, 2, h,
              final ? QNN_TENSOR_TYPE_APP_READ : QNN_TENSOR_TYPE_NATIVE, 0, 0);
}

static const char graph_name[] = "qwen_partition";
static const char prompt_graph_name[] = "qwen_prefix";
static const char context_name[] = "partition.qnnctx";

typedef struct ContextHeader {
    u32 magic, rows, prefix_rows, blocks, num_inputs, output_slot;
    u32 tensor_ids[MAX_INPUTS + 1];
    u64 binary_bytes;
} ContextHeader;
_Static_assert(sizeof(ContextHeader) == 32 + (MAX_INPUTS + 1) * sizeof(u32), "partition context envelope");

static int transfer(void *file, void *data, u64 bytes, int writing) {
    for (u64 offset = 0; offset < bytes;) {
        u32 count = bytes - offset > 1048576 ? 1048576 : (u32)(bytes - offset), transferred = 0;
        int ok = writing ? WriteFile(file, (u8 *)data + offset, count, &transferred, 0) :
            ReadFile(file, (u8 *)data + offset, count, &transferred, 0);
        if (!ok || !transferred) return 0;
        offset += transferred;
    }
    return 1;
}

static int save_context(const Builder *b, const ProbeDevice *device, const u32 *args, u32 result) {
    const QnnInterfaceV2 *api = device->api;
    ContextHeader header = {has_prefill ? 0x32504351U : 0x31504351U, rows, PREFIX, blocks, input_count, result, {0}, 0};
    u32 prefix_ids[PREFIX_INPUTS + CACHE_OUTPUTS];
    if (has_prefill) {
        for (u32 i = 0; i < PREFIX_INPUTS; ++i) prefix_ids[i] = prompt_builder.tensors[prompt_args[i]].data.v1.id;
        for (u32 i = 0; i < CACHE_OUTPUTS; ++i) prefix_ids[PREFIX_INPUTS + i] = prompt_builder.tensors[prompt_outputs[i]].data.v1.id;
    }
    for (u32 i = 0; i < input_count; ++i) header.tensor_ids[i] = b->tensors[args[i]].data.v1.id;
    header.tensor_ids[input_count] = b->tensors[result].data.v1.id;
    if (!status("Get partition binary size", api->context_get_binary_size(device->context, &header.binary_bytes)) ||
        !header.binary_bytes || header.binary_bytes > (1ULL << 30)) {
        text("Unsupported partition binary size\n"); return 0;
    }
    void *binary = VirtualAlloc(0, header.binary_bytes, 0x3000, 4);
    if (!binary) { text("Cannot allocate serialization buffer\n"); return 0; }
    u64 written = 0, started = now();
    int ok = status("Serialize partition", api->context_get_binary(device->context, binary, header.binary_bytes, &written)) &&
        written == header.binary_bytes;
    if (ok) {
        void *file = CreateFileA(context_name, 0x40000000U, 0, 0, 1, 0x80U, 0);
        if (file == (void *)(u64)-1) ok = 0;
        else {
            ok = transfer(file, &header, sizeof(header), 1) &&
                (!has_prefill || transfer(file, prefix_ids, sizeof(prefix_ids), 1)) && transfer(file, binary, written, 1);
            if (!CloseHandle(file)) ok = 0;
        }
    }
    if (!VirtualFree(binary, 0, 0x8000)) ok = 0;
    if (!ok) { text("Cannot persist partition context\n"); return 0; }
    status("Serialized partition payload bytes", written);
    status("Partition serialize and write us", elapsed(started));
    return 1;
}

static void argument(Builder *b, u32 slot, u32 id, const u32 *shape, u32 rank, u32 type) {
    QnnTensor *value = &b->tensors[slot];
    value->version = QNN_TENSOR_VERSION_1;
    value->data.v1.id = id; value->data.v1.type = type;
    value->data.v1.rank = rank; value->data.v1.dimensions = b->dims[slot];
    value->data.v1.data_type = QNN_DATATYPE_FLOAT_16;
    value->data.v1.quantize_params.encoding_definition = QNN_DEFINITION_UNDEFINED;
    value->data.v1.quantize_params.quantization_encoding = QNN_QUANTIZATION_ENCODING_UNDEFINED;
    for (u32 i = 0; i < rank; ++i) b->dims[slot][i] = shape[i];
}

static int restore_context(Builder *b, ProbeDevice *device, void *file, u32 *args, u32 *result) {
    ContextHeader header;
    long long size;
    if (!GetFileSizeEx(file, &size) || !transfer(file, &header, sizeof(header), 0) ||
        header.magic != (has_prefill ? 0x32504351U : 0x31504351U) || header.rows != rows || header.prefix_rows != PREFIX ||
        header.blocks != blocks || header.num_inputs != input_count ||
        header.output_slot < input_count || header.output_slot >= TENSORS ||
        !header.binary_bytes || header.binary_bytes > (1ULL << 30) ||
        size != (long long)(sizeof(header) + header.binary_bytes +
                            (has_prefill ? (PREFIX_INPUTS + CACHE_OUTPUTS) * sizeof(u32) : 0))) {
        text("Invalid serialized partition header\n"); return 0;
    }
    for (u32 i = 0; i <= input_count; ++i)
        for (u32 j = 0; j < i; ++j)
            if (header.tensor_ids[i] == header.tensor_ids[j]) { text("Duplicate partition tensor ID\n"); return 0; }
    u32 prefix_ids[PREFIX_INPUTS + CACHE_OUTPUTS];
    if (has_prefill) {
        if (!transfer(file, prefix_ids, sizeof(prefix_ids), 0)) { text("Invalid prefix graph IDs\n"); return 0; }
        for (u32 i = 0; i < PREFIX_INPUTS + CACHE_OUTPUTS; ++i)
            for (u32 j = 0; j < i; ++j)
                if (prefix_ids[i] == prefix_ids[j]) { text("Duplicate prefix graph tensor ID\n"); return 0; }
    }
    void *binary = VirtualAlloc(0, header.binary_bytes, 0x3000, 4);
    if (!binary) { text("Cannot allocate restore buffer\n"); return 0; }
    u64 started = now();
    int ok = transfer(file, binary, header.binary_bytes, 0);
    if (ok && status("Free empty partition context", device->api->context_free(device->context, 0))) {
        device->context = 0;
        ok = status("Restore partition", device->api->context_create_from_binary(device->backend, device->device,
            0, binary, header.binary_bytes, &device->context, 0));
    } else ok = 0;
    if (!VirtualFree(binary, 0, 0x8000)) ok = 0;
    if (!ok) { text("Cannot restore partition context\n"); return 0; }
    b->api = device->api;
    if (!status("Retrieve partition graph", b->api->graph_retrieve(device->context, graph_name, &b->graph))) return 0;
    argument(b, 0, header.tensor_ids[0], (u32[]){rows, WIDTH}, 2, QNN_TENSOR_TYPE_APP_WRITE);
    for (u32 i = 1; i < input_count; ++i)
        argument(b, i, header.tensor_ids[i], i < 5 ? (u32[]){1, WIDTH} : (u32[]){HEADS, PREFIX, DEPTH},
                 i < 5 ? 2 : 3, QNN_TENSOR_TYPE_APP_WRITE);
    for (u32 i = 0; i < input_count; ++i) args[i] = i;
    *result = header.output_slot;
    argument(b, *result, header.tensor_ids[input_count], (u32[]){rows, WIDTH}, 2, QNN_TENSOR_TYPE_APP_READ);
    if (has_prefill) {
        prompt_builder.api = device->api;
        if (!status("Retrieve causal prefix graph", device->api->graph_retrieve(device->context, prompt_graph_name,
                                                                              &prompt_builder.graph))) return 0;
        for (u32 i = 0; i < PREFIX_INPUTS; ++i) {
            prompt_args[i] = i;
            argument(&prompt_builder, i, prefix_ids[i], (u32[]){i ? 1U : PREFIX, WIDTH}, 2, QNN_TENSOR_TYPE_APP_WRITE);
        }
        for (u32 i = 0; i < CACHE_OUTPUTS; ++i) {
            prompt_outputs[i] = PREFIX_INPUTS + i;
            argument(&prompt_builder, PREFIX_INPUTS + i, prefix_ids[PREFIX_INPUTS + i],
                     (u32[]){HEADS, PREFIX, DEPTH}, 3, QNN_TENSOR_TYPE_APP_READ);
        }
    }
    status("Partition read and restore us", elapsed(started));
    return 1;
}

static int build(Builder *b, const ProbeDevice *device, u32 args[MAX_INPUTS], u32 *result) {
    b->api = device->api;
    if (!status("create block", b->api->graph_create(device->context, graph_name, 0, &b->graph))) return 0;
    args[0] = half_tensor(b, QNN_TENSOR_TYPE_APP_WRITE, 2, (u32[]){rows, WIDTH}, 0);
    for (u32 i = 0; i < 4; ++i)
        args[1 + i] = half_tensor(b, QNN_TENSOR_TYPE_APP_WRITE, 2, (u32[]){1, WIDTH}, 0);
    for (u32 i = 5; i < input_count; ++i)
        args[i] = half_tensor(b, QNN_TENSOR_TYPE_APP_WRITE, 3, (u32[]){HEADS, PREFIX, DEPTH}, 0);
    *result = args[0];
    for (u32 layer = 0; layer < blocks; ++layer)
        *result = block(b, *result, args + 5 + 2 * layer, args + 1, &layers[layer], layer + 1 == blocks, 0);
    if (b->failed) return 0;
    u64 started = now();
    int ok = status("block finalize", b->api->graph_finalize(b->graph, 0, 0));
    status("Graph finalize us", elapsed(started));
    return ok;
}

static int build_prefill(const ProbeDevice *device) {
    Builder *b = &prompt_builder;
    b->api = device->api;
    if (!status("create causal prefix graph", b->api->graph_create(device->context, prompt_graph_name, 0, &b->graph))) return 0;
    prompt_args[0] = half_tensor(b, QNN_TENSOR_TYPE_APP_WRITE, 2, (u32[]){PREFIX, WIDTH}, 0);
    for (u32 i = 0; i < 4; ++i)
        prompt_args[1 + i] = half_tensor(b, QNN_TENSOR_TYPE_APP_WRITE, 2, (u32[]){1, WIDTH}, 0);
    u32 hidden = prompt_args[0];
    for (u32 layer = 0; layer < blocks; ++layer)
        hidden = block(b, hidden, 0, prompt_args + 1, &layers[layer], layer + 1 == blocks, prompt_outputs + 2 * layer);
    if (b->failed) return 0;
    u64 started = now();
    int ok = status("causal prefix finalize", b->api->graph_finalize(b->graph, 0, 0));
    status("Prefix graph finalize us", elapsed(started));
    return ok;
}

static int parity(const _Float16 *actual, u32 step) {
    double sum = 0, norm = 0;
    float maximum = 0, maximum_expected = 0;
    u32 outside_mixed = 0;
    for (u32 i = 0; i < rows * WIDTH; ++i) {
        float value = actual[i], expected = reference[step][i];
        if (!(value >= -65504 && value <= 65504 && expected >= -65504 && expected <= 65504)) {
            text("Nonfinite block output or reference\n"); return 0;
        }
        float diff = value - expected;
        sum += (double)diff * diff;
        norm += (double)expected * expected;
        float abs = diff < 0 ? -diff : diff, magnitude = expected < 0 ? -expected : expected;
        if (abs > maximum) maximum = abs;
        if (magnitude > maximum_expected) maximum_expected = magnitude;
        if (abs > 0.125f + 0.02f * magnitude) ++outside_mixed;
    }
    status("Block values checked", rows * WIDTH);
    status("Block max absolute error x1e6", (u64)(maximum * 1000000));
    status("Block peak reference magnitude x1e3", (u64)(maximum_expected * 1000));
    status("Block values outside mixed tolerance", outside_mixed);
    if (!(norm > 0)) { text("Degenerate block reference\n"); return 0; }
    status("Block relative squared error x1e9", (u64)(sum / norm * 1e9));
    if (sum > norm * 0.00001 || maximum > 0.006f * maximum_expected || outside_mixed > rows * WIDTH / 100) {
        text("Block numerical tolerance failed\n"); return 0;
    }
    return 1;
}

static int cpu_time(u64 *total) {
    u64 creation, exit, kernel, user;
    if (!GetProcessTimes(GetCurrentProcess(), &creation, &exit, &kernel, &user)) return 0;
    *total = kernel + user;
    return 1;
}

typedef struct HtpPerformance {
    u32 type;
    u64 (*create)(u32, u32, u32 *);
    u64 (*destroy)(u32);
    u64 (*set)(u32, const void *const *);
} HtpPerformance;

static const HtpPerformance *performance(const QnnInterfaceV2 *api) {
    typedef u64 (*GetInfrastructure)(const HtpPerformance **);
    GetInfrastructure get = (GetInfrastructure)api->device_get_infrastructure;
    const HtpPerformance *result = 0;
    if (get && status("HTP performance infrastructure", get(&result)) && result && !result->type &&
        result->create && result->destroy && result->set) return result;
    text("Cannot resolve HTP performance infrastructure\n");
    return 0;
}

static int vote(const HtpPerformance *api, u32 id) {
    struct {
        u32 option, context, set_dcvs, dcvs, mode, set_latency, latency, set_sleep, sleep;
        u32 set_bus, bus_min, bus_target, bus_max, set_core, core_min, core_target, core_max;
    } config = {
        .option = 1, .context = id, .set_dcvs = 1, .mode = 0x10, .set_latency = 1, .latency = 40,
        .set_sleep = 1, .sleep = 1, .set_bus = 1, .bus_min = 0x80, .bus_target = 0x80, .bus_max = 0x80,
        .set_core = 1, .core_min = 0x80, .core_target = 0x80, .core_max = 0x80
    };
    _Static_assert(sizeof(config) == 68, "QNN HTP DCVS config ABI");
    const void *configs[] = {&config, 0};
    return status("HTP performance vote", api->set(id, configs));
}

static void summarize(u64 samples[RUNS], int fast, u64 cpu) {
    for (u32 i = 1; i < RUNS; ++i) {
        u64 sample = samples[i];
        u32 j = i;
        while (j && samples[j - 1] > sample) { samples[j] = samples[j - 1]; --j; }
        samples[j] = sample;
    }
    status(fast ? "Performance warm block median us" : "Default warm block median us", samples[RUNS / 2]);
    status(fast ? "Performance warm block p95 us" : "Default warm block p95 us", samples[(95 * RUNS + 99) / 100 - 1]);
    status(fast ? "Performance timed host CPU us" : "Default timed host CPU us", cpu / 10);
}

static int timed_group(Builder *b, const QnnTensor *inputs, QnnTensor *output, u64 *samples, u64 *cpu) {
    for (u32 i = 0; i < 2; ++i)
        if (!status("warmup", b->api->graph_execute(b->graph, inputs, input_count, output, 1, 0, 0))) return 0;
    u64 cpu_start, cpu_end;
    if (!cpu_time(&cpu_start)) { text("Cannot sample host CPU time\n"); return 0; }
    for (u32 i = 0; i < TIMED_GROUP; ++i) {
        u64 started = now();
        u64 code = b->api->graph_execute(b->graph, inputs, input_count, output, 1, 0, 0);
        samples[i] = elapsed(started);
        if (code) { status("execute block", code); return 0; }
    }
    if (!cpu_time(&cpu_end)) { text("Cannot sample host CPU time\n"); return 0; }
    *cpu += cpu_end - cpu_start;
    return 1;
}

static u64 fingerprint(const u8 *bytes, u32 count) {
    u64 hash = 14695981039346656037ULL;
    for (u32 i = 0; i < count; ++i) { hash ^= bytes[i]; hash *= 1099511628211ULL; }
    return hash;
}

static int input_control(Builder *b, const QnnTensor *inputs, QnnTensor *output, u8 *mapped_input, const void *original,
                         u32 input_bytes, const u8 *mapped_output, u32 bytes, const char *target) {
    const QnnInterfaceV2 *api = b->api;
    u64 baseline = fingerprint(mapped_output, bytes);
    memset(mapped_input, 0, input_bytes);
    if (!status("zero-input control", api->graph_execute(b->graph, inputs, input_count, output, 1, 0, 0))) return 0;
    if (baseline == fingerprint(mapped_output, bytes)) { text("Mapped input did not affect target output\n"); return 0; }
    memcpy(mapped_input, original, input_bytes);
    if (!status("restored-input control", api->graph_execute(b->graph, inputs, input_count, output, 1, 0, 0))) return 0;
    if (baseline != fingerprint(mapped_output, bytes)) { text("Input restoration was not deterministic\n"); return 0; }
    text("PASS influence and restoration: "); text(target); text("\n");
    return 1;
}

static int cache_parity(const _Float16 *actual, const _Float16 *expected) {
    double error = 0, energy = 0;
    for (u32 i = 0; i < PREFIX * WIDTH; ++i) {
        float a = actual[i], e = expected[i];
        if (!(a >= -65504 && a <= 65504 && e >= -65504 && e <= 65504)) {
            text("Nonfinite prefix cache value\n"); return 0;
        }
        double delta = (double)a - e;
        error += delta * delta;
        energy += (double)e * e;
    }
    if (!(energy > 0)) { text("Degenerate prefix oracle\n"); return 0; }
    status("Prefix cache relative squared error x1e9", (u64)(error / energy * 1e9));
    if (error > energy * 0.0001) { text("Prefix cache numerical tolerance failed\n"); return 0; }
    return 1;
}

static u64 cache_segment_hash(const _Float16 *cache, u32 first, u32 count) {
    u64 hash = 14695981039346656037ULL;
    for (u32 head = 0; head < HEADS; ++head) {
        const _Float16 *slice = cache + (head * PREFIX + first) * DEPTH;
        hash ^= fingerprint((const u8 *)slice, count * DEPTH * sizeof(*slice));
        hash *= 1099511628211ULL;
    }
    return hash;
}

static int causal_control(const QnnInterfaceV2 *api, const QnnTensor *args, QnnTensor *outputs,
                          _Float16 *prompt, const u8 *buffer, const u32 *decode_offsets) {
    u64 head[CACHE_OUTPUTS], tail[CACHE_OUTPUTS];
    for (u32 i = 0; i < CACHE_OUTPUTS; ++i) {
        const _Float16 *cache = (const _Float16 *)(buffer + decode_offsets[5 + i]);
        head[i] = cache_segment_hash(cache, 0, PREFIX - 1);
        tail[i] = cache_segment_hash(cache, PREFIX - 1, 1);
    }
    _Float16 *last = prompt + (PREFIX - 1) * WIDTH;
    for (u32 i = 0; i < WIDTH; ++i) last[i] = -last[i];
    if (!status("Changed last prompt token", api->graph_execute(prompt_builder.graph, args, PREFIX_INPUTS,
                outputs, CACHE_OUTPUTS, 0, 0))) return 0;
    u32 changed = 0;
    for (u32 i = 0; i < CACHE_OUTPUTS; ++i) {
        const _Float16 *cache = (const _Float16 *)(buffer + decode_offsets[5 + i]);
        if (head[i] != cache_segment_hash(cache, 0, PREFIX - 1)) {
            text("Future prompt token altered earlier cache rows\n"); return 0;
        }
        changed += tail[i] != cache_segment_hash(cache, PREFIX - 1, 1);
    }
    if (!changed) { text("Last prompt token did not change any cache output\n"); return 0; }
    memcpy(last, prompt_hidden + (PREFIX - 1) * WIDTH, WIDTH * sizeof(*last));
    if (!status("Restore last prompt token", api->graph_execute(prompt_builder.graph, args, PREFIX_INPUTS,
                outputs, CACHE_OUTPUTS, 0, 0))) return 0;
    for (u32 i = 0; i < CACHE_OUTPUTS; ++i) {
        const _Float16 *cache = (const _Float16 *)(buffer + decode_offsets[5 + i]);
        if (head[i] != cache_segment_hash(cache, 0, PREFIX - 1) ||
            tail[i] != cache_segment_hash(cache, PREFIX - 1, 1)) {
            text("Restored prompt did not reproduce the cache\n"); return 0;
        }
    }
    text("PASS last-token causal isolation and cache restoration\n");
    return 1;
}

static int prefill(const ProbeDevice *device, const RpcMemory *rpc, u32 offset, const u32 *decode_offsets,
                   const QnnMemHandle *decode_handles, const HtpPerformance *power) {
    const QnnInterfaceV2 *api = device->api;
    QnnTensor args[PREFIX_INPUTS], outputs[CACHE_OUTPUTS];
    QnnMemHandle handles[PREFIX_INPUTS] = {0};
    u8 *buffer = rpc->buffer;
    _Float16 *mapped_prompt = (_Float16 *)(buffer + offset);
    int ok = 0;
    memcpy(buffer + offset, prompt_hidden, sizeof(prompt_hidden));
    memcpy(buffer + offset + sizeof(prompt_hidden), prompt_modulation, sizeof(prompt_modulation));
    for (u32 i = 0; i < PREFIX_INPUTS; ++i) {
        args[i] = prompt_builder.tensors[prompt_args[i]];
        if (!register_tensor(api, device->context, &args[i], rpc, offset, handles + i)) goto done;
        offset += i ? sizeof(prompt_modulation[0]) : sizeof(prompt_hidden);
    }
    for (u32 i = 0; i < CACHE_OUTPUTS; ++i) {
        outputs[i] = prompt_builder.tensors[prompt_outputs[i]];
        outputs[i].data.v1.memory_type = QNN_TENSORMEMTYPE_MEMHANDLE;
        outputs[i].data.v1.memory.memory_handle = decode_handles[5 + i];
    }
    u32 id = 0;
    if (!status("Create prefix HTP power client", power->create(0, 0, &id))) goto done;
    ok = vote(power, id);
    if (ok) {
        u64 started = now();
        ok = status("Causal prefix execute", api->graph_execute(prompt_builder.graph, args, PREFIX_INPUTS,
                    outputs, CACHE_OUTPUTS, 0, 0));
        status("Causal prefix us", elapsed(started));
    }
    if (!status("Release prefix HTP power client", power->destroy(id))) ok = 0;
    if (!ok) goto done;
    for (u32 i = 0; ok && i < CACHE_OUTPUTS; ++i)
        ok = cache_parity((const _Float16 *)(buffer + decode_offsets[5 + i]), layers[i / 2].cache[i % 2]);
    if (ok) ok = causal_control(api, args, outputs, mapped_prompt, buffer, decode_offsets);
    if (ok) text("PASS native prefix cache reused by target graph via the same RPC handles\n");
done:
    for (u32 i = 0; i < PREFIX_INPUTS; ++i)
        if (handles[i] && !status("deregister prefix RPC view", api->mem_deregister(handles + i, 1))) ok = 0;
    return ok;
}

static int execute(Builder *b, const ProbeDevice *device, RpcMemory *rpc, const u32 ids[MAX_INPUTS], u32 output_id) {
    const QnnInterfaceV2 *api = device->api;
    u32 image_bytes = rows * WIDTH * sizeof(*input);
    u32 offsets[MAX_INPUTS + 1] = {0, image_bytes};
    for (u32 i = 1; i < input_count; ++i)
        offsets[i + 1] = offsets[i] + (i < 5 ? sizeof(modulation[0][0]) : sizeof(layers[0].cache[0]));
    u32 prefix_offset = offsets[input_count] + image_bytes;
    if (!probe_rpc_open(rpc, prefix_offset + (has_prefill ? sizeof(prompt_hidden) + sizeof(prompt_modulation) : 0)))
        return 0;
    u8 *buffer = rpc->buffer;
    memcpy(buffer + offsets[0], input, image_bytes);
    memcpy(buffer + offsets[1], modulation[0], sizeof(modulation[0]));
    if (!has_prefill)
        for (u32 layer = 0; layer < blocks; ++layer)
            memcpy(buffer + offsets[5 + 2 * layer], layers[layer].cache, sizeof(layers[layer].cache));
    QnnTensor inputs[MAX_INPUTS];
    for (u32 i = 0; i < input_count; ++i) inputs[i] = b->tensors[ids[i]];
    QnnTensor output = b->tensors[output_id];
    QnnMemHandle handles[MAX_INPUTS + 1] = {0};
    int ok = 0;
    for (u32 i = 0; i <= input_count; ++i)
        if (!register_tensor(api, device->context, i == input_count ? &output : inputs + i, rpc, offsets[i], handles + i)) goto done;
    u8 *result = buffer + offsets[input_count];
    const HtpPerformance *power = performance(api);
    if (!power || (has_prefill && !prefill(device, rpc, prefix_offset, offsets, handles, power))) goto done;
    u64 samples[2][RUNS], cpu[2] = {0};
    u64 reference_hash = 0;
    static const u32 modes[] = {0, 1, 1, 0};
    for (u32 group = 0; group < sizeof(modes) / sizeof(*modes); ++group) {
        u32 mode = modes[group], power_id = 0;
        if (mode && !status("Create HTP power client", power->create(0, 0, &power_id))) goto done;
        int measured = (!mode || vote(power, power_id)) &&
            timed_group(b, inputs, &output, &samples[mode][(group >= 2) * TIMED_GROUP], cpu + mode);
        if (mode && !status("Release HTP power client", power->destroy(power_id))) measured = 0;
        if (!measured || !parity((const _Float16 *)result, 0)) goto done;
        u64 current_hash = fingerprint(result, image_bytes);
        if (group && reference_hash != current_hash) { text("Power mode changed the block output\n"); goto done; }
        reference_hash = current_hash;
    }
    summarize(samples[0], 0, cpu[0]);
    summarize(samples[1], 1, cpu[1]);
    status("Step 0 output hash", reference_hash);
    if (!has_prefill)
        for (u32 layer = 0; layer < blocks; ++layer)
            if (!input_control(b, inputs, &output, buffer + offsets[6 + 2 * layer], layers[layer].cache[1],
                               sizeof(layers[layer].cache[1]), result, image_bytes, "cached-prefix values")) goto done;
    if (blocks == 2) {
        memcpy(buffer + offsets[1], modulation[1], sizeof(modulation[1]));
        if (!status("Late sigma execute", api->graph_execute(b->graph, inputs, input_count, &output, 1, 0, 0)) ||
            !parity((const _Float16 *)result, 1)) goto done;
        u64 late_hash = fingerprint(result, image_bytes);
        if (late_hash == reference_hash) { text("Later sigma output did not change\n"); goto done; }
        status("Late sigma output hash", late_hash);
        memcpy(buffer + offsets[1], modulation[0], sizeof(modulation[0]));
        if (!status("Restore early sigma", api->graph_execute(b->graph, inputs, input_count, &output, 1, 0, 0)) ||
            reference_hash != fingerprint(result, image_bytes)) {
            text("Restored sigma did not reproduce the original output\n"); goto done;
        }
        ok = 1;
    } else
        ok = input_control(b, inputs, &output, buffer + offsets[4], modulation[0][3], sizeof(modulation[0][3]),
                           result, image_bytes, "timestep modulation");
done:
    for (u32 i = 0; i <= input_count; ++i)
        if (handles[i] && !status("deregister RPC view", api->mem_deregister(handles + i, 1))) ok = 0;
    return ok;
}

void mainCRTStartup(void) {
    ProbeDevice device = {0};
    RpcMemory rpc = {0};
    u32 inputs[MAX_INPUTS], output;
    void *file = CreateFileA(context_name, 0x80000000U, 1, 0, 3, 0x80U, 0);
    int restoring = file != (void *)(u64)-1;
    if (!restoring && GetLastError() != 2) { text("Cannot open partition context\n"); ExitProcess(1); }
    int ready = fixture(restoring);
    if (!ready) text("Invalid block fixture\n");
    status("Image rows", rows);
    int ok = ready && QueryPerformanceFrequency(&frequency) && frequency > 0 && probe_device_open(&device, has_prefill) &&
        (restoring ? restore_context(&builder, &device, file, inputs, &output) :
         build(&builder, &device, inputs, &output) && (!has_prefill || build_prefill(&device))) &&
        execute(&builder, &device, &rpc, inputs, output);
    if (restoring) {
        if (!CloseHandle(file)) ok = 0;
    } else if (ok && blocks == 2) ok = save_context(&builder, &device, inputs, output);
    if (!probe_device_close(&device, &rpc)) ok = 0;
    for (u32 layer = 0; layer < blocks; ++layer)
        for (u32 i = 0; i < MATRIX_COUNT; ++i)
            if (layers[layer].matrices[i].packed && !VirtualFree(layers[layer].matrices[i].packed, 0, 0x8000)) ok = 0;
    if (ok) text(blocks == 2 ? "PASS Qwen W8 cached-prefix HTP partition\n" : "PASS Qwen W8 cached-prefix HTP block\n");
    ExitProcess(ok ? 0 : 1);
}
