#include "probe_support.h"

enum { WIDTH = 4096, MAX_ROWS = 1024, CHECKS = 256, RUNS = 15 };
static u16 source[WIDTH * WIDTH];
static i8 weights[WIDTH * WIDTH];
static QnnScaleOffset scales[WIDTH];
static _Float16 input[MAX_ROWS * WIDTH], output[MAX_ROWS * WIDTH];
static float bf16(u16 bits) {
    union { u32 bits; float value; } fp = {(u32)bits << 16};
    return fp.value;
}

static float absolute(float value) { return value < 0 ? -value : value; }

static int prepare(void) {
    if (!probe_read(source, sizeof(source))) { text("Expected a complete BF16 projection on stdin\n"); return 0; }
    if (!probe_input_end()) {
        text("Unexpected data after BF16 projection\n"); return 0;
    }
    for (u32 row = 0; row < WIDTH; ++row) {
        const u16 *original = source + row * WIDTH;
        i8 *packed = weights + row * WIDTH;
        float max = 0;
        for (u32 col = 0; col < WIDTH; ++col) {
            u16 bits = original[col];
            if ((bits & 0x7f80U) == 0x7f80U) { text("Nonfinite BF16 weight\n"); return 0; }
            float magnitude = absolute(bf16(bits));
            if (magnitude > max) max = magnitude;
        }
        float scale = max > 0 ? max / 127.0f : 1.0f;
        scales[row].scale = scale;
        for (u32 col = 0; col < WIDTH; ++col) {
            float value = bf16(original[col]) / scale;
            i32 rounded = (i32)(value + (value < 0 ? -0.5f : 0.5f));
            packed[col] = (i8)(rounded < -127 ? -127 : rounded > 127 ? 127 : rounded);
        }
    }
    u32 seed = 0x917adc61;
    for (u32 i = 0; i < MAX_ROWS * WIDTH; ++i) {
        seed ^= seed << 13; seed ^= seed >> 17; seed ^= seed << 5;
        input[i] = (_Float16)(((i32)(seed & 1023) - 512) / 512.0f);
    }
    return 1;
}

static QnnTensor tensor(const char *name, u32 type, u32 dtype, u32 *dims, void *buffer, u32 bytes) {
    QnnTensor value = {0};
    value.version = QNN_TENSOR_VERSION_1;
    value.data.v1.name = name;
    value.data.v1.type = type;
    value.data.v1.data_type = dtype;
    value.data.v1.quantize_params.encoding_definition = QNN_DEFINITION_UNDEFINED;
    value.data.v1.quantize_params.quantization_encoding = QNN_QUANTIZATION_ENCODING_UNDEFINED;
    value.data.v1.rank = 2;
    value.data.v1.dimensions = dims;
    value.data.v1.memory.client_buffer.data = buffer;
    value.data.v1.memory.client_buffer.data_size = bytes;
    return value;
}

static int validate(u32 rows, const _Float16 *values) {
    for (u32 i = 0; i < rows * WIDTH; ++i) {
        float value = values[i];
        if (!(value >= -65504.0f && value <= 65504.0f)) {
            text("Nonfinite HTP output\n"); return 0;
        }
    }
    double error = 0, quant_error = 0, energy = 0, original_energy = 0;
    float maximum = 0;
    for (u32 i = 0; i < CHECKS; ++i) {
        u32 row = (i * 97U + 3) % rows, col = (i * 1987U + 29) % WIDTH;
        const _Float16 *x = input + row * WIDTH;
        const i8 *w = weights + col * WIDTH;
        const u16 *original = source + col * WIDTH;
        double packed = 0, original_value = 0;
        for (u32 k = 0; k < WIDTH; ++k) {
            packed += (double)x[k] * w[k];
            original_value += (double)x[k] * bf16(original[k]);
        }
        packed *= scales[col].scale;
        float diff = values[row * WIDTH + col] - (float)packed;
        float quant_diff = (float)(packed - original_value);
        error += (double)diff * diff;
        energy += packed * packed;
        quant_error += (double)quant_diff * quant_diff;
        original_energy += original_value * original_value;
        if (absolute(diff) > maximum) maximum = absolute(diff);
    }
    status("Oracle projections checked", CHECKS);
    status("HTP max absolute error x1e6", (u64)(maximum * 1000000));
    if (energy <= 0 || original_energy <= 0) {
        text("Degenerate projection oracle\n"); return 0;
    }
    status("HTP versus packed oracle relative squared error x1e9", (u64)(1e9 * error / energy));
    status("Packed versus BF16 oracle relative squared error x1e9", (u64)(1e9 * quant_error / original_energy));
    if (error > 0.0001 * energy || maximum > 0.05f) {
        text("HTP numerical tolerance failed\n"); return 0;
    }
    return 1;
}

static void summarize(const char *median, const char *p95, u64 *samples) {
    for (u32 i = 1; i < RUNS; ++i) {
        u64 duration = samples[i];
        u32 j = i;
        while (j && samples[j - 1] > duration) { samples[j] = samples[j - 1]; --j; }
        samples[j] = duration;
    }
    status(median, samples[RUNS / 2]);
    status(p95, samples[(95 * RUNS + 99) / 100 - 1]);
}

static int benchmark(const QnnInterfaceV2 *api, QnnContextHandle context, QnnGraphHandle graph, u32 rows,
                     QnnTensor *x, QnnTensor *y, const RpcMemory *rpc) {
    QnnTensor mapped_x = *x, mapped_y = *y;
    QnnMemHandle handles[2] = {0};
    int ok = 0;
    if (!register_tensor(api, context, &mapped_x, rpc, 0, &handles[0]) ||
        !register_tensor(api, context, &mapped_y, rpc, sizeof(input), &handles[1])) goto done;
    u64 samples[2][RUNS];
    _Float16 *mapped = (_Float16 *)((u8 *)rpc->buffer + sizeof(input));
    for (u32 i = 0; i < RUNS + 4; ++i)
        for (u32 pass = 0; pass < 2; ++pass) {
            u32 mode = (i + pass) % 2;
            u64 started = now();
            u64 code = api->graph_execute(graph, mode ? &mapped_x : x, 1, mode ? &mapped_y : y, 1, 0, 0);
            u64 duration = elapsed(started);
            if (code) { status("graph execute", code); goto done; }
            if (i >= 4) samples[mode][i - 4] = duration;
        }
    summarize("Raw I/O warm median us", "Raw I/O warm p95 us", samples[0]);
    summarize("Mapped I/O warm median us", "Mapped I/O warm p95 us", samples[1]);
    for (u32 i = 0; i < rows * WIDTH; ++i) {
        union { _Float16 value; u16 bits; } raw = {output[i]}, shared = {mapped[i]};
        if (raw.bits != shared.bits) { text("Raw and mapped HTP outputs differ\n"); goto done; }
    }
    status("Raw and mapped output values matched", rows * WIDTH);
    ok = validate(rows, mapped);
done:
    for (u32 i = 0; i < 2; ++i)
        if (handles[i] && !status("deregister RPC view", api->mem_deregister(handles + i, 1))) ok = 0;
    return ok;
}

static int project(const QnnInterfaceV2 *api, QnnContextHandle context, u32 rows, const RpcMemory *rpc) {
    QnnGraphHandle graph = 0;
    const char *name = rows == 256 ? "qwen_projection_256" : "qwen_projection_1024";
    status("Latent rows", rows);
    if (!status("graph create", api->graph_create(context, name, 0, &graph))) return 0;
    u32 shape[] = {rows, WIDTH}, weight_shape[] = {WIDTH, WIDTH};
    QnnTensor args[] = {
        tensor("activations", QNN_TENSOR_TYPE_APP_WRITE, QNN_DATATYPE_FLOAT_16, shape, 0, 0),
        tensor("projection", QNN_TENSOR_TYPE_STATIC, QNN_DATATYPE_SFIXED_POINT_8, weight_shape, weights, sizeof(weights))
    };
    QnnTensor result = tensor("projected", QNN_TENSOR_TYPE_APP_READ, QNN_DATATYPE_FLOAT_16, shape, 0, 0);
    QnnQuantizeParams *quant = &args[1].data.v1.quantize_params;
    quant->encoding_definition = QNN_DEFINITION_DEFINED;
    quant->quantization_encoding = QNN_QUANTIZATION_ENCODING_AXIS_SCALE_OFFSET;
    quant->encoding.axis_scale_offset.scale_offset_count = WIDTH;
    quant->encoding.axis_scale_offset.scale_offsets = scales;
    for (u32 i = 0; i < 2; ++i)
        if (!status("input tensor", api->tensor_create_graph_tensor(graph, args + i))) return 0;
    if (!status("output tensor", api->tensor_create_graph_tensor(graph, &result))) return 0;
    QnnParam transpose = {0};
    transpose.type = QNN_PARAMTYPE_SCALAR;
    transpose.name = "transpose_in1";
    transpose.value.scalar.data_type = QNN_DATATYPE_BOOL_8;
    transpose.value.scalar.value.uint32_value = 1;
    QnnOpConfig op = {0};
    op.version = QNN_OPCONFIG_VERSION_1;
    op.data.v1 = (QnnOpConfigV1){
        .name = "q_projection", .package_name = "qti.aisw", .type_name = "MatMul",
        .parameter_count = 1, .parameters = &transpose, .input_count = 2, .inputs = args,
        .output_count = 1, .outputs = &result
    };
    if (!status("add MatMul", api->graph_add_node(graph, op))) return 0;
    u64 started = now();
    if (!status("graph finalize", api->graph_finalize(graph, 0, 0))) return 0;
    status("Graph finalize us", elapsed(started));
    args[0].data.v1.memory.client_buffer = (QnnClientBuffer){input, rows * WIDTH * sizeof(*input)};
    result.data.v1.memory.client_buffer = (QnnClientBuffer){output, rows * WIDTH * sizeof(*output)};
    return benchmark(api, context, graph, rows, args, &result, rpc);
}

void mainCRTStartup(void) {
    int ok = 0;
    ProbeDevice device = {0};
    RpcMemory rpc = {0};
    if (QueryPerformanceFrequency(&frequency) && frequency > 0 && prepare() && probe_device_open(&device, 0) &&
        probe_rpc_open(&rpc, sizeof(input) + sizeof(output))) {
        memcpy(rpc.buffer, input, sizeof(input));
        ok = project(device.api, device.context, 256, &rpc) && project(device.api, device.context, 1024, &rpc);
    }
    if (!probe_device_close(&device, &rpc)) ok = 0;
    if (ok) text("PASS real-weight Qwen W8 HTP projection\n");
    ExitProcess(ok ? 0 : 1);
}
