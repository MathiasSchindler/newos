#define PROBE_LOG_STREAM ((u32)-12)
#define IMAGE_PARTITION_BLOCKS 5
#define mainCRTStartup image_block_probe_entry
#include "block_probe.c"
#undef mainCRTStartup

enum { COMPILE_MAGIC = 0x31505651, RUN_MAGIC = 0x31525651, SESSION_MAGIC = 0x31425651,
       CONTEXT_MAGIC = 0x31435651, CHANNELS = 64, WIDE = 1152, SCALE = 16, MAX_RUNS = 9, MAX_IMAGES = 16 };
static const char graph[] = "image_vae", context_path[] = "vae.qnnctx";
static u32 strides[] = {1, 1}, pads[][4] = {{0}, {1, 1, 1, 1}};
static _Float16 factor = 0.02946278255f;
static i32 shortcut_indices[2][WIDE / 2];
static void *weights[160];
static u32 weight_count;

typedef struct VaeContext {
    u32 magic, side, input_id, output_id;
    u64 bytes;
} VaeContext;

typedef struct VaeOps {
    Builder *b;
    QnnParam stride, pad[2], norm[2];
} VaeOps;

static QnnParam int_parameter(Builder *b, const char *name, u32 rank, const u32 *dims, u32 *data) {
    u32 id = tensor(b, QNN_TENSOR_TYPE_STATIC, QNN_DATATYPE_UINT_32, rank, dims, data, 0);
    QnnParam p = {.type = QNN_PARAMTYPE_TENSOR, .name = name};
    p.value.tensor = b->tensors[id];
    return p;
}

static u32 weight(Builder *b, u32 rank, const u32 *dims) {
    if (b->failed) return 0;
    u32 bytes = sizeof(_Float16);
    for (u32 i = 0; i < rank; ++i) bytes *= dims[i];
    if (weight_count == sizeof(weights) / sizeof(*weights)) {
        text("VAE weight table exceeded\n"); b->failed = 1; return 0;
    }
    void *data = VirtualAlloc(0, bytes, 0x3000, 4);
    if (data) weights[weight_count++] = data;
    if (!data || !probe_read(data, bytes)) {
        text("Incomplete VAE weight fixture\n"); b->failed = 1; return 0;
    }
    return half_tensor(b, QNN_TENSOR_TYPE_STATIC, rank, dims, data);
}

static u32 conv(const VaeOps *v, u32 x, u32 kernel, u32 channels, u32 type) {
    Builder *b = v->b;
    const u32 *s = b->dims[x];
    u32 filter = weight(b, 4, (u32[]){kernel, kernel, s[3], channels});
    u32 bias = weight(b, 1, &channels);
    QnnParam params[] = {v->stride, v->pad[kernel == 3]};
    return op(b, "Conv2d", (u32[]){x, filter, bias}, 3, 4, (u32[]){1, s[1], s[2], channels},
              type, params, 2);
}

static u32 norm(const VaeOps *v, u32 x) {
    Builder *b = v->b;
    const u32 *s = b->dims[x];
    u32 gain = weight(b, 1, s + 3);
    QnnParam params[] = {v->norm[0], v->norm[1]};
    return op(b, "RmsNorm", (u32[]){x, gain}, 2, 4, s, QNN_TENSOR_TYPE_NATIVE, params, 2);
}

static u32 norm_silu(const VaeOps *v, u32 x) {
    Builder *b = v->b;
    const u32 *s = b->dims[x];
    x = norm(v, x);
    return binary(b, "ElementWiseMultiply", x, unary(b, "Sigmoid", x, 4, s), 4, s);
}

static u32 residual(const VaeOps *v, u32 x, u32 out) {
    Builder *b = v->b;
    u32 shortcut = b->dims[x][3] == out ? x : conv(v, x, 1, out, QNN_TENSOR_TYPE_NATIVE);
    x = conv(v, norm_silu(v, x), 3, out, QNN_TENSOR_TYPE_NATIVE);
    x = conv(v, norm_silu(v, x), 3, out, QNN_TENSOR_TYPE_NATIVE);
    return binary(b, "ElementWiseAdd", shortcut, x, 4, b->dims[x]);
}

static u32 attention(const VaeOps *v, u32 input_id) {
    Builder *b = v->b;
    const u32 *s = b->dims[input_id];
    u32 rows = s[1] * s[2], dims[] = {rows, WIDE}, matrix[] = {rows, rows};
    u32 x = norm(v, input_id), qkv[3];
    for (u32 i = 0; i < 3; ++i)
        qkv[i] = unary(b, "Reshape", conv(v, x, 1, WIDE, QNN_TENSOR_TYPE_NATIVE), 2, dims);
    QnnParam t = scalar("transpose_in1", QNN_DATATYPE_BOOL_8, 1);
    u32 score = op(b, "MatMul", qkv, 2, 2, matrix, QNN_TENSOR_TYPE_NATIVE, &t, 1);
    u32 scale = half_tensor(b, QNN_TENSOR_TYPE_STATIC, 1, (u32[]){1}, &factor);
    score = binary(b, "ElementWiseMultiply", score, scale, 2, matrix);
    score = unary(b, "Softmax", score, 2, matrix);
    x = binary(b, "MatMul", score, qkv[2], 2, dims);
    x = conv(v, unary(b, "Reshape", x, 4, s), 1, WIDE, QNN_TENSOR_TYPE_NATIVE);
    return binary(b, "ElementWiseAdd", input_id, x, 4, s);
}

static u32 resize(Builder *b, u32 x) {
    const u32 *s = b->dims[x];
    return unary(b, "ResizeNearestNeighbor", x, 4, (u32[]){1, 2 * s[1], 2 * s[2], s[3]});
}

static u32 upsample(const VaeOps *v, u32 x, u32 origin, u32 stage) {
    Builder *b = v->b;
    u32 out = b->dims[x][3];
    if (b->dims[origin][3] != out) {
        // In the first frame every 2x2 shortcut tile repeats one source channel.
        u32 slot = stage == 2;
        for (u32 i = 0; i < out; ++i) shortcut_indices[slot][i] = (i32)(2 * i + slot);
        u32 idx = tensor(b, QNN_TENSOR_TYPE_STATIC, QNN_DATATYPE_INT_32, 1, &out, shortcut_indices[slot], 0);
        QnnParam axis = scalar("axis", QNN_DATATYPE_INT_32, 3);
        const u32 *s = b->dims[origin];
        origin = op(b, "Gather", (u32[]){origin, idx}, 2, 4, (u32[]){1, s[1], s[2], out},
                    QNN_TENSOR_TYPE_NATIVE, &axis, 1);
    }
    x = conv(v, resize(b, x), 3, out, QNN_TENSOR_TYPE_NATIVE);
    return binary(b, "ElementWiseAdd", x, resize(b, origin), 4, b->dims[x]);
}

static int save_vae(const ProbeDevice *d, VaeContext *h) {
    if (!status("VAE binary size", d->api->context_get_binary_size(d->context, &h->bytes)) ||
        !h->bytes || h->bytes > (1ULL << 30)) { text("Unsupported VAE context size\n"); return 0; }
    void *payload = VirtualAlloc(0, h->bytes, 0x3000, 4);
    if (!payload) { text("Cannot allocate VAE serialization buffer\n"); return 0; }
    u64 written = 0;
    int ok = status("Serialize VAE", d->api->context_get_binary(d->context, payload, h->bytes, &written)) &&
        written == h->bytes;
    if (ok) {
        void *file = CreateFileA(context_path, 0x40000000U, 0, 0, 1, 0x80U, 0);
        if (file == (void *)(u64)-1) ok = 0;
        else {
            ok = transfer(file, h, sizeof(*h), 1) && transfer(file, payload, written, 1);
            if (!CloseHandle(file)) ok = 0;
        }
    }
    if (!VirtualFree(payload, 0, 0x8000)) ok = 0;
    if (!ok) text("Cannot save VAE context\n");
    return ok;
}

static int compile_vae(ProbeDevice *d, u32 side) {
    Builder *b = &builder;
    b->api = d->api;
    if (!status("Create VAE graph", b->api->graph_create(d->context, graph, 0, &b->graph))) return 0;
    VaeOps v = {
        .b = b, .stride = int_parameter(b, "stride", 1, (u32[]){2}, strides),
        .pad = {int_parameter(b, "pad_amount", 2, (u32[]){2, 2}, pads[0]),
                int_parameter(b, "pad_amount", 2, (u32[]){2, 2}, pads[1])},
    };
    v.norm[0] = scalar("epsilon", QNN_DATATYPE_FLOAT_32, 0);
    v.norm[0].value.scalar.value.float_value = 1e-12f;
    v.norm[1] = parameter(b, "axes", (u32[]){3}, 1);
    u32 in = half_tensor(b, QNN_TENSOR_TYPE_APP_WRITE, 4, (u32[]){1, side, side, CHANNELS}, 0);
    u32 x = conv(&v, in, 1, CHANNELS, QNN_TENSOR_TYPE_NATIVE);
    x = conv(&v, x, 3, WIDE, QNN_TENSOR_TYPE_NATIVE);
    x = residual(&v, x, WIDE);
    x = attention(&v, x);
    x = residual(&v, x, WIDE);
    for (u32 stage = 0; stage < 5 && !b->failed; ++stage) {
        u32 origin = x, out = WIDE >> (stage > 1 ? stage - 1 : 0);
        for (u32 unit = 0; unit < 3; ++unit) x = residual(&v, x, out);
        if (stage < 4) x = upsample(&v, x, origin, stage);
    }
    x = conv(&v, norm_silu(&v, x), 3, 4, QNN_TENSOR_TYPE_APP_READ);
    if (b->failed) return 0;
    if (!probe_input_end()) { text("Unexpected trailing VAE weights\n"); return 0; }
    u64 started = now();
    if (!status("Finalize VAE graph", b->api->graph_finalize(b->graph, 0, 0))) return 0;
    status("VAE graph finalize us", elapsed(started));
    VaeContext h = {CONTEXT_MAGIC, side, b->tensors[in].data.v1.id, b->tensors[x].data.v1.id, 0};
    return save_vae(d, &h);
}

static int restore_vae(ProbeDevice *d, u32 side) {
    void *file = CreateFileA(context_path, 0x80000000U, 1, 0, 3, 0x80U, 0);
    if (file == (void *)(u64)-1) { text("Missing VAE context\n"); return 0; }
    VaeContext h;
    long long total;
    int ok = GetFileSizeEx(file, &total) && transfer(file, &h, sizeof(h), 0) &&
        h.magic == CONTEXT_MAGIC && h.side == side && h.input_id != h.output_id &&
        h.bytes && h.bytes <= (1ULL << 30) && total == (long long)(sizeof(h) + h.bytes);
    void *payload = ok ? VirtualAlloc(0, h.bytes, 0x3000, 4) : 0;
    ok = payload && transfer(file, payload, h.bytes, 0);
    if (!CloseHandle(file)) ok = 0;
    if (ok) ok = status("Release empty VAE context", d->api->context_free(d->context, 0));
    if (ok) {
        d->context = 0;
        ok = status("Restore VAE context", d->api->context_create_from_binary(
            d->backend, d->device, 0, payload, h.bytes, &d->context, 0));
    }
    if (payload && !VirtualFree(payload, 0, 0x8000)) ok = 0;
    if (!ok) { text("Cannot read and restore VAE context\n"); return 0; }
    builder.api = d->api;
    argument(&builder, 0, h.input_id, (u32[]){1, side, side, CHANNELS}, 4, QNN_TENSOR_TYPE_APP_WRITE);
    argument(&builder, 1, h.output_id, (u32[]){1, side * SCALE, side * SCALE, 4}, 4, QNN_TENSOR_TYPE_APP_READ);
    return status("Retrieve VAE graph", d->api->graph_retrieve(d->context, graph, &builder.graph));
}

static int execute_vae(const ProbeDevice *d, const HtpPerformance *power, u32 runs) {
    u32 vote_id = 0;
    if (!status("Create VAE vote", power->create(0, 0, &vote_id))) return 0;
    int ok = vote(power, vote_id);
    u64 cpu_start = 0, cpu_end = 0;
    if (ok && !cpu_time(&cpu_start)) { text("Cannot sample VAE host CPU time\n"); ok = 0; }
    for (u32 i = 0; i < runs && ok; ++i) {
        u64 started = now();
        u64 code = d->api->graph_execute(builder.graph, builder.tensors, 1, builder.tensors + 1, 1, 0, 0);
        u64 us = elapsed(started);
        ok = status("Execute VAE graph", code);
        status("VAE HTP run us", us);
    }
    if (ok && !cpu_time(&cpu_end)) { text("Cannot sample VAE host CPU time\n"); ok = 0; }
    if (ok) status("VAE HTP runs host CPU us", (cpu_end - cpu_start) / 10);
    if (!status("Release VAE vote", power->destroy(vote_id))) ok = 0;
    return ok;
}

static int decode_vae(ProbeDevice *d, RpcMemory *rpc, u32 side, u32 runs, u32 images, int session) {
    u32 input_bytes = side * side * CHANNELS * sizeof(_Float16);
    u32 output_bytes = side * side * SCALE * SCALE * 4 * sizeof(_Float16);
    u64 started = now();
    if (!restore_vae(d, side) || !probe_rpc_open(rpc, input_bytes + output_bytes)) return 0;
    QnnMemHandle handles[2] = {0};
    int ok = register_tensor(d->api, d->context, builder.tensors, rpc, 0, handles) &&
        register_tensor(d->api, d->context, builder.tensors + 1, rpc, input_bytes, handles + 1);
    status("VAE restore and bind us", elapsed(started));
    const HtpPerformance *power = ok ? performance(d->api) : 0;
    ok = power != 0;
    for (u32 i = 0; i < images && ok; ++i) {
        if (!probe_read(rpc->buffer, input_bytes) || (!session && !probe_input_end())) {
            text("Invalid VAE latent payload\n"); ok = 0; break;
        }
        if (!execute_vae(d, power, runs)) { ok = 0; break; }
        text("PASS native HTP VAE\n");
        if (!transfer(GetStdHandle((u32)-11), (u8 *)rpc->buffer + input_bytes, output_bytes, 1)) {
            text("Cannot write VAE pixel output\n"); ok = 0;
        }
    }
    if (ok && session && !probe_input_end()) { text("Unexpected trailing VAE input\n"); ok = 0; }
    for (u32 i = 0; i < 2; ++i)
        if (handles[i] && !status("Release VAE view", d->api->mem_deregister(handles + i, 1))) ok = 0;
    return ok;
}

void mainCRTStartup(void) {
    u32 h[3];
    if (!probe_read(h, sizeof(h)) || (h[1] != 16 && h[1] != 32) ||
        (h[0] == COMPILE_MAGIC ? h[2] != 0 : !h[2] ||
         (h[0] == RUN_MAGIC ? h[2] > MAX_RUNS : h[0] != SESSION_MAGIC || h[2] > MAX_IMAGES))) {
        text("Invalid VAE input header\n"); ExitProcess(1);
    }
    int compiling = h[0] == COMPILE_MAGIC, session = h[0] == SESSION_MAGIC;
    ProbeDevice device = {0};
    RpcMemory rpc = {0};
    int timer = QueryPerformanceFrequency(&frequency) && frequency > 0;
    u64 started = timer ? now() : 0;
    int ok = timer && probe_device_open(&device, 0);
    if (!compiling && ok) status("VAE device open us", elapsed(started));
    if (ok) ok = compiling ? compile_vae(&device, h[1]) :
        decode_vae(&device, &rpc, h[1], session ? 1 : h[2], session ? h[2] : 1, session);
    if (timer) started = now();
    if (!probe_device_close(&device, &rpc)) ok = 0;
    while (weight_count)
        if (!VirtualFree(weights[--weight_count], 0, 0x8000)) ok = 0;
    if (!compiling && timer) status("VAE teardown us", elapsed(started));
    text(ok ? (compiling ? "PASS compiled VAE context\n" : "PASS VAE runner closed\n") : "VAE request failed\n");
    ExitProcess(!ok);
}
