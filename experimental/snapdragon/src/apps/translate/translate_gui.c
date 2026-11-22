#define GEMMA_GUI 1
#include "translate.c"
#undef mainCRTStartup

typedef long long GuiResult;
typedef struct GuiRect { i32 left, top, right, bottom; } GuiRect;
typedef struct GuiMessage { void *window; u32 message; u64 word; long long data; u32 time; i32 x, y; u32 private_data; } GuiMessage;
typedef struct GuiClass {
    u32 size, style;
    GuiResult (*procedure)(void *, u32, u64, long long);
    i32 class_bytes, window_bytes;
    void *instance, *icon, *cursor, *background;
    const u16 *menu, *name;
    void *small_icon;
} GuiClass;

__declspec(dllimport) u16 RegisterClassExW(const GuiClass *);
__declspec(dllimport) void *CreateWindowExW(u32, const u16 *, const u16 *, u32, i32, i32, i32, i32, void *, void *, void *, void *);
__declspec(dllimport) GuiResult DefWindowProcW(void *, u32, u64, long long);
__declspec(dllimport) int GetMessageW(GuiMessage *, void *, u32, u32);
__declspec(dllimport) int TranslateMessage(const GuiMessage *);
__declspec(dllimport) GuiResult DispatchMessageW(const GuiMessage *);
__declspec(dllimport) int IsDialogMessageW(void *, GuiMessage *);
__declspec(dllimport) int PostMessageW(void *, u32, u64, long long);
__declspec(dllimport) GuiResult SendMessageW(void *, u32, u64, long long);
__declspec(dllimport) int SetWindowTextW(void *, const u16 *);
__declspec(dllimport) int GetWindowTextW(void *, u16 *, int);
__declspec(dllimport) int GetWindowTextLengthW(void *);
__declspec(dllimport) int EnableWindow(void *, int);
__declspec(dllimport) int MoveWindow(void *, i32, i32, i32, i32, int);
__declspec(dllimport) int GetClientRect(void *, GuiRect *);
__declspec(dllimport) int ShowWindow(void *, int);
__declspec(dllimport) int DestroyWindow(void *);
__declspec(dllimport) void PostQuitMessage(int);
__declspec(dllimport) void *LoadCursorW(void *, const u16 *);
__declspec(dllimport) void *LoadIconW(void *, const u16 *);
__declspec(dllimport) void *SetFocus(void *);
__declspec(dllimport) int SetProcessDpiAwarenessContext(void *);
__declspec(dllimport) u32 GetDpiForWindow(void *);
__declspec(dllimport) int SetWindowPos(void *, void *, i32, i32, i32, i32, u32);
__declspec(dllimport) void *CreateFontW(i32, i32, i32, i32, i32, u32, u32, u32, u32, u32, u32, u32, u32, const u16 *);
__declspec(dllimport) int DeleteObject(void *);
__declspec(dllimport) u64 GetTickCount64(void);
__declspec(dllimport) u64 SetTimer(void *, u64, u32, void *);
__declspec(dllimport) int KillTimer(void *, u64);
__declspec(dllimport) void *GetProcessHeap(void);
__declspec(dllimport) void *HeapAlloc(void *, u32, u64);
__declspec(dllimport) void *HeapReAlloc(void *, u32, void *, u64);
__declspec(dllimport) int HeapFree(void *, u32, void *);

#define GW(text) ((const u16 *)L##text)
enum { GUI_READY = 0x8001, GUI_TEXT, GUI_DONE, GUI_FINISHED };
enum {
    GUI_EDIT_TIMER = 1, GUI_EDIT_DELAY = 450, GUI_BUCKET_COUNT = 131072,
    GUI_PARAGRAPH_LIMIT = GEMMA_TOKENIZER_MAX_BYTES / 2,
    GUI_OUTPUT_LIMIT = sizeof(document_output) * 2
};
typedef struct GuiParagraph {
    u64 hash;
    u32 start, input_size, output_size, next;
    u16 *output;
    int failed;
} GuiParagraph;
typedef struct GuiDocument {
    u16 input[GEMMA_TOKENIZER_MAX_BYTES];
    GuiParagraph paragraphs[GUI_PARAGRAPH_LIMIT];
    u32 size, count;
} GuiDocument;
typedef struct GuiBuffer { u16 *text; u32 size, capacity; } GuiBuffer;

static void *gui_window, *gui_input, *gui_output, *gui_from, *gui_to, *gui_button, *gui_status;
static void *gui_labels[4], *gui_font, *gui_signal, *gui_thread, *gui_heap;
static u32 gui_dpi = 96, gui_stop, gui_exit_code;
static int gui_loaded, gui_busy, gui_closing, gui_exited;
static char gui_codes[581][32], gui_source[32], gui_target[32], gui_request[GEMMA_TOKENIZER_MAX_BYTES];
static char gui_second[129];
static u16 gui_names[581][256];
static u32 gui_language_count;
static GuiDocument gui_documents[2];
static GuiDocument *gui_current = &gui_documents[0];
static u32 gui_buckets[GUI_BUCKET_COUNT], gui_from_id, gui_to_id, gui_active[2], gui_cursor;
static u32 gui_job_count, gui_remaining, gui_emitting_lane;
static u64 gui_edit_due;
static int gui_pending, gui_retry, gui_output_error, gui_segment_failed, gui_first;
static GuiBuffer gui_partial[2], gui_display;

static int gui_cancelled(void) { return (int)__atomic_load_n(&gui_stop, __ATOMIC_ACQUIRE); }

static int gui_next(void) {
    if (WaitForSingleObject(gui_signal, 0xffffffffU) != 0 || gui_cancelled()) return 0;
    source_language = gui_source; target_language = gui_target; source_text = gui_request;
    gui_emitting_lane = 0;
    return (int)gui_job_count;
}

static const char *gui_text_for_lane(u32 lane) { return lane ? gui_second : gui_request; }
static void gui_output_lane(u32 lane) { gui_emitting_lane = lane; }
static void gui_token(u32 lane, u32 token) {
    if (!translate_quiet) {
        text("GUI paragraph token: "); number(gui_active[lane == 2 ? gui_emitting_lane : lane]);
        text(" "); number(token); text("\n");
    }
}

static int gui_write(const u8 *bytes, u32 size) {
    if (gui_cancelled()) return 0;
    u16 *wide = HeapAlloc(gui_heap, 0, ((u64)size * 2 + 1) * sizeof(u16));
    if (!wide) return 0;
    int count = MultiByteToWideChar(65001, 8, (const char *)bytes, (int)size, wide, (int)size);
    if (count <= 0) { HeapFree(gui_heap, 0, wide); return 0; }
    u32 expanded = (u32)count;
    for (int index = 0; index < count; ++index) if (wide[index] == '\n' && (!index || wide[index - 1] != '\r')) ++expanded;
    u32 units = expanded;
    wide[expanded] = 0;
    for (int index = count; index > 0;) {
        u16 value = wide[--index]; wide[--expanded] = value;
        if (value == '\n' && (!index || wide[index - 1] != '\r')) wide[--expanded] = '\r';
    }
    if (!PostMessageW(gui_window, GUI_TEXT, units | (u64)gui_emitting_lane << 32, (long long)wide)) {
        HeapFree(gui_heap, 0, wide); return 0;
    }
    return 1;
}

static void gui_ready(void) {
    gui_language_count = tokenizer.language_count;
    for (u32 index = 0; index < gui_language_count; ++index) {
        const u8 *record = tokenizer.languages + index * 16;
        u32 code_size = read32(record + 4), name_size = read32(record + 12);
        if (code_size >= 32) { gui_language_count = 0; break; }
        memcpy(gui_codes[index], tokenizer.strings + read32(record), code_size);
        int count = MultiByteToWideChar(65001, 8, (const char *)tokenizer.strings + read32(record + 8),
                                       (int)name_size, gui_names[index], 210);
        if (count <= 0) { gui_language_count = 0; break; }
        gui_names[index][count++] = ' '; gui_names[index][count++] = '(';
        for (u32 offset = 0; offset < code_size; ++offset) gui_names[index][count++] = (u16)gui_codes[index][offset];
        gui_names[index][count++] = ')'; gui_names[index][count] = 0;
    }
    PostMessageW(gui_window, GUI_READY, 0, 0);
}

static void gui_lane_done(u32 lane, int result) { PostMessageW(gui_window, GUI_DONE, (u64)(long long)result, lane); }
static void gui_done(int result) { gui_lane_done(0, result); }
static void gui_finished(u32 result) { PostMessageW(gui_window, GUI_FINISHED, result, 0); }
static u32 gui_worker(void *unused) { (void)unused; translate_engine_main(); return 0; }
static i32 gui_scale(i32 value) { return (i32)((u32)value * gui_dpi / 96); }

static void gui_controls(int enabled) {
    EnableWindow(gui_from, enabled); EnableWindow(gui_to, enabled);
    EnableWindow(gui_input, !gui_closing);
    EnableWindow(gui_button, enabled && GetWindowTextLengthW(gui_input) > 0);
}

static void gui_layout(void) {
    GuiRect rect; if (!GetClientRect(gui_window, &rect)) return;
    i32 margin = gui_scale(20), gap = gui_scale(12), width = rect.right - margin * 2;
    i32 half_width = (width - gap) / 2, top = gui_scale(112);
    i32 editor_height = (rect.bottom - gui_scale(234)) / 2;
    if (editor_height < gui_scale(40)) editor_height = gui_scale(40);
    MoveWindow(gui_labels[0], margin, gui_scale(16), half_width, gui_scale(24), 1);
    MoveWindow(gui_labels[1], margin + half_width + gap, gui_scale(16), half_width, gui_scale(24), 1);
    MoveWindow(gui_from, margin, gui_scale(42), half_width, gui_scale(320), 1);
    MoveWindow(gui_to, margin + half_width + gap, gui_scale(42), half_width, gui_scale(320), 1);
    MoveWindow(gui_labels[2], margin, gui_scale(84), width, gui_scale(24), 1);
    MoveWindow(gui_input, margin, top, width, editor_height, 1);
    top += editor_height + gap;
    MoveWindow(gui_button, margin + width - gui_scale(120), top, gui_scale(120), gui_scale(34), 1);
    top += gui_scale(44);
    MoveWindow(gui_labels[3], margin, top, width, gui_scale(24), 1);
    top += gui_scale(26);
    MoveWindow(gui_output, margin, top, width, editor_height, 1);
    MoveWindow(gui_status, margin, rect.bottom - gui_scale(30), width, gui_scale(24), 1);
}

static void gui_set_font(void) {
    void *old = gui_font;
    gui_font = CreateFontW(-gui_scale(16), 0, 0, 0, 400, 0, 0, 0, 1, 0, 0, 5, 0, GW("Segoe UI"));
    void *controls[] = {gui_input, gui_output, gui_from, gui_to, gui_button, gui_status,
                       gui_labels[0], gui_labels[1], gui_labels[2], gui_labels[3]};
    for (u32 index = 0; index < 10; ++index) SendMessageW(controls[index], 0x30, (u64)gui_font, 1);
    if (old) DeleteObject(old);
}

static void gui_buffer_free(GuiBuffer *buffer) {
    if (buffer->text) HeapFree(gui_heap, 0, buffer->text);
    *buffer = (GuiBuffer){0};
}

static int gui_append(GuiBuffer *buffer, const u16 *text, u32 size) {
    if (size > GUI_OUTPUT_LIMIT - buffer->size) return 0;
    u32 needed = buffer->size + size + 1;
    if (buffer->capacity < needed) {
        u32 capacity = buffer->capacity ? buffer->capacity * 2 : 128;
        if (capacity < needed) capacity = needed;
        if (capacity > GUI_OUTPUT_LIMIT + 1) capacity = GUI_OUTPUT_LIMIT + 1;
        u16 *storage = buffer->text ? HeapReAlloc(gui_heap, 0, buffer->text, (u64)capacity * sizeof(u16)) :
            HeapAlloc(gui_heap, 0, (u64)capacity * sizeof(u16));
        if (!storage) return 0;
        buffer->text = storage; buffer->capacity = capacity;
    }
    if (size) memcpy(buffer->text + buffer->size, text, (u64)size * sizeof(u16));
    buffer->size += size;
    buffer->text[buffer->size] = 0;
    return 1;
}

static int gui_render(void) {
    GuiDocument *document = gui_current;
    u32 position = 0;
    gui_display.size = 0;
    for (u32 i = 0; i < document->count; ++i) {
        const GuiParagraph *part = &document->paragraphs[i];
        if (!gui_append(&gui_display, document->input + position, part->start - position)) return 0;
        if (part->output) {
            if (!gui_append(&gui_display, part->output, part->output_size)) return 0;
        } else if (gui_busy)
            for (u32 lane = 0; lane < gui_job_count; ++lane)
                if (i == gui_active[lane] && gui_partial[lane].size &&
                    !gui_append(&gui_display, gui_partial[lane].text, gui_partial[lane].size)) return 0;
        position = part->start + part->input_size;
    }
    return gui_append(&gui_display, document->input + position, document->size - position) &&
        SetWindowTextW(gui_output, gui_display.text);
}

static int gui_same_text(const u16 *a, const u16 *b, u32 size) {
    for (u32 i = 0; i < size; ++i) if (a[i] != b[i]) return 0;
    return 1;
}

static int gui_horizontal_space(u16 character) { return character == ' ' || character == '\t'; }
static int gui_line_break(u16 character) { return character == '\r' || character == '\n'; }

static int gui_snapshot(void) {
    GuiDocument *previous = gui_current;
    GuiDocument *next = previous == &gui_documents[0] ? &gui_documents[1] : &gui_documents[0];
    int size = GetWindowTextLengthW(gui_input);
    if (size < 0 || (u32)size >= GEMMA_TOKENIZER_MAX_BYTES ||
        GetWindowTextW(gui_input, next->input, GEMMA_TOKENIZER_MAX_BYTES) != size ||
        (size && !WideCharToMultiByte(65001, 0x80, next->input, -1, gui_request, sizeof(gui_request), 0, 0)))
        return 0;
    GuiResult from = SendMessageW(gui_from, 0x147, 0, 0), to = SendMessageW(gui_to, 0x147, 0, 0);
    if (from < 0 || to < 0) return 0;
    from = SendMessageW(gui_from, 0x150, (u64)from, 0); to = SendMessageW(gui_to, 0x150, (u64)to, 0);
    if ((u64)from >= gui_language_count || (u64)to >= gui_language_count) return 0;
    memset(gui_buckets, 0, sizeof(gui_buckets));
    // Match by exact paragraph contents rather than line index so inserting or moving a line reuses its output.
    if ((u32)from == gui_from_id && (u32)to == gui_to_id)
        for (u32 i = previous->count; i > 0; --i) {
            GuiParagraph *part = &previous->paragraphs[i - 1];
            if (!part->output && (!part->failed || gui_retry)) continue;
            u32 bucket = (u32)part->hash & (GUI_BUCKET_COUNT - 1);
            part->next = gui_buckets[bucket]; gui_buckets[bucket] = i;
        }
    next->size = (u32)size;
    next->count = 0;
    for (u32 position = 0; position < next->size;) {
        u32 start = position;
        while (position < next->size && !gui_line_break(next->input[position])) ++position;
        u32 end = position;
        if (position < next->size) ++position;
        while (start < end && gui_horizontal_space(next->input[start])) ++start;
        while (end > start && gui_horizontal_space(next->input[end - 1])) --end;
        if (start == end) continue;
        GuiParagraph *part = &next->paragraphs[next->count++];
        *part = (GuiParagraph){.start = start, .input_size = end - start};
        part->hash = fingerprint(next->input + start, part->input_size * sizeof(u16));
        u32 *link = &gui_buckets[(u32)part->hash & (GUI_BUCKET_COUNT - 1)];
        while (*link) {
            GuiParagraph *match = &previous->paragraphs[*link - 1];
            if (part->hash == match->hash && part->input_size == match->input_size &&
                gui_same_text(next->input + start, previous->input + match->start, part->input_size)) {
                part->output = match->output; part->output_size = match->output_size; part->failed = match->failed;
                match->output = 0; *link = match->next;
                break;
            }
            link = &match->next;
        }
    }
    for (u32 i = 0; i < previous->count; ++i)
        if (previous->paragraphs[i].output) HeapFree(gui_heap, 0, previous->paragraphs[i].output);
    previous->count = 0;
    gui_from_id = (u32)from; gui_to_id = (u32)to;
    gui_current = next;
    return 1;
}

static void gui_pump(void) {
    if (!gui_loaded || gui_busy || gui_closing) return;
    if (gui_pending) {
        if (GetTickCount64() < gui_edit_due) {
            gui_controls(1);
            SetWindowTextW(gui_status, GW("Waiting for typing to pause...")); return;
        }
        gui_pending = 0;
        if (!gui_snapshot()) {
            SetWindowTextW(gui_output, GW(""));
            SetWindowTextW(gui_status, GW("Input too long or invalid Unicode."));
            gui_controls(1);
            return;
        }
        gui_cursor = 0;
        gui_first = 1;
        gui_retry = gui_output_error = gui_segment_failed = 0;
        if (!gui_render()) gui_output_error = 1;
    }
    if (gui_output_error) {
        SetWindowTextW(gui_status, GW("Cannot display translation: output too large or out of memory."));
        gui_controls(1);
        return;
    }
    while (gui_cursor < gui_current->count) {
        u32 i = gui_cursor++;
        GuiParagraph *part = &gui_current->paragraphs[i];
        if (part->output) continue;
        if (part->failed) { gui_segment_failed = 1; continue; }
        int bytes = WideCharToMultiByte(65001, 0x80, gui_current->input + part->start, (int)part->input_size,
                                       gui_request, sizeof(gui_request) - 1, 0, 0);
        if (bytes <= 0) { gui_segment_failed = part->failed = 1; continue; }
        gui_request[bytes] = 0;
        join(gui_source, gui_codes[gui_from_id], ""); join(gui_target, gui_codes[gui_to_id], "");
        gui_active[0] = i;
        gui_job_count = 1;
        if (gui_pair_assets && !gui_first && bytes <= 128)
            for (u32 next = gui_cursor; next < gui_current->count; ++next) {
                GuiParagraph *other = &gui_current->paragraphs[next];
                if (other->output) continue;
                if (other->failed) { gui_segment_failed = 1; continue; }
                if (other->input_size <= 128) {
                    int second = WideCharToMultiByte(65001, 0x80, gui_current->input + other->start,
                        (int)other->input_size, gui_second, sizeof(gui_second) - 1, 0, 0);
                    if (second > 0) {
                        gui_second[second] = 0;
                        gui_active[1] = next;
                        gui_job_count = 2;
                        gui_cursor = next + 1;
                    }
                }
                break;
            }
        gui_first = 0;
        gui_remaining = gui_job_count;
        gui_busy = 1; gui_controls(0);
        SetWindowTextW(gui_status, gui_job_count == 2 ? GW("Translating two paragraphs...") : GW("Translating changed text..."));
        if (ReleaseSemaphore(gui_signal, 1, 0)) return;
        gui_busy = 0;
        SetWindowTextW(gui_status, GW("Cannot submit translation."));
        gui_controls(1);
        return;
    }
    gui_controls(1);
    SetWindowTextW(gui_status, gui_segment_failed ? GW("Cannot complete a text segment.") : GW("Ready"));
}

static void gui_schedule(void) {
    if (gui_closing) return;
    gui_pending = 1; gui_edit_due = GetTickCount64() + GUI_EDIT_DELAY;
    if (!GetWindowTextLengthW(gui_input)) SetWindowTextW(gui_output, GW(""));
    if (gui_loaded && !gui_busy) SetWindowTextW(gui_status, GW("Waiting for typing to pause..."));
    if (!SetTimer(gui_window, GUI_EDIT_TIMER, GUI_EDIT_DELAY, 0))
        SetWindowTextW(gui_status, GW("Cannot start live translation timer. Use Translate now."));
}

static GuiResult gui_procedure(void *window, u32 message, u64 word, long long data) {
    switch (message) {
        case 0x5: gui_layout(); return 0;
        case 0x24: {
            i32 *limits = (i32 *)data; limits[6] = gui_scale(420); limits[7] = gui_scale(460); return 0;
        }
        case 0x2e0: {
            gui_dpi = (u32)word & 65535; GuiRect *rect = (GuiRect *)data;
            gui_set_font(); SetWindowPos(window, 0, rect->left, rect->top, rect->right - rect->left, rect->bottom - rect->top, 0x14);
            gui_layout(); return 0;
        }
        case 0x111: {
            u32 control = (u32)word & 65535U, event = (u32)(word >> 16);
            if (control == 105 && event == 0 && gui_loaded && !gui_busy && !gui_closing) {
                KillTimer(window, GUI_EDIT_TIMER);
                gui_pending = gui_retry = 1; gui_edit_due = 0;
                gui_pump();
            }
            if ((control == 103 && event == 0x300) || ((control == 101 || control == 102) && event == 1)) {
                gui_controls(gui_loaded && !gui_busy && !gui_closing);
                gui_schedule();
            }
            return 0;
        }
        case 0x113:
            if (word != GUI_EDIT_TIMER) break;
            if (GetTickCount64() >= gui_edit_due) {
                KillTimer(window, GUI_EDIT_TIMER);
                if (gui_pending) gui_pump();
            }
            return 0;
        case GUI_READY:
            if (gui_closing) return 0;
            if (!gui_language_count) { SetWindowTextW(gui_status, GW("Invalid language table. Restart required.")); return 0; }
            for (u32 index = 0; index < gui_language_count; ++index) {
                void *combos[] = {gui_from, gui_to};
                for (u32 side = 0; side < 2; ++side) {
                    GuiResult item = SendMessageW(combos[side], 0x143, 0, (long long)gui_names[index]);
                    SendMessageW(combos[side], 0x151, (u64)item, index);
                }
            }
            for (u32 side = 0; side < 2; ++side) {
                void *combo = side ? gui_to : gui_from;
                for (u32 item = 0; item < gui_language_count; ++item) {
                    u64 index = (u64)SendMessageW(combo, 0x150, item, 0);
                    if (index < gui_language_count && equal(gui_codes[index], side ? "en" : "de")) SendMessageW(combo, 0x14e, item, 0);
                }
            }
            gui_loaded = 1; gui_controls(1); gui_pump(); return 0;
        case GUI_TEXT:
            if (!gui_closing && gui_busy && !gui_output_error) {
                u32 lane = (u32)(word >> 32);
                if (lane >= gui_job_count || !gui_append(&gui_partial[lane], (const u16 *)data, (u32)word) ||
                    (!gui_pending && !gui_render())) gui_output_error = 1;
            }
            HeapFree(gui_heap, 0, (void *)data); return 0;
        case GUI_DONE:
            if (!gui_busy || (u64)data >= gui_job_count) return 0;
            u32 lane = (u32)data;
            GuiBuffer *partial = &gui_partial[lane];
            if (gui_busy && !gui_closing) {
                GuiParagraph *part = &gui_current->paragraphs[gui_active[lane]];
                if (word == 1 && !gui_output_error && partial->size) {
                    part->output = partial->text; part->output_size = partial->size;
                    *partial = (GuiBuffer){0};
                } else part->failed = gui_segment_failed = 1;
            }
            gui_buffer_free(partial);
            if (word && --gui_remaining) return 0;
            gui_busy = 0;
            if (!gui_closing) {
                if (!word) {
                    gui_loaded = 0; gui_controls(0); SetWindowTextW(gui_status, GW("Translation failed. Restart required."));
                } else {
                    if (!gui_pending && !gui_render()) gui_output_error = 1;
                    gui_pump();
                }
            }
            return 0;
        case GUI_FINISHED:
            WaitForSingleObject(gui_thread, 0xffffffffU); gui_exited = 1; gui_loaded = 0; gui_exit_code = (u32)word;
            if (gui_closing) DestroyWindow(window);
            else { gui_controls(0); SetWindowTextW(gui_status, GW("Model failed. Check model/QNN assets.")); }
            return 0;
        case 0x10:
            if (gui_exited) { DestroyWindow(window); return 0; }
            KillTimer(window, GUI_EDIT_TIMER);
            gui_closing = 1; __atomic_store_n(&gui_stop, 1, __ATOMIC_RELEASE);
            gui_controls(0); SetWindowTextW(gui_status, GW("Closing...")); ReleaseSemaphore(gui_signal, 1, 0); return 0;
        case 0x2: PostQuitMessage(0); return 0;
    }
    return DefWindowProcW(window, message, word, data);
}

static void *gui_control(const u16 *kind, const u16 *label, u32 style, u32 id) {
    return CreateWindowExW(id == 103 || id == 104 ? 0x200 : 0,
                           kind, label, 0x50000000U | style, 0, 0, 10, 10, gui_window, (void *)(u64)id, 0, 0);
}

void mainCRTStartup(void) {
    gui_heap = GetProcessHeap();
    if (!gui_heap) ExitProcess(1);
    SetProcessDpiAwarenessContext((void *)(long long)-4);
    GuiClass definition = {0}; definition.size = sizeof(definition); definition.procedure = gui_procedure;
    definition.name = GW("NewosTranslateGemma"); definition.background = (void *)16;
    definition.cursor = LoadCursorW(0, (const u16 *)32512); definition.icon = LoadIconW(0, (const u16 *)32512);
    if (!RegisterClassExW(&definition)) ExitProcess(1);
    gui_window = CreateWindowExW(0x10000, definition.name, GW("Translate"), 0x00cf0000U,
                                 (i32)0x80000000U, (i32)0x80000000U, 720, 680, 0, 0, 0, 0);
    if (!gui_window) ExitProcess(1);
    gui_dpi = GetDpiForWindow(gui_window);
    SetWindowPos(gui_window, 0, 0, 0, gui_scale(720), gui_scale(680), 0x16);
    gui_labels[0] = gui_control(GW("STATIC"), GW("&From"), 0, 201);
    gui_from = gui_control(GW("COMBOBOX"), GW(""), 0x00210303, 101);
    gui_labels[1] = gui_control(GW("STATIC"), GW("&To"), 0, 202);
    gui_to = gui_control(GW("COMBOBOX"), GW(""), 0x00210303, 102);
    gui_labels[2] = gui_control(GW("STATIC"), GW("&Input"), 0, 203);
    gui_input = gui_control(GW("EDIT"), GW(""), 0x00211044, 103);
    gui_button = gui_control(GW("BUTTON"), GW("&Translate now"), 0x10001, 105);
    gui_labels[3] = gui_control(GW("STATIC"), GW("&Output"), 0, 204);
    gui_output = gui_control(GW("EDIT"), GW(""), 0x00210844, 104);
    gui_status = gui_control(GW("STATIC"), GW("Loading model..."), 0, 106);
    if (!gui_input || !gui_output || !gui_from || !gui_to || !gui_button || !gui_status) ExitProcess(1);
    SendMessageW(gui_input, 0xc5, GEMMA_TOKENIZER_MAX_BYTES - 1, 0);
    SendMessageW(gui_output, 0xc5, sizeof(document_output) * 2 + 2, 0);
    gui_set_font(); gui_layout(); gui_controls(0);
    gui_signal = CreateSemaphoreA(0, 0, 2, 0); if (!gui_signal) ExitProcess(1);
    ShowWindow(gui_window, 5); SetFocus(gui_input);
    gui_thread = CreateThread(0, 0, gui_worker, 0, 0, 0); if (!gui_thread) ExitProcess(1);
    GuiMessage message; int received;
    while ((received = GetMessageW(&message, 0, 0, 0)) > 0) {
        if (!IsDialogMessageW(gui_window, &message)) { TranslateMessage(&message); DispatchMessageW(&message); }
    }
    if (!gui_exited) {
        __atomic_store_n(&gui_stop, 1, __ATOMIC_RELEASE); ReleaseSemaphore(gui_signal, 1, 0);
        WaitForSingleObject(gui_thread, 0xffffffffU);
    }
    gui_buffer_free(&gui_partial[0]); gui_buffer_free(&gui_partial[1]); gui_buffer_free(&gui_display);
    for (u32 i = 0; i < gui_current->count; ++i)
        if (gui_current->paragraphs[i].output) HeapFree(gui_heap, 0, gui_current->paragraphs[i].output);
    CloseHandle(gui_thread); CloseHandle(gui_signal); if (gui_font) DeleteObject(gui_font);
    ExitProcess(received < 0 ? 1 : gui_closing ? 0 : gui_exit_code);
}