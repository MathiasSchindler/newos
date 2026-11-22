/* The image runner uses the same validated HTP block builder as the probe. */
#define PROBE_LOG_STREAM ((u32)-12)
#ifndef IMAGE_PARTITION_BLOCKS
#define IMAGE_PARTITION_BLOCKS 4
#endif
#define mainCRTStartup image_block_probe_entry
#include "block_probe.c"
#include "crypto/sha256.h"
#undef mainCRTStartup

__declspec(dllimport) const char *GetCommandLineA(void);
__declspec(dllimport) int IsProcessorFeaturePresent(u32);

enum { GROUPS = 32 / MAX_BLOCKS, STEPS = 8, LATENT = 64, MAX_IMAGES = 16, WIN_ARM_V8_CRYPTO = 30,
       MOD_BYTES = WIDTH * sizeof(_Float16),
       CACHE_BYTES = PREFIX * MOD_BYTES, MAX_DECODE_ARGS = MAX_INPUTS + 1, MAX_PREFIX_OUTPUTS = CACHE_OUTPUTS + 1 };
_Static_assert(GROUPS % 2 == 0 && GROUPS * MAX_BLOCKS == 32, "Image partitions must return output to the first buffer");
static const char denoise_graph[] = "image_denoise", prefix_graph[] = "image_prefix";
static const char pack_context[] = "model.qnnctx";
static const u64 max_context_bytes = (u64)MAX_BLOCKS << 28;
static _Float16 stem_weights[WIDTH * LATENT], tail_weights[LATENT * WIDTH];
static _Float16 step_modulation[STEPS + 1][4][WIDTH], final_gain[STEPS][WIDTH];
static _Float16 latent[MAX_ROWS * LATENT];
static const float sigmas[STEPS + 1] = {1, .978453f, .95418f, .926626f, .89508f, .845148f, .704534f, .414568f, 0};
static u8 context_digests[GROUPS][CRYPTO_SHA256_DIGEST_SIZE];
static u32 verified_groups;

typedef struct ImageHeader {
    u32 magic, group, rows, reserved;
    u32 decode[MAX_DECODE_ARGS + 1], prefill[PREFIX_INPUTS + MAX_PREFIX_OUTPUTS];
    u64 bytes;
} ImageHeader;

static void initialize_tables(void) {
    for (u32 i = 0; i < WIDTH; ++i) ones[i] = 1;
    for (u32 i = 0; i < rows; ++i) positions[i] = (i32)i;
    for (u32 query = 0; query < PREFIX; ++query)
        for (u32 key = query + 1; key < PREFIX; ++key) causal_mask[query * PREFIX + key] = -8192;
}

static int pack_input(u32 *group) {
    u32 h[4];
    if (!probe_read(h, sizeof(h)) || h[0] != 0x31474951 || (h[1] != 256 && h[1] != 1024) ||
        h[2] >= GROUPS || h[3] != MAX_BLOCKS) return 0;
    rows = h[1]; *group = h[2]; blocks = MAX_BLOCKS;
    if (!probe_read(rope_cos, rows * DEPTH) || !probe_read(rope_sin, rows * DEPTH) ||
        !probe_read(prompt_cos, sizeof(prompt_cos)) || !probe_read(prompt_sin, sizeof(prompt_sin)) ||
        (!*group && !probe_read(stem_weights, sizeof(stem_weights))) ||
        (*group == GROUPS - 1 && !probe_read(tail_weights, sizeof(tail_weights)))) return 0;
    initialize_tables();
    for (u32 layer = 0; layer < blocks; ++layer) {
        if (!probe_read(layers[layer].norms, sizeof(layers[layer].norms))) return 0;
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
    }
    return probe_input_end();
}

static u32 half_project(Builder *b, u32 input_id, _Float16 *weights, u32 out, u32 features, int final) {
    u32 id = half_tensor(b, QNN_TENSOR_TYPE_STATIC, 2, (u32[]){out, features}, weights);
    QnnParam parameter = scalar("transpose_in1", QNN_DATATYPE_BOOL_8, 1);
    return op(b, "MatMul", (u32[]){input_id, id}, 2, 2, (u32[]){rows, out},
              final ? QNN_TENSOR_TYPE_APP_READ : QNN_TENSOR_TYPE_NATIVE, &parameter, 1);
}

static int compile_denoiser(ProbeDevice *d, ImageHeader *hdr, u32 group) {
    Builder *b = &builder;
    b->api = d->api;
    if (!status("create denoiser", b->api->graph_create(d->context, denoise_graph, 0, &b->graph))) return 0;
    u32 args[MAX_DECODE_ARGS];
    args[0] = half_tensor(b, QNN_TENSOR_TYPE_APP_WRITE, 2, (u32[]){rows, group ? WIDTH : LATENT}, 0);
    for (u32 i = 0; i < 4; ++i)
        args[1 + i] = half_tensor(b, QNN_TENSOR_TYPE_APP_WRITE, 2, (u32[]){1, WIDTH}, 0);
    for (u32 i = 5; i < MAX_INPUTS; ++i)
        args[i] = half_tensor(b, QNN_TENSOR_TYPE_APP_WRITE, 3, (u32[]){HEADS, PREFIX, DEPTH}, 0);
    int last = group == GROUPS - 1;
    if (last) args[MAX_INPUTS] = half_tensor(b, QNN_TENSOR_TYPE_APP_WRITE, 2, (u32[]){1, WIDTH}, 0);
    u32 x = group ? args[0] : half_project(b, args[0], stem_weights, WIDTH, LATENT, 0);
    for (u32 layer = 0; layer < blocks; ++layer)
        x = block(b, x, args + 5 + 2 * layer, args + 1, &layers[layer], !last && layer + 1 == blocks, 0);
    if (last) {
        const u32 h[] = {rows, WIDTH};
        u32 gain = half_tensor(b, QNN_TENSOR_TYPE_STATIC, 1, (u32[]){WIDTH}, ones);
        u32 bias = half_tensor(b, QNN_TENSOR_TYPE_STATIC, 1, (u32[]){WIDTH}, zero);
        QnnParam epsilon = scalar("epsilon", QNN_DATATYPE_FLOAT_32, 0);
        epsilon.value.scalar.value.float_value = 1e-6f;
        QnnParam norm[] = {epsilon, parameter(b, "axes", (u32[]){1}, 1)};
        x = op(b, "LayerNorm", (u32[]){x, gain, bias}, 3, 2, h, QNN_TENSOR_TYPE_NATIVE, norm, 2);
        x = binary(b, "ElementWiseMultiply", x, args[MAX_INPUTS], 2, h);
        x = half_project(b, x, tail_weights, LATENT, WIDTH, 1);
    }
    if (b->failed || !status("finalize denoiser", b->api->graph_finalize(b->graph, 0, 0))) return 0;
    for (u32 i = 0; i < MAX_INPUTS + (u32)last; ++i) hdr->decode[i] = b->tensors[args[i]].data.v1.id;
    hdr->decode[MAX_DECODE_ARGS] = b->tensors[x].data.v1.id;
    return 1;
}

static int compile_prefix(ProbeDevice *d, ImageHeader *hdr, u32 group) {
    Builder *b = &prompt_builder;
    b->api = d->api;
    if (!status("create prefix", b->api->graph_create(d->context, prefix_graph, 0, &b->graph))) return 0;
    for (u32 i = 0; i < PREFIX_INPUTS; ++i)
        prompt_args[i] = half_tensor(b, QNN_TENSOR_TYPE_APP_WRITE, 2, (u32[]){i ? 1U : PREFIX, WIDTH}, 0);
    u32 hidden = prompt_args[0];
    int last = group == GROUPS - 1;
    for (u32 layer = 0; layer < blocks; ++layer)
        hidden = block(b, hidden, 0, prompt_args + 1, &layers[layer], last && layer + 1 == blocks, prompt_outputs + 2 * layer);
    if (!last) hidden = op(b, "Reshape", &hidden, 1, 2, (u32[]){PREFIX, WIDTH}, QNN_TENSOR_TYPE_APP_READ, 0, 0);
    if (b->failed || !status("finalize prefix", b->api->graph_finalize(b->graph, 0, 0))) return 0;
    for (u32 i = 0; i < PREFIX_INPUTS; ++i) hdr->prefill[i] = b->tensors[prompt_args[i]].data.v1.id;
    for (u32 i = 0; i < CACHE_OUTPUTS; ++i) hdr->prefill[PREFIX_INPUTS + i] = b->tensors[prompt_outputs[i]].data.v1.id;
    if (!last) hdr->prefill[PREFIX_INPUTS + CACHE_OUTPUTS] = b->tensors[hidden].data.v1.id;
    return 1;
}

static int serialize(ProbeDevice *d, ImageHeader *hdr) {
    u64 written = 0;
    if (!status("partition binary size", d->api->context_get_binary_size(d->context, &hdr->bytes)) ||
        !hdr->bytes || hdr->bytes > max_context_bytes) { text("Unsupported native image context size\n"); return 0; }
    void *data = VirtualAlloc(0, hdr->bytes, 0x3000, 4);
    if (!data) { text("Cannot allocate image serialization buffer\n"); return 0; }
    int ok = status("serialize image partition", d->api->context_get_binary(d->context, data, hdr->bytes, &written)) &&
        written == hdr->bytes;
    if (ok) {
        void *file = CreateFileA(pack_context, 0x40000000U, 0, 0, 1, 0x80U, 0);
        if (file == (void *)(u64)-1) ok = 0;
        else {
            ok = transfer(file, hdr, sizeof(*hdr), 1) && transfer(file, data, written, 1);
            if (!CloseHandle(file)) ok = 0;
        }
    }
    if (!VirtualFree(data, 0, 0x8000)) ok = 0;
    if (!ok) text("Failed to write native image partition\n");
    else status("Native image context bytes", written);
    return ok;
}

typedef struct Graphs {
    QnnContextHandle context;
    QnnGraphHandle decode, prefix;
    QnnTensor d_input[MAX_DECODE_ARGS], d_output;
    QnnTensor p_input[PREFIX_INPUTS], p_output[MAX_PREFIX_OUTPUTS];
    QnnMemHandle handles[MAX_DECODE_ARGS + PREFIX_INPUTS + MAX_PREFIX_OUTPUTS + 1];
    u32 shapes[MAX_DECODE_ARGS + PREFIX_INPUTS + MAX_PREFIX_OUTPUTS + 1][3];
    u32 count;
} Graphs;
static Graphs resident[GROUPS];
static u64 context_read_us, context_verify_us, context_restore_us, context_bind_us;

enum { CACHE_OFFSET = 0, CONTROL_OFFSET = 64 * CACHE_BYTES, TAIL_GAIN_OFFSET = CONTROL_OFFSET + 4 * MOD_BYTES,
       PREFIX_OFFSET = TAIL_GAIN_OFFSET + MOD_BYTES, DECODE_OFFSET = PREFIX_OFFSET + 2 * CACHE_BYTES };

static int bind_view(const ProbeDevice *d, Graphs *g, const RpcMemory *rpc, QnnTensor *tensor_value,
                     u32 id, u32 type, u32 rank, const u32 *shape, u64 offset) {
    if (g->count == sizeof(g->handles) / sizeof(*g->handles)) { text("Image graph binding table exceeded\n"); return 0; }
    u32 *storage = g->shapes[g->count];
    for (u32 i = 0; i < rank; ++i) storage[i] = shape[i];
    *tensor_value = (QnnTensor){0};
    tensor_value->version = QNN_TENSOR_VERSION_1;
    tensor_value->data.v1.id = id;
    tensor_value->data.v1.type = type;
    tensor_value->data.v1.data_type = QNN_DATATYPE_FLOAT_16;
    tensor_value->data.v1.rank = rank;
    tensor_value->data.v1.dimensions = storage;
    tensor_value->data.v1.quantize_params.encoding_definition = QNN_DEFINITION_UNDEFINED;
    tensor_value->data.v1.quantize_params.quantization_encoding = QNN_QUANTIZATION_ENCODING_UNDEFINED;
    return register_tensor(d->api, g->context, tensor_value, rpc, offset, &g->handles[g->count++]);
}

static int unbind(const ProbeDevice *d, Graphs *g) {
    int ok = 1;
    while (g->count) {
        QnnMemHandle *handle = &g->handles[--g->count];
        if (*handle && !status("release image view", d->api->mem_deregister(handle, 1))) ok = 0;
    }
    if (g->context && !status("release image context", d->api->context_free(g->context, 0))) ok = 0;
    memset(g, 0, sizeof(*g));
    return ok;
}

static int open_group(const ProbeDevice *d, const RpcMemory *rpc, Graphs *g, u32 group) {
    u64 started = now();
    char path[] = "part0/model.qnnctx";
    path[4] = (char)('0' + group);
    void *file = CreateFileA(path, 0x80000000U, 1, 0, 3, 0x80U, 0);
    if (file == (void *)(u64)-1) { text("Missing verified image context: "); text(path); text("\n"); return 0; }
    ImageHeader hdr;
    long long total;
    int ok = GetFileSizeEx(file, &total) && transfer(file, &hdr, sizeof(hdr), 0) &&
        hdr.magic == 0x31434951 && hdr.rows == rows && hdr.group == group && !hdr.reserved &&
        hdr.bytes && hdr.bytes <= max_context_bytes && total == (long long)(hdr.bytes + sizeof(hdr));
    void *data = ok ? VirtualAlloc(0, hdr.bytes, 0x3000, 4) : 0;
    ok = data && transfer(file, data, hdr.bytes, 0);
    if (!CloseHandle(file)) ok = 0;
    context_read_us += elapsed(started);
    started = now();
    if (ok && group < verified_groups) {
        CryptoSha256Context sha;
        u8 actual[CRYPTO_SHA256_DIGEST_SIZE];
        crypto_sha256_init(&sha);
        crypto_sha256_update(&sha, (const u8 *)&hdr, sizeof(hdr));
        crypto_sha256_update(&sha, data, hdr.bytes);
        crypto_sha256_final(&sha, actual);
        for (u32 i = 0; i < sizeof(actual); ++i)
            if (actual[i] != context_digests[group][i]) { ok = 0; break; }
        if (!ok) {
            text("Image context SHA-256 mismatch: "); text(path); text("\n");
        }
        context_verify_us += elapsed(started);
        started = now();
    }
    if (ok) ok = status("restore image context", d->api->context_create_from_binary(d->backend, d->device, 0,
                    data, hdr.bytes, &g->context, 0));
    if (data && !VirtualFree(data, 0, 0x8000)) ok = 0;
    context_restore_us += elapsed(started);
    if (!ok) { text("Image context restore failed\n"); return 0; }
    started = now();
    if (!status("retrieve image decoder", d->api->graph_retrieve(g->context, denoise_graph, &g->decode)) ||
        !status("retrieve image prefix", d->api->graph_retrieve(g->context, prefix_graph, &g->prefix))) return 0;
    int last = group == GROUPS - 1;
    u64 step_bytes = rows * MOD_BYTES;
    u64 in = DECODE_OFFSET + (group % 2) * step_bytes;
    u64 out = DECODE_OFFSET + ((group + 1) % 2) * step_bytes;
    if (!bind_view(d, g, rpc, g->d_input, hdr.decode[0], QNN_TENSOR_TYPE_APP_WRITE, 2, (u32[]){rows, group ? WIDTH : LATENT}, in)
        || !bind_view(d, g, rpc, &g->d_output, hdr.decode[MAX_DECODE_ARGS], QNN_TENSOR_TYPE_APP_READ, 2,
                      (u32[]){rows, last ? LATENT : WIDTH}, out)) return 0;
    if (!bind_view(d, g, rpc, g->p_input, hdr.prefill[0], QNN_TENSOR_TYPE_APP_WRITE, 2, (u32[]){PREFIX, WIDTH},
                   PREFIX_OFFSET + (group % 2) * CACHE_BYTES)) return 0;
    for (u32 i = 0; i < 4; ++i) {
        if (!bind_view(d, g, rpc, g->d_input + 1 + i, hdr.decode[1 + i], QNN_TENSOR_TYPE_APP_WRITE, 2, (u32[]){1, WIDTH},
                       CONTROL_OFFSET + i * MOD_BYTES)) return 0;
        g->p_input[1 + i] = g->d_input[1 + i];
        g->p_input[1 + i].data.v1.id = hdr.prefill[1 + i];
    }
    for (u32 i = 0; i < CACHE_OUTPUTS; ++i) {
        if (!bind_view(d, g, rpc, g->d_input + 5 + i, hdr.decode[5 + i], QNN_TENSOR_TYPE_APP_WRITE, 3,
                       (u32[]){HEADS, PREFIX, DEPTH}, CACHE_OFFSET + (group * CACHE_OUTPUTS + i) * CACHE_BYTES)) return 0;
        g->p_output[i] = g->d_input[5 + i];
        g->p_output[i].data.v1.id = hdr.prefill[PREFIX_INPUTS + i];
        g->p_output[i].data.v1.type = QNN_TENSOR_TYPE_APP_READ;
    }
    ok = last ? bind_view(d, g, rpc, g->d_input + MAX_INPUTS, hdr.decode[MAX_INPUTS], QNN_TENSOR_TYPE_APP_WRITE, 2,
                            (u32[]){1, WIDTH}, TAIL_GAIN_OFFSET) :
                  bind_view(d, g, rpc, g->p_output + CACHE_OUTPUTS, hdr.prefill[PREFIX_INPUTS + CACHE_OUTPUTS],
                            QNN_TENSOR_TYPE_APP_READ, 2, (u32[]){PREFIX, WIDTH}, PREFIX_OFFSET + ((group + 1) % 2) * CACHE_BYTES);
    context_bind_us += elapsed(started);
    return ok;
}

static int image_input(int session, int stream, int benchmark, u32 *count) {
    u32 header[2];
    u32 magic = session ? 0x32534951U : stream ? 0x31524951U : 0x32524951U;
    if (!probe_read(header, sizeof(header)) || header[0] != magic ||
        (header[1] != 256 && header[1] != 1024)) return 0;
    rows = header[1];
    if (session && (!probe_read(count, sizeof(*count)) || !*count || *count > MAX_IMAGES)) return 0;
    verified_groups = stream ? 0 : benchmark ? 8 / MAX_BLOCKS : GROUPS;
    if (verified_groups && !probe_read(context_digests, verified_groups * CRYPTO_SHA256_DIGEST_SIZE)) return 0;
    return probe_read(prompt_hidden, sizeof(prompt_hidden)) && probe_read(step_modulation, sizeof(step_modulation)) &&
        probe_read(final_gain, sizeof(final_gain));
}

static int log_profile_events(const QnnInterfaceV2 *api, u32 group, const u64 *events, u32 count, u32 depth) {
    for (u32 i = 0; i < count; ++i) {
        QnnProfileEventData event;
        if (!status("QNN profile event data", api->profile_get_event_data(events[i], &event))) return 0;
        if (event.unit == 1) {
            text("QNN first step group/type/us: "); number(group + 1); text("/");
            number(event.type); text("/"); number(event.value); text("\n");
        }
        const u64 *children = 0;
        u32 children_count = 0;
        if (!status("QNN profile sub-events", api->profile_get_sub_events(events[i], &children, &children_count))) return 0;
        if (children_count && (depth >= 4 || !log_profile_events(api, group, children, children_count, depth + 1))) {
            text("Cannot read nested QNN profile events\n"); return 0;
        }
    }
    return 1;
}

static int finish_profile(const QnnInterfaceV2 *api, QnnProfileHandle profile, u32 group) {
    const u64 *events = 0;
    u32 count = 0;
    int ok = status("QNN profile events", api->profile_get_events(profile, &events, &count));
    if (ok && !count) { text("QNN returned no first-step events\n"); ok = 0; }
    if (ok) ok = log_profile_events(api, group, events, count, 0);
    if (!status("QNN profile free", api->profile_free(profile))) ok = 0;
    return ok;
}

static int graph_pass(const ProbeDevice *d, RpcMemory *rpc, int stream, int causal, u32 groups, u64 *times, int sample) {
    for (u32 group = 0; group < groups; ++group) {
        Graphs *g = &resident[stream ? 0 : group];
        int ok = !stream || open_group(d, rpc, g, group);
        if (ok) {
            QnnProfileHandle profile = 0;
            if (sample && !status("QNN profile create", d->api->profile_create(d->backend, 1, &profile))) return 0;
            int last = group == GROUPS - 1;
            u64 started = now();
            u64 code = causal ? d->api->graph_execute(g->prefix, g->p_input, PREFIX_INPUTS, g->p_output,
                    CACHE_OUTPUTS + !last, 0, 0) : d->api->graph_execute(g->decode, g->d_input,
                    MAX_INPUTS + last, &g->d_output, 1, profile, 0);
            if (times) times[group] = elapsed(started);
            if (code) { status("image graph error", code); status("failed image partition", group); ok = 0; }
            if (profile && !finish_profile(d->api, profile, group)) ok = 0;
        }
        if (stream && !unbind(d, g)) ok = 0;
        if (!ok) return 0;
    }
    return 1;
}

static int synthesize_one(ProbeDevice *d, RpcMemory *rpc, int stream, int prefix, int profile_first_step, int vae_prime) {
    u32 bytes = rows * LATENT * sizeof(*latent);
    u64 started = now();
    const HtpPerformance *power = performance(d->api);
    if (!power) return 0;
    u32 power_id = 0;
    if (!status("Create image vote", power->create(0, 0, &power_id))) return 0;
    int ok = vote(power, power_id);
    status("Denoiser power setup us", elapsed(started));
    u8 *buffer = rpc->buffer;
    if (ok && prefix) {
        memcpy(buffer + PREFIX_OFFSET, prompt_hidden, sizeof(prompt_hidden));
        memcpy(buffer + CONTROL_OFFSET, step_modulation[STEPS], sizeof(step_modulation[0]));
        started = now();
        ok = graph_pass(d, rpc, stream, 1, GROUPS, 0, 0);
        status("Full 32-layer NPU prefix us", elapsed(started));
    } else if (ok) text("Reused resident NPU prefix\n");
    u64 times[STEPS][GROUPS];
    u64 cpu_start = 0, cpu_end;
    if (ok && !cpu_time(&cpu_start)) ok = 0;
    u64 denoise_start = now();
    for (u32 step = 0; ok && step < STEPS; ++step) {
        started = now();
        memcpy(buffer + CONTROL_OFFSET, step_modulation[step], sizeof(step_modulation[0]));
        memcpy(buffer + TAIL_GAIN_OFFSET, final_gain[step], sizeof(final_gain[0]));
        memcpy(buffer + DECODE_OFFSET, latent, bytes);
        if (!graph_pass(d, rpc, stream, 0, GROUPS, times[step], profile_first_step && step == 0)) { ok = 0; break; }
        const _Float16 *prediction = (const _Float16 *)(buffer + DECODE_OFFSET);
        float dt = sigmas[step + 1] - sigmas[step];
        for (u32 i = 0; i < rows * LATENT; ++i) {
            float updated = (float)latent[i] + dt * (float)prediction[i];
            if (!(updated >= -65504 && updated <= 65504)) { text("Nonfinite image latent\n"); ok = 0; break; }
            latent[i] = (_Float16)updated;
        }
        if (ok) { status("Completed NPU step", step + 1); status("NPU step us", elapsed(started)); }
        if (ok && step == 0 && vae_prime) {
            started = now();
            u32 go;
            char ready[] = "STEP";
            if (!status("Pause denoiser performance vote", power->destroy(power_id))) return 0;
            if (!transfer(GetStdHandle((u32)-11), ready, 4, 1) ||
                (vae_prime == 2 && !transfer(GetStdHandle((u32)-11), latent, bytes, 1)) ||
                !probe_read(&go, sizeof(go)) || go != 0x21214f47U) {
                text("Invalid VAE prime handshake\n"); return 0;
            }
            if (!status("Resume denoiser performance vote", power->create(0, 0, &power_id))) return 0;
            ok = vote(power, power_id);
            status("Denoiser VAE prime pause us", elapsed(started));
        }
    }
    if (ok && cpu_time(&cpu_end)) {
        status("Eight NPU steps us", elapsed(denoise_start));
        status("Eight steps host CPU us", (cpu_end - cpu_start) / 10);
        for (u32 step = 0; step < STEPS; ++step)
            for (u32 group = 0; group < GROUPS; ++group) {
                text("Partition step/group/us: "); number(step + 1); text("/");
                number(group + 1); text("/"); number(times[step][group]); text("\n");
            }
    } else { if (ok) text("Cannot sample image host CPU time\n"); ok = 0; }
    if (!status("Release image vote", power->destroy(power_id))) ok = 0;
    return ok;
}

static int synthesize(ProbeDevice *d, RpcMemory *rpc, int stream, int session, u32 count,
                      int profile_first_step, int vae_prime) {
    u32 bytes = rows * LATENT * sizeof(*latent);
    u64 started = now();
    if (!probe_rpc_open(rpc, DECODE_OFFSET + 2 * rows * MOD_BYTES)) return 0;
    status("Denoiser RPC arena us", elapsed(started));
    started = now();
    if (!stream) {
        u64 cpu_start, cpu_end;
        if (!cpu_time(&cpu_start)) { text("Cannot sample context load CPU time\n"); return 0; }
        for (u32 group = 0; group < GROUPS; ++group)
            if (!open_group(d, rpc, &resident[group], group)) {
                status("Failed resident partition", group + 1); return 0;
            }
        if (!cpu_time(&cpu_end)) { text("Cannot sample context load CPU time\n"); return 0; }
        status("Resident load us", elapsed(started));
        status("Denoiser context load host CPU us", (cpu_end - cpu_start) / 10);
        status("Denoiser context read us", context_read_us);
        status("Denoiser context SHA-256 us", context_verify_us);
        status("Denoiser QNN hydrate us", context_restore_us);
        status("Denoiser tensor bind us", context_bind_us);
    } else status("Resident load us", elapsed(started));
    for (u32 request = 0; request < count; ++request) {
        if (!probe_read(latent, bytes) || (!session && !probe_input_end())) {
            text("Invalid image noise input\n"); return 0;
        }
        if (!synthesize_one(d, rpc, stream, request == 0, profile_first_step, request == 0 ? vae_prime : 0)) return 0;
        text("PASS eight NPU steps, 32 image layers\n");
        if (!transfer(GetStdHandle((u32)-11), latent, bytes, 1)) {
            text("Cannot send final image latent\n"); return 0;
        }
    }
    if (session && !probe_input_end()) {
        text("Unexpected trailing image input\n"); return 0;
    }
    return 1;
}

static int benchmark_first_eight(ProbeDevice *d, RpcMemory *rpc) {
    enum { BENCH_GROUPS = 8 / MAX_BLOCKS };
    u32 input_bytes = rows * LATENT * sizeof(*latent), step_bytes = rows * MOD_BYTES;
    if (!probe_read(latent, input_bytes) || !probe_input_end()) {
        text("Invalid benchmark noise input\n"); return 0;
    }
    if (!probe_rpc_open(rpc, DECODE_OFFSET + 2 * step_bytes)) return 0;
    for (u32 group = 0; group < BENCH_GROUPS; ++group)
        if (!open_group(d, rpc, &resident[group], group)) return 0;
    const HtpPerformance *power = performance(d->api);
    u32 id;
    if (!power || !status("Create benchmark vote", power->create(0, 0, &id))) return 0;
    u8 *buffer = rpc->buffer;
    memcpy(buffer + PREFIX_OFFSET, prompt_hidden, sizeof(prompt_hidden));
    memcpy(buffer + CONTROL_OFFSET, step_modulation[STEPS], sizeof(step_modulation[0]));
    int ok = vote(power, id) && graph_pass(d, rpc, 0, 1, BENCH_GROUPS, 0, 0);
    for (u32 step = 0; step < STEPS && ok; ++step) {
        memcpy(buffer + CONTROL_OFFSET, step_modulation[step], sizeof(step_modulation[0]));
        memcpy(buffer + DECODE_OFFSET, latent, input_bytes);
        u64 times[BENCH_GROUPS];
        ok = graph_pass(d, rpc, 0, 0, BENCH_GROUPS, times, 0);
        if (!ok) break;
        u64 total = 0;
        for (u32 group = 0; group < BENCH_GROUPS; ++group) total += times[group];
        status("First eight graph execute us", total);
    }
    if (!status("Release benchmark vote", power->destroy(id))) ok = 0;
    if (ok && !transfer(GetStdHandle((u32)-11), buffer + DECODE_OFFSET + (BENCH_GROUPS % 2) * step_bytes,
                        step_bytes, 1)) { text("Cannot send benchmark activation\n"); ok = 0; }
    return ok;
}

static int same(const char *a, const char *b) {
    while (*a && *a == *b) { ++a; ++b; }
    return *a == *b;
}

void mainCRTStartup(void) {
    const char *args = GetCommandLineA();
    int quote = 0;
    while (*args && (quote || *args != ' ')) { if (*args == '"') quote = !quote; ++args; }
    while (*args == ' ') ++args;
    int profile = same(args, "--session-profile");
    int prime = same(args, "--session-preview") ? 2 : same(args, "--session-vae-prime");
    int compile = same(args, "--compile"), stream = same(args, "--stream");
    int session = prime || profile || same(args, "--session");
    int benchmark = same(args, "--benchmark-first-eight");
    if (!compile && !stream && !session && !benchmark && !same(args, "--resident")) {
        text("Unknown image runner mode\n"); ExitProcess(1);
    }
    ProbeDevice device = {0};
    RpcMemory rpc = {0};
    u32 group = 0, count = 1;
    int ok = compile ? pack_input(&group) : image_input(session, stream, benchmark, &count);
    if (!ok) text("Invalid native image input\n");
    if (verified_groups && !IsProcessorFeaturePresent(WIN_ARM_V8_CRYPTO)) {
        text("ARMv8 cryptographic instructions are required for verified resident image loading\n");
        ok = 0;
    }
    int timer = QueryPerformanceFrequency(&frequency) && frequency > 0;
    u64 started = timer ? now() : 0;
    ok = ok && timer && probe_device_open(&device, compile);
    if (ok && profile && (!device.api->profile_create || !device.api->profile_get_events ||
        !device.api->profile_get_event_data || !device.api->profile_get_sub_events || !device.api->profile_free)) {
        text("QNN does not support first-step profiling\n"); ok = 0;
    }
    if (!compile && ok) status("Denoiser device open us", elapsed(started));
    if (ok && compile) {
        ImageHeader header = {0};
        header.magic = 0x31434951; header.group = group; header.rows = rows;
        ok = compile_denoiser(&device, &header, group) && compile_prefix(&device, &header, group) &&
            serialize(&device, &header);
    } else if (ok) ok = benchmark ? benchmark_first_eight(&device, &rpc) :
        synthesize(&device, &rpc, stream, session, count, profile, prime);
    if (timer) started = now();
    if (device.api)
        for (u32 i = 0; i < GROUPS; ++i)
            if (!unbind(&device, &resident[i])) ok = 0;
    if (!probe_device_close(&device, &rpc)) ok = 0;
    for (u32 layer = 0; layer < blocks; ++layer)
        for (u32 i = 0; i < MATRIX_COUNT; ++i)
            if (layers[layer].matrices[i].packed && !VirtualFree(layers[layer].matrices[i].packed, 0, 0x8000)) ok = 0;
    if (!compile && timer) status("Denoiser teardown us", elapsed(started));
    if (ok) text(compile ? "PASS image partition compiled\n" : "PASS image runner closed\n");
    ExitProcess(ok ? 0 : 1);
}
