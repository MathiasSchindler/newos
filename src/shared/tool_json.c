#include "runtime.h"
#include "tool_util.h"

static int tool_json_enabled = 0;
static unsigned long long tool_json_sequence = 0ULL;

void tool_json_set_enabled(int enabled) {
    tool_json_enabled = enabled != 0;
    if (tool_json_enabled) {
        tool_set_global_color_mode(TOOL_COLOR_NEVER);
    }
}

int tool_json_is_enabled(void) {
    return tool_json_enabled;
}

unsigned long long tool_json_next_seq(void) {
    tool_json_sequence += 1ULL;
    return tool_json_sequence;
}

static size_t json_escape(unsigned char *out, unsigned char ch) {
    static const char hex[] = "0123456789abcdef";
    out[0] = '\\';
    if (ch >= 32 || ch == '\n' || ch == '\r' || ch == '\t') {
        out[1] = ch == '\n' ? 'n' : ch == '\r' ? 'r' : ch == '\t' ? 't' : ch;
        return 2;
    }
    out[1] = 'u';
    out[2] = out[3] = '0';
    out[4] = hex[ch >> 4];
    out[5] = hex[ch & 15];
    return 6;
}

static int json_string(ToolOutputBuffer *out, const char *text, size_t length) {
    if (out->length > sizeof(out->buffer) - 2U && tool_output_buffer_flush(out)) return -1;
    out->buffer[out->length++] = '"';
    for (size_t i = 0; i < length; ++i) {
        /* Leave room for the longest escape and the closing quote. */
        if (out->length > sizeof(out->buffer) - 7U && tool_output_buffer_flush(out)) return -1;
        unsigned char ch = (unsigned char)text[i];
        if (ch >= 32U && ch != '"' && ch != '\\') out->buffer[out->length++] = (char)ch;
        else out->length += json_escape((unsigned char *)out->buffer + out->length, ch);
    }
    out->buffer[out->length++] = '"';
    return 0;
}

static int json_cstr(ToolOutputBuffer *out, const char *text) {
    return json_string(out, text, text ? rt_strlen(text) : 0);
}

int tool_json_write_string_n(int fd, const char *text, size_t length) {
    ToolOutputBuffer out;
    tool_output_buffer_init(&out, fd);
    if (json_string(&out, text, text ? length : 0)) return -1;
    return tool_output_buffer_flush(&out);
}

int tool_json_write_string(int fd, const char *text) {
    ToolOutputBuffer out;
    tool_output_buffer_init(&out, fd);
    if (json_cstr(&out, text)) return -1;
    return tool_output_buffer_flush(&out);
}

int tool_json_append_string(ToolByteBuffer *buffer, const char *text) {
    const char *p = text;
    if (tool_byte_buffer_append_char(buffer, '"') != 0) return -1;
    while (*p) {
        const char *start = p;
        unsigned char escape[6];
        while (*p && (unsigned char)*p >= 32 && *p != '"' && *p != '\\') p++;
        if (tool_byte_buffer_append(buffer, start, (size_t)(p - start)) != 0) return -1;
        if (!*p) break;
        size_t length = json_escape(escape, (unsigned char)*p++);
        if (tool_byte_buffer_append(buffer, escape, length) != 0) return -1;
    }
    return tool_byte_buffer_append_char(buffer, '"');
}

int tool_json_write_base64(int fd, const unsigned char *data, size_t length) {
    static const char alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    size_t index = 0U;
    ToolOutputBuffer out;
    tool_output_buffer_init(&out, fd);

    out.buffer[out.length++] = '"';
    while (index < length) {
        if (out.length > sizeof(out.buffer) - 5U && tool_output_buffer_flush(&out)) return -1;
        size_t remaining = length - index;
        unsigned int b0 = data[index++];
        unsigned int b1 = remaining > 1U ? data[index++] : 0U;
        unsigned int b2 = remaining > 2U ? data[index++] : 0U;

        out.buffer[out.length++] = alphabet[b0 >> 2U];
        out.buffer[out.length++] = alphabet[((b0 << 4U) | (b1 >> 4U)) & 63U];
        out.buffer[out.length++] = remaining > 1U ? alphabet[((b1 << 2U) | (b2 >> 6U)) & 63U] : '=';
        out.buffer[out.length++] = remaining > 2U ? alphabet[b2 & 63U] : '=';
    }
    out.buffer[out.length++] = '"';
    return tool_output_buffer_flush(&out);
}

int tool_json_begin_event(int fd, const char *tool_name, const char *stream_name, const char *event_name) {
    ToolOutputBuffer out;
    tool_output_buffer_init(&out, fd);
    if (!tool_name) tool_name = "tool";
    if (!stream_name) stream_name = fd == 2 ? "stderr" : "stdout";
    if (!event_name) event_name = "event";
    if (tool_output_buffer_write_cstr(&out, "{\"schema\":\"newos.tool.v1\",\"tool\":") ||
        json_cstr(&out, tool_name) ||
        tool_output_buffer_write_cstr(&out, ",\"stream\":") ||
        json_cstr(&out, stream_name) ||
        tool_output_buffer_write_cstr(&out, ",\"event\":") ||
        json_cstr(&out, event_name) ||
        tool_output_buffer_write_cstr(&out, ",\"seq\":") ||
        tool_output_buffer_write_uint(&out, tool_json_next_seq())) return -1;
    return tool_output_buffer_flush(&out);
}

int tool_json_end_event(int fd) {
    return rt_write_cstr(fd, "}\n");
}

static int json_field(ToolOutputBuffer *out, int fd, const char *name) {
    tool_output_buffer_init(out, fd);
    return tool_output_buffer_write_char(out, ',') || json_cstr(out, name) ||
           tool_output_buffer_write_char(out, ':');
}

int tool_json_field_string(int fd, const char *name, const char *value) {
    ToolOutputBuffer out;
    if (json_field(&out, fd, name) || json_cstr(&out, value)) return -1;
    return tool_output_buffer_flush(&out);
}

int tool_json_field_uint(int fd, const char *name, unsigned long long value) {
    ToolOutputBuffer out;
    if (json_field(&out, fd, name) || tool_output_buffer_write_uint(&out, value)) return -1;
    return tool_output_buffer_flush(&out);
}

int tool_json_field_bool(int fd, const char *name, int value) {
    ToolOutputBuffer out;
    if (json_field(&out, fd, name) || tool_output_buffer_write_cstr(&out, value ? "true" : "false")) return -1;
    return tool_output_buffer_flush(&out);
}

int tool_json_write_diagnostic(const char *tool_name, const char *level, const char *message, const char *detail) {
    if (tool_json_begin_event(2, tool_name, "stderr", "diagnostic") != 0) return -1;
    if (rt_write_cstr(2, ",\"level\":") != 0) return -1;
    if (tool_json_write_string(2, level != 0 ? level : "error") != 0) return -1;
    if (rt_write_cstr(2, ",\"message\":") != 0) return -1;
    if (tool_json_write_string(2, message != 0 ? message : "") != 0) return -1;
    if (rt_write_cstr(2, ",\"detail\":") != 0) return -1;
    if (detail != 0) {
        if (tool_json_write_string(2, detail) != 0) return -1;
    } else if (rt_write_cstr(2, "null") != 0) {
        return -1;
    }
    return tool_json_end_event(2);
}

int tool_json_write_usage(const char *tool_name, const char *usage_suffix) {
    if (tool_json_begin_event(2, tool_name, "stderr", "usage") != 0) return -1;
    if (rt_write_cstr(2, ",\"data\":{\"program\":") != 0) return -1;
    if (tool_json_write_string(2, tool_name != 0 ? tool_name : "tool") != 0) return -1;
    if (rt_write_cstr(2, ",\"usage_suffix\":") != 0) return -1;
    if (usage_suffix != 0) {
        if (tool_json_write_string(2, usage_suffix) != 0) return -1;
    } else if (rt_write_cstr(2, "null") != 0) {
        return -1;
    }
    if (rt_write_char(2, '}') != 0) return -1;
    return tool_json_end_event(2);
}
