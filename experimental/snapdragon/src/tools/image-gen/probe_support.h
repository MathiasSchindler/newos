#ifndef IMAGE_GEN_PROBE_SUPPORT_H
#define IMAGE_GEN_PROBE_SUPPORT_H

#include "qnn_abi.h"

__declspec(dllimport) void *GetStdHandle(u32);
__declspec(dllimport) int ReadFile(void *, void *, u32, u32 *, void *);
__declspec(dllimport) int WriteFile(void *, const void *, u32, u32 *, void *);
__declspec(dllimport) int QueryPerformanceCounter(long long *);
__declspec(dllimport) int QueryPerformanceFrequency(long long *);
__declspec(dllimport) void *LoadLibraryA(const char *);
__declspec(dllimport) void *GetProcAddress(void *, const char *);
__declspec(dllimport) int FreeLibrary(void *);
__declspec(dllimport) u32 GetLastError(void);
__declspec(dllimport) void ExitProcess(u32);

static long long frequency;
typedef void *(*RpcAlloc)(i32, u32, i32);
typedef void (*RpcFree)(void *);
typedef i32 (*RpcFd)(void *);

typedef struct RpcMemory {
    void *module, *buffer;
    RpcFree release;
    i32 fd;
    u64 bytes;
} RpcMemory;

void *memset(void *destination, int value, u64 size) {
    u8 *bytes = destination;
    for (u64 i = 0; i < size; ++i) bytes[i] = (u8)value;
    return destination;
}

void *memcpy(void *destination, const void *source_data, u64 size) {
    u8 *out = destination;
    const u8 *in = source_data;
    for (u64 i = 0; i < size; ++i) out[i] = in[i];
    return destination;
}

#ifndef PROBE_LOG_STREAM
#define PROBE_LOG_STREAM ((u32)-11)
#endif

static void text(const char *value) {
    u32 count = 0, written;
    while (value[count]) ++count;
    if (!WriteFile(GetStdHandle(PROBE_LOG_STREAM), value, count, &written, 0) || written != count) ExitProcess(2);
}

static void number(u64 value) {
    char digits[21];
    u32 offset = sizeof(digits) - 1;
    digits[offset] = 0;
    do { digits[--offset] = (char)('0' + value % 10); value /= 10; } while (value);
    text(digits + offset);
}

static int status(const char *name, u64 value) {
    text(name); text(": "); number(value); text("\n");
    return value == 0;
}

static u64 now(void) {
    long long ticks;
    if (!QueryPerformanceCounter(&ticks)) ExitProcess(2);
    return (u64)ticks;
}

static u64 elapsed(u64 start) { return (now() - start) * 1000000 / (u64)frequency; }

static int probe_rpc_open(RpcMemory *rpc, u32 bytes) {
    rpc->module = LoadLibraryA("libcdsprpc.dll");
    if (!rpc->module) { text("Cannot load OEM cDSP transport\n"); return 0; }
    RpcAlloc allocate = (RpcAlloc)GetProcAddress(rpc->module, "rpcmem_alloc");
    RpcFd file_descriptor = (RpcFd)GetProcAddress(rpc->module, "rpcmem_to_fd");
    rpc->release = (RpcFree)GetProcAddress(rpc->module, "rpcmem_free");
    if (!allocate || !file_descriptor || !rpc->release) { text("Incomplete OEM RPC memory ABI\n"); return 0; }
    rpc->buffer = allocate(25, 1, (i32)bytes);
    if (!rpc->buffer || (rpc->fd = file_descriptor(rpc->buffer)) < 0) { text("Cannot allocate mapped RPC buffer\n"); return 0; }
    rpc->bytes = bytes;
    return 1;
}

static int probe_rpc_close(RpcMemory *rpc) {
    if (rpc->buffer) rpc->release(rpc->buffer);
    if (rpc->module && !FreeLibrary(rpc->module)) { text("Cannot unload cDSP transport\n"); return 0; }
    return 1;
}

static int register_tensor(const QnnInterfaceV2 *api, QnnContextHandle context, QnnTensor *tensor_value,
                           const RpcMemory *rpc, u64 offset, QnnMemHandle *handle) {
    QnnHtpMemDescriptor htp = {0};
    htp.type = QNN_HTP_MEM_SHARED_BUFFER;
    htp.size = rpc->bytes;
    htp.config.shared_buffer.fd = rpc->fd;
    htp.config.shared_buffer.offset = offset;
    QnnMemDescriptor descriptor = {0};
    descriptor.shape.rank = tensor_value->data.v1.rank;
    descriptor.shape.dimensions = tensor_value->data.v1.dimensions;
    descriptor.data_type = QNN_DATATYPE_FLOAT_16;
    descriptor.memory_type = QNN_MEM_TYPE_CUSTOM;
    descriptor.memory.custom_info = &htp;
    if (!status("register RPC view", api->mem_register(context, &descriptor, 1, handle))) return 0;
    tensor_value->data.v1.memory_type = QNN_TENSORMEMTYPE_MEMHANDLE;
    tensor_value->data.v1.memory.memory_handle = *handle;
    return 1;
}

static int probe_read(void *dest, u32 bytes) {
    void *in = GetStdHandle((u32)-10);
    for (u32 offset = 0; offset < bytes;) {
        u32 count = 0, remaining = bytes - offset;
        if (!ReadFile(in, (u8 *)dest + offset, remaining < 1048576 ? remaining : 1048576, &count, 0) || !count)
            return 0;
        offset += count;
    }
    return 1;
}

static int probe_input_end(void) {
    u8 extra;
    u32 count = 0;
    int ok = ReadFile(GetStdHandle((u32)-10), &extra, 1, &count, 0);
    return ok ? !count : GetLastError() == 109; // Anonymous pipe writer closed.
}

typedef struct ProbeDevice {
    const QnnInterfaceV2 *api;
    QnnBackendHandle backend;
    QnnDeviceHandle device;
    QnnContextHandle context;
    void *module;
} ProbeDevice;

static int probe_device_open(ProbeDevice *probe, int share_weights) {
    typedef u64 (*Providers)(const QnnInterfaceProviderV2 ***, u32 *);
    const QnnInterfaceProviderV2 **providers;
    u32 count = 0;
    probe->module = LoadLibraryA("QnnHtp.dll");
    Providers get = probe->module ? (Providers)GetProcAddress(probe->module, "QnnInterface_getProviders") : 0;
    if (!get || !status("get HTP providers", get(&providers, &count))) {
        text("Cannot load the QNN HTP provider\n"); return 0;
    }
    for (u32 i = 0; i < count; ++i) {
        QnnVersion version = providers[i]->prefix.api_version.core_api_version;
        if (version.major == 2 && version.minor == 39) { probe->api = &providers[i]->api; break; }
    }
    const QnnInterfaceV2 *api = probe->api;
    if (!api) { text("QNN core 2.39 is required\n"); return 0; }
    struct { u32 option; union { u8 enabled; u64 reserved[2]; } value; } sharing = {1, {.enabled = 1}};
    struct { u32 option; const void *custom; } config = {0, &sharing};
    const QnnContextConfig *configs[] = {(const QnnContextConfig *)&config, 0};
    return status("backend create", api->backend_create(0, 0, &probe->backend)) &&
        status("device create", api->device_create(0, 0, &probe->device)) &&
        status("context create", api->context_create(probe->backend, probe->device,
            share_weights ? configs : 0, &probe->context));
}

static int probe_device_close(ProbeDevice *probe, RpcMemory *rpc) {
    int ok = 1;
    if (probe->context && !status("context free", probe->api->context_free(probe->context, 0))) ok = 0;
    if (!probe_rpc_close(rpc)) ok = 0;
    if (probe->device && !status("device free", probe->api->device_free(probe->device))) ok = 0;
    if (probe->backend && !status("backend free", probe->api->backend_free(probe->backend))) ok = 0;
    if (probe->module && !FreeLibrary(probe->module)) { text("Cannot unload QNN HTP\n"); ok = 0; }
    return ok;
}

#endif
