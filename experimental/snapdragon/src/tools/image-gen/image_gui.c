#define WIN32_LEAN_AND_MEAN
#define _WIN32_WINNT 0x0a00
#include <windows.h>
#include <commdlg.h>
#include <stdint.h>
#include "compression/crc32.h"
#include "compression/zlib.h"
#include "crypto/sha256.h"
#include "math/math.h"

enum {
    SIDE = 16, WIDTH = 256, CHANNELS = 64, LATENT = SIDE * SIDE * CHANNELS, PIXELS = WIDTH * WIDTH * 4,
    PATH_CAP = 1024, LABEL_CAP = 512, CONDITION_BYTES = 8 * 32 + (32 + 9 * 4 + 8) * 4096 * 2,
    MAX_RUN_MS = 180000,
    IDC_PROMPT = 101, IDC_SEED, IDC_RUN, IDC_CANCEL, IDC_SAVE, IDC_STATUS, IDC_TRAIL,
    WM_STAGE = WM_APP + 1, WM_IMAGE, WM_FINISHED
};
enum Stage { VERIFY, LOAD, PREVIEW, SAMPLE, DECODE, WRITE_IMAGE };
typedef struct GuiPack {
    uint32_t magic, seed;
    WCHAR denoise[PATH_CAP], vae[PATH_CAP], label[LABEL_CAP];
    unsigned char digests[13][32];
    float mean[CHANNELS], scale[CHANNELS];
    unsigned char conditioning[CONDITION_BYTES];
    _Float16 noise[LATENT];
} GuiPack;
_Static_assert(sizeof(WCHAR) == 2 && sizeof(GuiPack) == 661672, "Prepared prompt wire format");

typedef struct Child { HANDLE process, input, output; } Child;
static const WCHAR *const runtime_files[] = {
    L"QnnHtp.dll", L"QnnHtpPrepare.dll", L"QnnHtpV73Stub.dll", L"libQnnHtpV73Skel.so", L"libqnnhtpv73.cat"
};
static GuiPack pack;
static HWND window, prompt, seed_box, run_button, cancel_button, save_button, status_box, trail;
static HWND browse_button, seed_label, pane_labels[2], labels[8];
static HINSTANCE instance;
static HFONT font;
static UINT dpi = 96;
static HANDLE job, worker;
static WCHAR root[PATH_CAP], run_dir[PATH_CAP], log_path[PATH_CAP], final_path[PATH_CAP];
static RECT panes[2];
static int loaded, closing, have_image[2], saved_image, current_stage, steps;
static DWORD image_seed;
static ULONGLONG started;
static volatile LONG cancellation;
static unsigned char rgba[2][PIXELS], bgra[2][PIXELS];
static _Float16 latent[LATENT], vae_input[LATENT], half_pixels[PIXELS];
static unsigned char verify_buffer[1024 * 1024], progress_log[64 * 1024];
static unsigned char scanlines[PIXELS + WIDTH], compressed[PIXELS + WIDTH + 128];

void *memset(void *out, int value, size_t size) {
    unsigned char *p = out;
    while (size--) *p++ = (unsigned char)value;
    return out;
}
void *memcpy(void *out, const void *in, size_t size) {
    unsigned char *p = out;
    const unsigned char *q = in;
    while (size--) *p++ = *q++;
    return out;
}
void rt_memset(void *out, int value, size_t size) { memset(out, value, size); }
void *rt_malloc(size_t size) { return HeapAlloc(GetProcessHeap(), 0, size); }
void rt_free(void *ptr) { if (ptr) HeapFree(GetProcessHeap(), 0, ptr); }

static int append(WCHAR *out, size_t cap, const WCHAR *in) {
    size_t n = 0;
    while (n < cap && out[n]) ++n;
    while (n + 1 < cap && *in) out[n++] = *in++;
    if (n == cap) return 0;
    out[n] = 0;
    return !*in;
}

static int path(WCHAR out[PATH_CAP], const WCHAR *base, const WCHAR *name) {
    out[0] = 0;
    return append(out, PATH_CAP, base) && append(out, PATH_CAP, L"\\") && append(out, PATH_CAP, name);
}

static void number(WCHAR out[24], uint64_t value) {
    WCHAR digits[24];
    unsigned n = 0;
    do { digits[n++] = (WCHAR)('0' + value % 10); value /= 10; } while (value);
    unsigned i = 0;
    while (n) out[i++] = digits[--n];
    out[i] = 0;
}

static int exchange(HANDLE file, void *data, DWORD bytes, int write) {
    unsigned char *p = data;
    while (bytes) {
        DWORD count;
        if (!(write ? WriteFile(file, p, bytes, &count, 0) : ReadFile(file, p, bytes, &count, 0)) || !count)
            return 0;
        bytes -= count;
        p += count;
    }
    return 1;
}

static void close_handle(HANDLE *handle) {
    if (*handle && *handle != INVALID_HANDLE_VALUE) CloseHandle(*handle);
    *handle = 0;
}

static int cancelled(void) { return InterlockedCompareExchange(&cancellation, 0, 0) != 0; }

static int verify_file(const WCHAR *file, const unsigned char *expected) {
    HANDLE handle = CreateFileW(file, GENERIC_READ, FILE_SHARE_READ, 0, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, 0);
    if (handle == INVALID_HANDLE_VALUE) return 0;
    CryptoSha256Context sha;
    crypto_sha256_init(&sha);
    int ok = 1;
    while (!cancelled()) {
        DWORD count;
        if (!ReadFile(handle, verify_buffer, sizeof(verify_buffer), &count, 0)) { ok = 0; break; }
        if (!count) break;
        crypto_sha256_update(&sha, verify_buffer, count);
    }
    close_handle(&handle);
    unsigned char result[32];
    crypto_sha256_final(&sha, result);
    for (unsigned i = 0; i < 32; ++i) if (expected[i] != result[i]) return 0;
    return ok && !cancelled();
}

static int same_bytes(const void *a, const void *b, size_t size) {
    const unsigned char *x = a, *y = b;
    for (size_t i = 0; i < size; ++i) if (x[i] != y[i]) return 0;
    return 1;
}

static int verify_asset(const WCHAR *base, const WCHAR *name, unsigned index) {
    WCHAR file[PATH_CAP];
    return path(file, base, name) && verify_file(file, pack.digests[index]);
}

static int verify_assets(void) {
    if (!verify_asset(pack.denoise, L"image-native.exe", 0) ||
        !verify_asset(pack.vae, L"image-vae.exe", 6) || !verify_asset(pack.vae, L"vae.qnnctx", 12)) return 0;
    for (unsigned i = 0; i < 5; ++i)
        if (!verify_asset(pack.denoise, runtime_files[i], 1 + i) || !verify_asset(pack.vae, runtime_files[i], 7 + i))
            return 0;
    return 1;
}

static int spawn(Child *child, const WCHAR *dir, const WCHAR *name, const WCHAR *args, const WCHAR *log_name) {
    if (cancelled()) return 0;
    WCHAR exe[PATH_CAP], log[PATH_CAP], command[PATH_CAP + 64] = L"\"";
    if (!path(exe, dir, name) || !path(log, run_dir, log_name) ||
        !append(command, PATH_CAP + 64, exe) || !append(command, PATH_CAP + 64, L"\" ") ||
        !append(command, PATH_CAP + 64, args)) return 0;
    SECURITY_ATTRIBUTES security = {sizeof(security), 0, TRUE};
    HANDLE error = CreateFileW(log, GENERIC_WRITE, FILE_SHARE_READ, &security, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, 0);
    HANDLE input = 0, output = 0;
    STARTUPINFOW startup = {.cb = sizeof(startup), .dwFlags = STARTF_USESTDHANDLES};
    PROCESS_INFORMATION proc = {0};
    int ok = error != INVALID_HANDLE_VALUE && CreatePipe(&input, &child->input, &security, 0) &&
             SetHandleInformation(child->input, HANDLE_FLAG_INHERIT, 0) &&
             CreatePipe(&child->output, &output, &security, 0) &&
             SetHandleInformation(child->output, HANDLE_FLAG_INHERIT, 0);
    startup.hStdInput = input; startup.hStdOutput = output; startup.hStdError = error;
    if (ok) ok = CreateProcessW(exe, command, 0, 0, TRUE, CREATE_SUSPENDED | CREATE_NO_WINDOW, 0, dir, &startup, &proc);
    if (ok) {
        child->process = proc.hProcess;
        ok = AssignProcessToJobObject(job, child->process) && !cancelled() && ResumeThread(proc.hThread) != (DWORD)-1;
        if (!ok) TerminateProcess(child->process, 1);
    }
    close_handle(&proc.hThread); close_handle(&input); close_handle(&output); close_handle(&error);
    return ok;
}

static void close_child(Child *child) {
    close_handle(&child->input); close_handle(&child->output); close_handle(&child->process);
}

static int finish(Child *child) {
    close_handle(&child->input);
    DWORD code, count;
    unsigned char extra;
    return WaitForSingleObject(child->process, 30000) == WAIT_OBJECT_0 &&
           GetExitCodeProcess(child->process, &code) && code == 0 &&
           !ReadFile(child->output, &extra, 1, &count, 0) && GetLastError() == ERROR_BROKEN_PIPE;
}

static uint64_t random_word(uint64_t *state) {
    uint64_t x = (*state += 0x9e3779b97f4a7c15ULL);
    x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ULL;
    x = (x ^ (x >> 27)) * 0x94d049bb133111ebULL;
    return x ^ (x >> 31);
}

static double uniform(uint64_t *state) { return (double)(random_word(state) >> 11) * 0x1p-53; }

static void prepare_noise(void) {
    if (image_seed == pack.seed) {
        memcpy(latent, pack.noise, sizeof(latent));
        return;
    }
    uint64_t state = image_seed;
    for (unsigned i = 0; i < LATENT;) {
        double x = 2.0 * uniform(&state) - 1.0, y = 2.0 * uniform(&state) - 1.0;
        double r = x * x + y * y;
        if (!(r > 0.0 && r < 1.0)) continue;
        double scale = math_sqrt(-2.0 * math_log(r) / r);
        latent[i++] = (_Float16)(x * scale);
        latent[i++] = (_Float16)(y * scale);
    }
}

static int read_image(Child *child, unsigned slot) {
    for (unsigned i = 0; i < LATENT; ++i) {
        unsigned c = i % CHANNELS;
        float value = (float)latent[i] * pack.scale[c] + pack.mean[c];
        if (!(value >= -65504.0f && value <= 65504.0f)) return 0;
        vae_input[i] = (_Float16)value;
    }
    if (!exchange(child->input, vae_input, sizeof(vae_input), 1) ||
        !exchange(child->output, half_pixels, sizeof(half_pixels), 0)) return 0;
    for (unsigned i = 0; i < PIXELS; ++i) {
        float value = (float)half_pixels[i];
        if (!(value >= -65504.0f && value <= 65504.0f)) return 0;
        float x = (value + 1.0f) * 127.5f;
        if (x <= 0) rgba[slot][i] = 0;
        else if (x >= 255) rgba[slot][i] = 255;
        else {
            unsigned n = (unsigned)x;
            float f = x - (float)n;
            rgba[slot][i] = (unsigned char)(n + (f > 0.5f || (f == 0.5f && (n & 1))));
        }
    }
    for (unsigned i = 0; i < PIXELS; i += 4) {
        bgra[slot][i] = rgba[slot][i + 2];
        bgra[slot][i + 1] = rgba[slot][i + 1];
        bgra[slot][i + 2] = rgba[slot][i];
        bgra[slot][i + 3] = 0;
    }
    return PostMessageW(window, WM_IMAGE, slot, 0);
}

static void big_endian(unsigned char *bytes, uint32_t value) {
    for (unsigned i = 0; i < 4; ++i) bytes[i] = (unsigned char)(value >> (24 - 8 * i));
}

static int png_chunk(HANDLE file, const char *kind, unsigned char *data, DWORD size) {
    unsigned char header[8], footer[4];
    big_endian(header, size); memcpy(header + 4, kind, 4);
    unsigned crc = compression_crc32_update(0xffffffffU, header + 4, 4);
    big_endian(footer, compression_crc32_finish(compression_crc32_update(crc, data, size)));
    return exchange(file, header, 8, 1) && (!size || exchange(file, data, size, 1)) && exchange(file, footer, 4, 1);
}

static int save_png(const WCHAR *filename, unsigned slot) {
    for (unsigned y = 0; y < WIDTH; ++y)
        memcpy(scanlines + y * (1 + 4 * WIDTH) + 1, rgba[slot] + y * 4 * WIDTH, 4 * WIDTH);
    size_t used;
    if (compression_zlib_store(scanlines, sizeof(scanlines), compressed, sizeof(compressed), &used) != 0) return 0;
    unsigned char signature[] = {137, 'P', 'N', 'G', 13, 10, 26, 10}, ihdr[13] = {0};
    big_endian(ihdr, WIDTH); big_endian(ihdr + 4, WIDTH); ihdr[8] = 8; ihdr[9] = 6;
    HANDLE file = CreateFileW(filename, GENERIC_WRITE, FILE_SHARE_READ, 0, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, 0);
    if (file == INVALID_HANDLE_VALUE) return 0;
    int ok = exchange(file, signature, 8, 1) && png_chunk(file, "IHDR", ihdr, sizeof(ihdr)) &&
             png_chunk(file, "IDAT", compressed, (DWORD)used) && png_chunk(file, "IEND", 0, 0);
    return CloseHandle(file) && ok;
}

static DWORD WINAPI generate(void *unused) {
    (void)unused;
    Child denoise = {0}, vae = {0};
    unsigned denoise_header[] = {0x32534951U, SIDE * SIDE, 1}, vae_header[] = {0x31425651U, SIDE, 2};
    unsigned marker = 0, go = 0x21214f47U;
    WCHAR preview_path[PATH_CAP];
    enum Stage stage = VERIFY;
    int ok = verify_assets();
    if (ok) {
        stage = LOAD; PostMessageW(window, WM_STAGE, stage, 0);
        prepare_noise();
        ok = spawn(&denoise, pack.denoise, L"image-native.exe", L"--session-preview", L"denoiser.log") &&
             exchange(denoise.input, denoise_header, sizeof(denoise_header), 1) &&
             exchange(denoise.input, pack.conditioning, sizeof(pack.conditioning), 1) &&
             exchange(denoise.input, latent, sizeof(latent), 1) &&
             exchange(denoise.output, &marker, 4, 0) && marker == 0x50455453U &&
             exchange(denoise.output, latent, sizeof(latent), 0);
    }
    if (ok) {
        stage = PREVIEW; PostMessageW(window, WM_STAGE, stage, 0);
        ok = spawn(&vae, pack.vae, L"image-vae.exe", L"", L"vae.log") &&
             exchange(vae.input, vae_header, sizeof(vae_header), 1) && read_image(&vae, 0);
    }
    if (ok) {
        stage = SAMPLE; PostMessageW(window, WM_STAGE, stage, 0);
        ok = exchange(denoise.input, &go, 4, 1) && exchange(denoise.output, latent, sizeof(latent), 0);
    }
    if (ok) {
        stage = DECODE; PostMessageW(window, WM_STAGE, stage, 0);
        ok = read_image(&vae, 1);
    }
    if (ok) {
        stage = WRITE_IMAGE; PostMessageW(window, WM_STAGE, stage, 0);
        ok = finish(&denoise) && finish(&vae) && path(preview_path, run_dir, L"step-1.png") &&
             save_png(preview_path, 0) && save_png(final_path, 1);
    }
    if (!ok) TerminateJobObject(job, 1);
    close_child(&denoise); close_child(&vae);
    PostMessageW(window, WM_FINISHED, ok && !cancelled(), stage);
    return 0;
}

static int contains(const unsigned char *bytes, DWORD count, const char *needle) {
    unsigned n = 0;
    while (needle[n]) ++n;
    for (DWORD i = 0; i + n <= count; ++i) {
        unsigned j = 0;
        while (j < n && bytes[i + j] == (unsigned char)needle[j]) ++j;
        if (j == n) return 1;
    }
    return 0;
}

static void tick(void) {
    if (!worker) return;
    ULONGLONG elapsed = GetTickCount64() - started;
    if (elapsed >= MAX_RUN_MS && InterlockedCompareExchange(&cancellation, 2, 0) == 0) TerminateJobObject(job, 2);
    if (cancelled()) return;
    HANDLE file = CreateFileW(log_path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, 0, OPEN_EXISTING, 0, 0);
    if (file != INVALID_HANDLE_VALUE) {
        DWORD count;
        if (ReadFile(file, progress_log, sizeof(progress_log), &count, 0)) {
            for (int i = steps + 1; i <= 8; ++i) {
                char line[] = "Completed NPU step: 0\n";
                line[20] = (char)('0' + i);
                if (contains(progress_log, count, line)) steps = i;
            }
        }
        close_handle(&file);
    }
    const WCHAR *phases[] = {L"Verifying local model files", L"Loading contexts / computing prefix",
        L"Decoding live preview on NPU", L"Denoising on NPU", L"Decoding final image on NPU", L"Saving PNGs"};
    WCHAR status[128] = {0}, seconds[24], index[24];
    append(status, 128, current_stage == LOAD && steps ? L"Denoising on NPU" : phases[current_stage]);
    if (steps) {
        number(index, (unsigned)steps); append(status, 128, L"  |  Step ");
        append(status, 128, index); append(status, 128, L"/8");
    }
    number(seconds, elapsed / 1000);
    append(status, 128, L"  |  "); append(status, 128, seconds); append(status, 128, L" s");
    SetWindowTextW(status_box, status);
}

static int scale(int n) { return n * (int)dpi / 96; }
static void controls(int done) {
    EnableWindow(run_button, loaded && !worker);
    EnableWindow(browse_button, loaded && !worker);
    EnableWindow(seed_box, !worker);
    EnableWindow(cancel_button, worker && !cancelled());
    EnableWindow(save_button, !worker && done);
}

static int load_prompt(const WCHAR *filename, int defaults) {
    HANDLE file = CreateFileW(filename, GENERIC_READ, FILE_SHARE_READ, 0, OPEN_EXISTING, 0, 0);
    GuiPack *candidate = VirtualAlloc(0, sizeof(*candidate), MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    LARGE_INTEGER bytes;
    int ok = candidate && file != INVALID_HANDLE_VALUE && GetFileSizeEx(file, &bytes) &&
             bytes.QuadPart == sizeof(*candidate) && exchange(file, candidate, sizeof(*candidate), 0) &&
             candidate->magic == 0x31504951U && candidate->denoise[0] && !candidate->denoise[PATH_CAP - 1] &&
             candidate->vae[0] && !candidate->vae[PATH_CAP - 1] && candidate->label[0] && !candidate->label[LABEL_CAP - 1];
    close_handle(&file);
    if (ok && !defaults) {
        ok = loaded && same_bytes(candidate->denoise, pack.denoise, sizeof(pack.denoise)) &&
             same_bytes(candidate->vae, pack.vae, sizeof(pack.vae)) &&
             same_bytes(candidate->digests, pack.digests, sizeof(pack.digests)) &&
             same_bytes(candidate->conditioning, pack.conditioning, 8 * 32);
    }
    if (ok) {
        WCHAR seed[24];
        memcpy(&pack, candidate, sizeof(pack));
        number(seed, pack.seed); SetWindowTextW(seed_box, seed);
        SetWindowTextW(prompt, pack.label);
        SetWindowTextW(status_box, L"Ready. This prompt is already encoded.");
        loaded = 1;
    } else SetWindowTextW(status_box, defaults ? L"Invalid local default.qip." :
                          L"Prompt bundle does not match this installation.");
    if (candidate) VirtualFree(candidate, 0, MEM_RELEASE);
    controls(saved_image);
    return ok;
}

static void browse(void) {
    WCHAR selected[PATH_CAP] = {0};
    OPENFILENAMEW dialog = {.lStructSize = sizeof(dialog), .hwndOwner = window, .lpstrFile = selected,
        .nMaxFile = PATH_CAP, .lpstrFilter = L"Prepared prompts (*.qip)\0*.qip\0",
        .Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR};
    if (GetOpenFileNameW(&dialog)) load_prompt(selected, 0);
}

static void save_as(void) {
    WCHAR selected[PATH_CAP] = L"image.png";
    OPENFILENAMEW dialog = {.lStructSize = sizeof(dialog), .hwndOwner = window, .lpstrFile = selected,
        .nMaxFile = PATH_CAP, .lpstrFilter = L"PNG (*.png)\0*.png\0", .lpstrDefExt = L"png",
        .Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR};
    if (GetSaveFileNameW(&dialog))
        SetWindowTextW(status_box, CopyFileW(final_path, selected, FALSE) ? L"Copy saved." : L"Cannot save the PNG copy.");
}

static int start_run(void) {
    if (!loaded || worker) return 0;
    WCHAR input[12];
    int count = GetWindowTextW(seed_box, input, 12);
    uint64_t value = 0;
    if (!count || count > 10) {
        SetWindowTextW(status_box, L"Enter a seed between 0 and 4294967295."); return 0;
    }
    for (int i = 0; i < count; ++i) {
        if (input[i] < '0' || input[i] > '9') { SetWindowTextW(status_box, L"Enter a numeric seed."); return 0; }
        value = value * 10 + (unsigned)(input[i] - '0');
    }
    if (value > UINT32_MAX) { SetWindowTextW(status_box, L"Seed exceeds 4294967295."); return 0; }
    WCHAR parent[PATH_CAP], name[64] = L"run-", suffix[24];
    number(suffix, GetCurrentProcessId()); append(name, 64, suffix); append(name, 64, L"-");
    number(suffix, GetTickCount64()); append(name, 64, suffix);
    if (!path(parent, root, L"runs") || (!CreateDirectoryW(parent, 0) && GetLastError() != ERROR_ALREADY_EXISTS) ||
        !path(run_dir, parent, name) || !CreateDirectoryW(run_dir, 0) ||
        !path(log_path, run_dir, L"denoiser.log") || !path(final_path, run_dir, L"image.png")) {
        SetWindowTextW(status_box, L"Cannot create a result directory beside the GUI."); return 0;
    }
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits = {0};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    job = CreateJobObjectW(0, 0);
    if (!job || !SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limits, sizeof(limits)) ||
        !SetTimer(window, 1, 150, 0)) {
        close_handle(&job);
        SetWindowTextW(status_box, L"Cannot initialize the native run."); return 0;
    }
    image_seed = (DWORD)value;
    InterlockedExchange(&cancellation, 0);
    have_image[0] = have_image[1] = steps = saved_image = 0;
    current_stage = VERIFY; started = GetTickCount64();
    SetWindowTextW(trail, run_dir);
    worker = CreateThread(0, 0, generate, 0, 0, 0);
    if (!worker) {
        KillTimer(window, 1); close_handle(&job);
        SetWindowTextW(status_box, L"Cannot launch the worker thread.");
    }
    InvalidateRect(window, 0, TRUE);
    controls(0); tick();
    return worker != 0;
}

static void stop_run(void) {
    if (worker && InterlockedCompareExchange(&cancellation, 1, 0) == 0) {
        TerminateJobObject(job, 1);
        SetWindowTextW(status_box, L"Cancelling...");
        controls(0);
    }
}

static void layout(void) {
    RECT r; GetClientRect(window, &r);
    int m = scale(16), w = r.right - 2 * m, pane = (w - m) / 2;
    MoveWindow(prompt, m, m, w - scale(126), scale(54), TRUE);
    MoveWindow(browse_button, r.right - m - scale(120), m, scale(120), scale(30), TRUE);
    MoveWindow(seed_label, m, scale(81), scale(43), scale(28), TRUE);
    MoveWindow(seed_box, m + scale(48), scale(76), scale(115), scale(28), TRUE);
    MoveWindow(run_button, m + scale(175), scale(75), scale(108), scale(30), TRUE);
    MoveWindow(cancel_button, m + scale(290), scale(75), scale(80), scale(30), TRUE);
    MoveWindow(save_button, m + scale(377), scale(75), scale(110), scale(30), TRUE);
    MoveWindow(status_box, m, scale(119), w, scale(23), TRUE);
    MoveWindow(trail, m, r.bottom - scale(30), w, scale(22), TRUE);
    for (int i = 0; i < 2; ++i) {
        int x = m + i * (pane + m);
        MoveWindow(pane_labels[i], x, scale(150), pane, scale(22), TRUE);
        panes[i] = (RECT){x, scale(175), x + pane, r.bottom - scale(40)};
    }
    InvalidateRect(window, 0, TRUE);
}

static void paint(HWND hwnd) {
    PAINTSTRUCT ps;
    HDC dc = BeginPaint(hwnd, &ps);
    BITMAPINFO bitmap = {.bmiHeader = {.biSize = sizeof(BITMAPINFOHEADER), .biWidth = WIDTH,
        .biHeight = -WIDTH, .biPlanes = 1, .biBitCount = 32}};
    SetStretchBltMode(dc, COLORONCOLOR);
    for (unsigned i = 0; i < 2; ++i) {
        RECT r = panes[i];
        FillRect(dc, &r, (HBRUSH)(COLOR_WINDOW + 1));
        if (have_image[i]) {
            int w = r.right - r.left, h = r.bottom - r.top, edge = w < h ? w : h;
            if (edge > 0) StretchDIBits(dc, r.left + (w - edge) / 2, r.top + (h - edge) / 2, edge, edge,
                                       0, 0, WIDTH, WIDTH, bgra[i], &bitmap, DIB_RGB_COLORS, SRCCOPY);
        }
    }
    EndPaint(hwnd, &ps);
}

static void set_font(void) {
    HFONT next = CreateFontW(-scale(16), 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET,
                             0, 0, 0, 0, L"Segoe UI");
    if (next) {
        for (unsigned i = 0; i < sizeof(labels) / sizeof(*labels); ++i) SendMessageW(labels[i], WM_SETFONT, (WPARAM)next, TRUE);
        for (unsigned i = 0; i < 2; ++i) SendMessageW(pane_labels[i], WM_SETFONT, (WPARAM)next, TRUE);
        if (font) DeleteObject(font);
        font = next;
    }
}

static LRESULT CALLBACK procedure(HWND hwnd, UINT message, WPARAM w, LPARAM l) {
    switch (message) {
    case WM_SIZE: if (prompt) layout(); return 0;
    case WM_GETMINMAXINFO: {
        MINMAXINFO *info = (MINMAXINFO *)l;
        info->ptMinTrackSize.x = scale(570); info->ptMinTrackSize.y = scale(440); return 0;
    }
    case WM_DPICHANGED: {
        dpi = LOWORD(w);
        const RECT *r = (const RECT *)l;
        set_font(); SetWindowPos(hwnd, 0, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER);
        return 0;
    }
    case WM_PAINT: paint(hwnd); return 0;
    case WM_TIMER: tick(); return 0;
    case WM_STAGE: if (w <= WRITE_IMAGE) { current_stage = (int)w; tick(); } return 0;
    case WM_IMAGE: if (w < 2) { have_image[w] = 1; InvalidateRect(hwnd, &panes[w], TRUE); } return 0;
    case WM_FINISHED: {
        const WCHAR *errors[] = {L"Model assets do not match this bundle.", L"Could not load or run the denoiser.",
            L"Could not decode the preview.", L"Could not finish denoising.", L"Could not decode the final image.",
            L"Could not save PNGs or close the native runners."};
        KillTimer(hwnd, 1); close_handle(&worker); close_handle(&job);
        SetWindowTextW(status_box, w ? L"Done. Preview and final PNG saved." :
            cancellation == 2 ? L"Timed out. See the run logs." : cancelled() ? L"Cancelled." :
            errors[l >= VERIFY && l <= WRITE_IMAGE ? l : WRITE_IMAGE]);
        saved_image = w != 0;
        controls(saved_image);
        if (closing) DestroyWindow(hwnd);
        return 0;
    }
    case WM_COMMAND:
        if (HIWORD(w) == BN_CLICKED) switch (LOWORD(w)) {
        case IDC_PROMPT: if (!worker) browse(); break;
        case IDC_RUN: start_run(); break;
        case IDC_CANCEL: stop_run(); break;
        case IDC_SAVE: if (!worker && saved_image) save_as(); break;
        }
        return 0;
    case WM_CLOSE: if (worker) { closing = 1; stop_run(); } else DestroyWindow(hwnd); return 0;
    case WM_DESTROY: PostQuitMessage(0); return 0;
    }
    return DefWindowProcW(hwnd, message, w, l);
}

static HWND child(const WCHAR *kind, const WCHAR *text, DWORD style, unsigned id) {
    return CreateWindowExW(kind[0] == 'E' ? WS_EX_CLIENTEDGE : 0, kind, text, WS_CHILD | WS_VISIBLE | style, 0, 0, 10, 10,
                           window, (HMENU)(UINT_PTR)id, instance, 0);
}

void mainCRTStartup(void) {
    DWORD size = GetModuleFileNameW(0, root, PATH_CAP);
    if (!size || size >= PATH_CAP || !IsProcessorFeaturePresent(PF_ARM_V8_CRYPTO_INSTRUCTIONS_AVAILABLE)) ExitProcess(1);
    while (size && root[size - 1] != '\\') --size;
    if (!size) ExitProcess(1);
    root[size - 1] = 0;
    instance = GetModuleHandleW(0);
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    WNDCLASSEXW cls = {.cbSize = sizeof(cls), .lpfnWndProc = procedure, .hInstance = instance,
        .hCursor = LoadCursorW(0, (const WCHAR *)IDC_ARROW), .hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1),
        .lpszClassName = L"NewosImageGen"};
    if (!RegisterClassExW(&cls)) ExitProcess(1);
    window = CreateWindowExW(WS_EX_CONTROLPARENT, cls.lpszClassName, L"Newos Image Generation",
                            WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, CW_USEDEFAULT, CW_USEDEFAULT, 760, 560,
                            0, 0, instance, 0);
    if (!window) ExitProcess(1);
    dpi = GetDpiForWindow(window);
    labels[0] = prompt = child(L"STATIC", L"This installation needs a prepared default.qip beside image-gui.exe.", SS_NOPREFIX, 0);
    labels[1] = browse_button = child(L"BUTTON", L"&Open prompt...", WS_TABSTOP, IDC_PROMPT);
    labels[2] = seed_label = child(L"STATIC", L"Seed:", 0, 0);
    labels[3] = seed_box = child(L"EDIT", L"", WS_TABSTOP | ES_NUMBER, IDC_SEED);
    labels[4] = run_button = child(L"BUTTON", L"&Generate", WS_TABSTOP | BS_DEFPUSHBUTTON, IDC_RUN);
    labels[5] = cancel_button = child(L"BUTTON", L"&Cancel", WS_TABSTOP, IDC_CANCEL);
    labels[6] = save_button = child(L"BUTTON", L"&Save copy...", WS_TABSTOP, IDC_SAVE);
    labels[7] = status_box = child(L"STATIC", L"Run the offline GUI preparation first.", SS_NOPREFIX, IDC_STATUS);
    trail = child(L"STATIC", L"", SS_PATHELLIPSIS | SS_NOPREFIX, IDC_TRAIL);
    pane_labels[0] = child(L"STATIC", L"Step 1 of 8 - noisy preview", SS_CENTER, 0);
    pane_labels[1] = child(L"STATIC", L"Final image", SS_CENTER, 0);
    for (unsigned i = 0; i < sizeof(labels) / sizeof(*labels); ++i) if (!labels[i]) ExitProcess(1);
    if (!trail || !pane_labels[0] || !pane_labels[1]) ExitProcess(1);
    SendMessageW(seed_box, EM_SETLIMITTEXT, 10, 0);
    set_font(); SetWindowPos(window, 0, 0, 0, scale(760), scale(560), SWP_NOMOVE | SWP_NOZORDER);
    layout(); controls(0); ShowWindow(window, SW_SHOW);
    WCHAR initial[PATH_CAP];
    if (path(initial, root, L"default.qip") && GetFileAttributesW(initial) != INVALID_FILE_ATTRIBUTES)
        load_prompt(initial, 1);
    MSG message;
    int result;
    while ((result = GetMessageW(&message, 0, 0, 0)) > 0)
        if (!IsDialogMessageW(window, &message)) { TranslateMessage(&message); DispatchMessageW(&message); }
    if (font) DeleteObject(font);
    ExitProcess(result < 0 ? 1 : 0);
}
