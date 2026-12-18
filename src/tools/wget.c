#include "platform.h"
#include "io_loop.h"
#include "runtime.h"
#include "tool_util.h"
#include "tool_download.h"

#define WGET_SCHEME_HTTP  1
#define WGET_SCHEME_HTTPS 2
#define WGET_SCHEME_FILE  3
#define WGET_BUFFER_CAPACITY 4096
#define WGET_HEADER_CAPACITY 8192
#define WGET_URL_CAPACITY 2048
#define WGET_DEFAULT_TIMEOUT_MS 30000ULL

typedef struct {
    int scheme;
    unsigned int port;
    char host[256];
    char path[1024];
} WgetUrl;

typedef struct {
    const char *output_path;
    const char *if_none_match;
    char *response_etag;
    size_t response_etag_size;
    int *response_status;
    unsigned long long timeout_ms;
    int quiet;
    int show_headers;
    int output_to_stdout;
    size_t limit;
    const char *if_modified_since;
    ToolDownload *download;
    unsigned long long deadline;
} WgetOptions;

typedef ToolHttpConnection WgetConnection;

typedef struct {
    RtIoLoop loop;
    WgetConnection *connection;
    const WgetUrl *url;
    const WgetOptions *options;
    char *redirect_url;
    size_t redirect_size;
    int output_fd;
    int should_close_output;
    char output_path[512];
    /* The read completing the headers can also contain a full block of body data. */
    char header_buffer[WGET_HEADER_CAPACITY + WGET_BUFFER_CAPACITY + 1];
    size_t header_length;
    size_t content_length;
    size_t body_written;
    size_t chunk_remaining;
    size_t chunk_line_length;
    char chunk_line[WGET_HEADER_CAPACITY];
    int header_complete;
    int has_content_length;
    int chunked;
    int chunk_phase;
    int result;
    int done;
    unsigned long long last_activity_ns;
} WgetHttpState;

static int open_output_for_url(const WgetOptions *options, const WgetUrl *url, char *path_out, size_t path_out_size, int *fd_out);

#ifndef NEWOS_TOOL_LIBRARY
static void print_usage(const char *program_name) {
    tool_write_usage(program_name, "[-q] [-S] [-T TIMEOUT] [-O FILE] [--if-none-match ETAG] URL...");
}

#endif
static int wget_valid_etag(const char *etag) {
    size_t i, size;
    if (etag == 0) return 0;
    size = rt_strlen(etag);
    if (!((size >= 2U && etag[0] == '"' && etag[size - 1U] == '"') ||
          (size >= 4U && etag[0] == 'W' && etag[1] == '/' &&
           etag[2] == '"' && etag[size - 1U] == '"'))) return 0;
    for (i = 0U; i < size; ++i)
        if ((unsigned char)etag[i] < 32U || (unsigned char)etag[i] == 127U) return 0;
    return 1;
}


static size_t find_line_end(const char *text, size_t start) {
    size_t index = start;

    while (text[index] != '\0' && text[index] != '\n') {
        index += 1U;
    }
    return index;
}

static int parse_header_size_value(const char *text, size_t length, size_t *value_out) {
    size_t index = 0U;
    size_t value = 0U;
    int saw_digit = 0;

    while (index < length && (text[index] == ' ' || text[index] == '\t')) {
        index += 1U;
    }
    while (index < length && text[index] >= '0' && text[index] <= '9') {
        size_t digit = (size_t)(text[index] - '0');
        size_t next = value * 10U + digit;
        if (next < value) {
            return -1;
        }
        value = next;
        saw_digit = 1;
        index += 1U;
    }
    while (index < length && (text[index] == ' ' || text[index] == '\t')) {
        index += 1U;
    }
    if (!saw_digit || index != length) {
        return -1;
    }
    *value_out = value;
    return 0;
}

static int header_name_equals(const char *line, size_t name_length, const char *name) {
    return tool_name_equals_ignore_case_ascii_n(line, name_length, name);
}

static int is_safe_header_field_value_char(unsigned char ch) {
    return ch >= ' ' && ch != 0x7fU;
}

static int copy_header_value(const char *value, size_t value_length, char *out, size_t out_size) {
    size_t start = 0U;
    size_t end = value_length;
    size_t index;

    if (out == 0 || out_size == 0U) {
        return -1;
    }
    while (start < end && (value[start] == ' ' || value[start] == '\t')) {
        start += 1U;
    }
    while (end > start && (value[end - 1U] == ' ' || value[end - 1U] == '\t')) {
        end -= 1U;
    }
    if (end == start || end - start >= out_size) {
        return -1;
    }
    for (index = start; index < end; ++index) {
        if (!is_safe_header_field_value_char((unsigned char)value[index])) {
            return -1;
        }
        out[index - start] = value[index];
    }
    out[end - start] = '\0';
    return 0;
}


static void derive_output_name(const char *path, char *buffer, size_t buffer_size) {
    size_t length = 0;
    size_t segment_start = 0;
    size_t index = 0;
    size_t out_index = 0;

    if (path == 0 || buffer_size == 0U) {
        return;
    }

    while (path[length] != '\0' && path[length] != '?' && path[length] != '#') {
        length += 1U;
    }

    if (length == 0U) {
        rt_copy_string(buffer, buffer_size, "index.html");
        return;
    }

    for (index = 0; index < length; ++index) {
        if (path[index] == '/') {
            segment_start = index + 1U;
        }
    }

    if (segment_start >= length) {
        rt_copy_string(buffer, buffer_size, "index.html");
        return;
    }

    while (segment_start + out_index < length && out_index + 1U < buffer_size) {
        buffer[out_index] = path[segment_start + out_index];
        out_index += 1U;
    }
    buffer[out_index] = '\0';

    if (buffer[0] == '\0') {
        rt_copy_string(buffer, buffer_size, "index.html");
    }
}

static int parse_http_url(const char *text, unsigned int default_port, int scheme, WgetUrl *url_out) {
    size_t index = 0;
    size_t host_start = 0;
    size_t host_length = 0;
    unsigned long long parsed_port = default_port;
    int saw_port_digit = 0;

    rt_memset(url_out, 0, sizeof(*url_out));
    url_out->scheme = scheme;
    url_out->port = default_port;

    if (text[0] == '[') {
        host_start = 1U;
        while (text[index] != '\0' && text[index] != ']') {
            index += 1U;
        }
        if (text[index] != ']') {
            return -1;
        }
        host_length = index - host_start;
        index += 1U;
    } else {
        host_start = 0U;
        while (text[index] != '\0' && text[index] != '/' && text[index] != ':' &&
               text[index] != '?' && text[index] != '#') {
            index += 1U;
        }
        host_length = index;
    }

    if (host_length == 0U || host_length + 1U > sizeof(url_out->host)) {
        return -1;
    }

    memcpy(url_out->host, text + host_start, host_length);
    url_out->host[host_length] = '\0';

    if (text[index] == ':') {
        parsed_port = 0ULL;
        index += 1U;
        while (text[index] >= '0' && text[index] <= '9') {
            saw_port_digit = 1;
            parsed_port = (parsed_port * 10ULL) + (unsigned long long)(text[index] - '0');
            index += 1U;
        }
        if (!saw_port_digit || parsed_port == 0ULL || parsed_port > 65535ULL) {
            return -1;
        }
    }

    url_out->port = (unsigned int)parsed_port;

    if (text[index] == '\0') {
        rt_copy_string(url_out->path, sizeof(url_out->path), "/");
        return 0;
    }

    if (text[index] == '?' || text[index] == '#') {
        rt_copy_string(url_out->path, sizeof(url_out->path), "/");
        return 0;
    }

    rt_copy_string(url_out->path, sizeof(url_out->path), text + index);
    return 0;
}

static int parse_url(const char *text, WgetUrl *url_out) {
    if (text == 0 || url_out == 0) {
        return -1;
    }

    if (tool_starts_with(text, "http://")) {
        return parse_http_url(text + 7, 80U, WGET_SCHEME_HTTP, url_out);
    }
    if (tool_starts_with(text, "https://")) {
        return parse_http_url(text + 8, 443U, WGET_SCHEME_HTTPS, url_out);
    }
    if (tool_starts_with(text, "file://")) {
        const char *path = text + 7;

        if (tool_starts_with(path, "localhost/")) {
            path += 9;
        }
        rt_memset(url_out, 0, sizeof(*url_out));
        url_out->scheme = WGET_SCHEME_FILE;
        rt_copy_string(url_out->path, sizeof(url_out->path), path);
        return url_out->path[0] == '\0' ? -1 : 0;
    }

    return -1;
}

static void write_info_line(const char *left, const char *right) {
    rt_write_cstr(2, "wget: ");
    if (left != 0) {
        rt_write_cstr(2, left);
    }
    if (right != 0) {
        rt_write_cstr(2, right);
    }
    rt_write_char(2, '\n');
}

static int stream_fd_to_output(int input_fd, int output_fd) {
    char buffer[WGET_BUFFER_CAPACITY];
    long bytes_read;

    while ((bytes_read = platform_read(input_fd, buffer, sizeof(buffer))) > 0) {
        if (rt_write_all(output_fd, buffer, (size_t)bytes_read) != 0) {
            return -1;
        }
    }

    return bytes_read < 0 ? -1 : 0;
}

static int looks_like_absolute_uri(const char *text) {
    size_t index = 0U;

    if (text == 0 || text[0] == '\0' ||
        !((text[0] >= 'A' && text[0] <= 'Z') || (text[0] >= 'a' && text[0] <= 'z'))) {
        return 0;
    }

    for (index = 1U; text[index] != '\0'; ++index) {
        unsigned char ch = (unsigned char)text[index];

        if (ch == ':') {
            return 1;
        }
        if (!((ch >= 'A' && ch <= 'Z') ||
              (ch >= 'a' && ch <= 'z') ||
              (ch >= '0' && ch <= '9') ||
              ch == '+' || ch == '-' || ch == '.')) {
            return 0;
        }
    }

    return 0;
}

static int is_safe_redirect_location(const char *text) {
    size_t index;

    if (text == 0 || text[0] == '\0') {
        return 0;
    }
    for (index = 0U; text[index] != '\0'; ++index) {
        unsigned char ch = (unsigned char)text[index];
        if (ch <= ' ' || ch == 0x7fU) {
            return 0;
        }
    }
    return 1;
}

static int compose_redirect_url(const WgetUrl *base, const char *location, char *buffer, size_t buffer_size) {
    size_t length = 0;
    char port_text[16];
    char base_dir[1024];
    size_t index = 0;

    if (location == 0 || buffer == 0 || buffer_size == 0U || location[0] == '\0') {
        return -1;
    }

    if (!is_safe_redirect_location(location)) {
        return -1;
    }

    if (tool_starts_with(location, "file://")) {
        return -1;
    }

    if (tool_starts_with(location, "http://") || tool_starts_with(location, "https://")) {
        if (rt_strlen(location) + 1U > buffer_size) {
            return -1;
        }
        rt_copy_string(buffer, buffer_size, location);
        return 0;
    }
    if (looks_like_absolute_uri(location)) {
        return -1;
    }

    if (base == 0 || (base->scheme != WGET_SCHEME_HTTP && base->scheme != WGET_SCHEME_HTTPS)) {
        return -1;
    }

    length = tool_buffer_append_cstr(buffer, buffer_size, length, base->scheme == WGET_SCHEME_HTTPS ? "https://" : "http://");
    length = tool_buffer_append_cstr(buffer, buffer_size, length, base->host);
    if ((base->scheme == WGET_SCHEME_HTTP && base->port != 80U) ||
        (base->scheme == WGET_SCHEME_HTTPS && base->port != 443U)) {
        rt_unsigned_to_string(base->port, port_text, sizeof(port_text));
        length = tool_buffer_append_char(buffer, buffer_size, length, ':');
        length = tool_buffer_append_cstr(buffer, buffer_size, length, port_text);
    }

    if (location[0] == '/') {
        length = tool_buffer_append_cstr(buffer, buffer_size, length, location);
        return rt_strlen(buffer) == length ? 0 : -1;
    }

    rt_copy_string(base_dir, sizeof(base_dir), base->path);
    while (base_dir[index] != '\0' && base_dir[index] != '?' && base_dir[index] != '#') {
        index += 1U;
    }
    base_dir[index] = '\0';

    while (index > 1U && base_dir[index - 1U] != '/') {
        base_dir[index - 1U] = '\0';
        index -= 1U;
    }
    if (base_dir[0] == '\0') {
        rt_copy_string(base_dir, sizeof(base_dir), "/");
    }

    length = tool_buffer_append_cstr(buffer, buffer_size, length, base_dir);
    if (base_dir[rt_strlen(base_dir) - 1U] != '/') {
        length = tool_buffer_append_char(buffer, buffer_size, length, '/');
    }
    length = tool_buffer_append_cstr(buffer, buffer_size, length, location);
    return rt_strlen(buffer) == length ? 0 : -1;
}

static int parse_http_headers(
    const char *headers,
    int *status_code_out,
    char *location_out,
    size_t location_size,
    size_t *content_length_out,
    int *has_content_length_out,
    int *chunked_out
) {
    size_t line_start = 0;
    int line_index = 0;

    if (status_code_out == 0 || location_out == 0 || content_length_out == 0 || has_content_length_out == 0 || chunked_out == 0) {
        return -1;
    }

    location_out[0] = '\0';
    *content_length_out = 0U;
    *has_content_length_out = 0;
    *chunked_out = 0;
    *status_code_out = tool_parse_http_status(headers);
    if (*status_code_out < 0) {
        return -1;
    }

    while (headers[line_start] != '\0') {
        size_t line_end = find_line_end(headers, line_start);
        size_t length = (line_end > line_start) ? (line_end - line_start) : 0U;

        if (length > 0U && headers[line_end - 1U] == '\r') {
            length -= 1U;
        }

        if (line_index > 0 && length > 0U) {
            size_t colon_index = 0;

            while (colon_index < length && headers[line_start + colon_index] != ':') {
                colon_index += 1U;
            }

            if (colon_index < length) {
                size_t name_end = colon_index;
                const char *value = headers + line_start + colon_index + 1U;
                size_t value_length = length - colon_index - 1U;

                while (name_end > 0U && (headers[line_start + name_end - 1U] == ' ' || headers[line_start + name_end - 1U] == '\t')) {
                    name_end -= 1U;
                }
                if (header_name_equals(headers + line_start, name_end, "Location")) {
                    if (copy_header_value(value, value_length, location_out, location_size) != 0) {
                        return -1;
                    }
                } else if (header_name_equals(headers + line_start, name_end, "Content-Length")) {
                    size_t parsed_length = 0U;
                    if (parse_header_size_value(value, value_length, &parsed_length) != 0) {
                        return -1;
                    }
                    if (*has_content_length_out && *content_length_out != parsed_length) {
                        return -1;
                    }
                    *content_length_out = parsed_length;
                    *has_content_length_out = 1;
                } else if (header_name_equals(headers + line_start, name_end, "Transfer-Encoding")) {
                    size_t start = 0U;
                    while (start < value_length && (value[start] == ' ' || value[start] == '\t')) ++start;
                    while (value_length > start && (value[value_length - 1U] == ' ' || value[value_length - 1U] == '\t')) --value_length;
                    if (*chunked_out || !tool_name_equals_ignore_case_ascii_n(value + start, value_length - start, "chunked")) return -1;
                    *chunked_out = 1;
                }
            }
        }

        if (headers[line_end] == '\0') {
            break;
        }
        line_start = line_end + 1U;
        line_index += 1;
    }

    return *chunked_out && *has_content_length_out ? -1 : 0;
}

static int wget_etag_header(const char *headers, char *etag, size_t capacity) {
    const char *line = headers;
    etag[0] = '\0';
    while (*line) {
        const char *end = line;
        const char *value;
        size_t size, i;
        while (*end && *end != '\n') ++end;
        if ((size_t)(end - line) >= 5U &&
            tool_name_equals_ignore_case_ascii_n(line, 4U, "ETag") && line[4] == ':') {
            value = line + 5;
            while (*value == ' ' || *value == '\t') ++value;
            size = (size_t)(end - value);
            while (size && (value[size - 1U] == '\r' || value[size - 1U] == ' ')) --size;
            if (size < 2U || size >= capacity ||
                !((value[0] == '"' && value[size - 1U] == '"') ||
                  (size >= 4U && value[0] == 'W' && value[1] == '/' &&
                   value[2] == '"' && value[size - 1U] == '"'))) return -1;
            for (i = 0U; i < size; ++i)
                if ((unsigned char)value[i] < 32U || (unsigned char)value[i] == 127U) return -1;
            if (etag[0] && (rt_strlen(etag) != size || memcmp(etag, value, size) != 0)) return -1;
            memcpy(etag, value, size);
            etag[size] = '\0';
        }
        line = *end ? end + 1 : end;
    }
    return 0;
}

int wget_probe_etag(const char *source, const char *conditional, char *etag, size_t etag_size) {
    char current[WGET_URL_CAPACITY], headers[WGET_HEADER_CAPACITY], redirect[WGET_URL_CAPACITY];
    int redirects;
    if (source == 0 || etag == 0 || etag_size == 0U || rt_strlen(source) >= sizeof(current)) return -1;
    etag[0] = '\0';
    if (conditional != 0 && conditional[0] != '\0' && !wget_valid_etag(conditional)) return -1;
    rt_copy_string(current, sizeof(current), source);
    for (redirects = 0; redirects < 5; ++redirects) {
        WgetUrl url;
        WgetConnection connection;
        char request[4096];
        size_t request_length = 0U, length = 0U, end = 0U, ignored_length = 0U;
        int ignored_has_length = 0, ignored_chunked = 0, status, result = -1;
        etag[0] = '\0';
        if (parse_url(current, &url) != 0 || url.scheme != WGET_SCHEME_HTTPS ||
            tool_http_connection_connect(&connection, url.host, url.port, 1) != 0) return -1;
        request_length = tool_buffer_append_cstr(request, sizeof(request), request_length, "HEAD ");
        request_length = tool_buffer_append_cstr(request, sizeof(request), request_length, url.path);
        request_length = tool_buffer_append_cstr(request, sizeof(request), request_length, " HTTP/1.1\r\nHost: ");
        request_length = tool_buffer_append_cstr(request, sizeof(request), request_length, url.host);
        if (url.port != 443U) {
            char port[16];
            rt_unsigned_to_string(url.port, port, sizeof(port));
            request_length = tool_buffer_append_char(request, sizeof(request), request_length, ':');
            request_length = tool_buffer_append_cstr(request, sizeof(request), request_length, port);
        }
        request_length = tool_buffer_append_cstr(request, sizeof(request), request_length,
            "\r\nUser-Agent: newos-wget/0.1\r\nAccept: */*\r\nConnection: close\r\n");
        if (conditional && conditional[0]) {
            request_length = tool_buffer_append_cstr(request, sizeof(request), request_length, "If-None-Match: ");
            request_length = tool_buffer_append_cstr(request, sizeof(request), request_length, conditional);
            request_length = tool_buffer_append_cstr(request, sizeof(request), request_length, "\r\n");
        }
        request_length = tool_buffer_append_cstr(request, sizeof(request), request_length, "\r\n");
        if (request_length >= sizeof(request) - 1U ||
            tool_http_connection_write_all(&connection, request, request_length) != 0) {
            tool_http_connection_close(&connection);
            return -1;
        }
        while (length + 1U < sizeof(headers)) {
            long received = tool_http_connection_read(&connection, headers + length, sizeof(headers) - length - 1U);
            if (received <= 0) break;
            length += (size_t)received;
            headers[length] = '\0';
            if (tool_find_http_header_end(headers, length, &end) == 0) {
                headers[end] = '\0';
                if (parse_http_headers(headers, &status, redirect, sizeof(redirect),
                                       &ignored_length, &ignored_has_length, &ignored_chunked) == 0 &&
                    wget_etag_header(headers, etag, etag_size) == 0) result = status;
                break;
            }
        }
        tool_http_connection_close(&connection);
        if (result >= 300 && result < 400 && result != 304 && redirect[0]) {
            if (compose_redirect_url(&url, redirect, current, sizeof(current)) != 0) return -1;
            continue;
        }
        return result;
    }
    return -1;
}

static int write_body_bytes(int output_fd, const char *data, size_t size, int has_content_length, size_t content_length, size_t *body_written) {
    size_t write_size = size;

    if (has_content_length) {
        size_t remaining;
        if (*body_written >= content_length) {
            return 0;
        }
        remaining = content_length - *body_written;
        if (write_size > remaining) {
            write_size = remaining;
        }
    }
    if (write_size > (size_t)-1 - *body_written) return -1;
    if (write_size > 0U && rt_write_all(output_fd, data, write_size) != 0) {
        return -1;
    }
    *body_written += write_size;
    return 0;
}

static int wget_chunk_line(WgetHttpState *state) {
    size_t i, value = 0U;
    if (state->chunk_line_length < 2U ||
        state->chunk_line[state->chunk_line_length - 2U] != '\r') return -1;
    if (state->chunk_phase == 4) {
        if (state->chunk_line_length == 2U) state->chunk_phase = 5;
        else {
            for (i = 0U; i + 2U < state->chunk_line_length; ++i) {
                if (state->chunk_line[i] < ' ' || state->chunk_line[i] == 0x7f) return -1;
            }
        }
        return 0;
    }
    for (i = 0U; i + 2U < state->chunk_line_length; ++i) {
        unsigned char ch = (unsigned char)state->chunk_line[i];
        unsigned int digit;
        if (ch == ';') break;
        if (ch >= '0' && ch <= '9') digit = ch - '0';
        else if (ch >= 'a' && ch <= 'f') digit = ch - 'a' + 10U;
        else if (ch >= 'A' && ch <= 'F') digit = ch - 'A' + 10U;
        else return -1;
        if (value > ((size_t)-1 - digit) / 16U) return -1;
        value = value * 16U + digit;
    }
    if (i == 0U) return -1;
    for (; i + 2U < state->chunk_line_length; ++i) {
        if (state->chunk_line[i] < ' ' || state->chunk_line[i] == 0x7f) return -1;
    }
    state->chunk_remaining = value;
    state->chunk_phase = value == 0U ? 4 : 1;
    return 0;
}

static int wget_chunk_consume(WgetHttpState *state, const char *buffer, size_t size) {
    size_t offset = 0U;
    while (offset < size) {
        if (state->chunk_phase == 5) return -1;
        if (state->chunk_phase == 1) {
            size_t count = size - offset;
            if (count > state->chunk_remaining) count = state->chunk_remaining;
            if (state->options->limit && count > state->options->limit - state->body_written) return -1;
            if (write_body_bytes(state->output_fd, buffer + offset, count, 0, 0, &state->body_written) != 0) return -1;
            state->chunk_remaining -= count;
            offset += count;
            if (state->chunk_remaining == 0U) state->chunk_phase = 2;
        } else if (state->chunk_phase == 2) {
            if (buffer[offset++] != '\r') return -1;
            state->chunk_phase = 3;
        } else if (state->chunk_phase == 3) {
            if (buffer[offset++] != '\n') return -1;
            state->chunk_phase = 0;
        } else {
            char ch = buffer[offset++];
            if (state->chunk_line_length >= sizeof(state->chunk_line)) return -1;
            state->chunk_line[state->chunk_line_length++] = ch;
            if (ch == '\n') {
                if (wget_chunk_line(state) != 0) return -1;
                state->chunk_line_length = 0U;
            }
        }
    }
    return state->chunk_phase == 5 ? 2 : 0;
}

static void wget_http_finish(WgetHttpState *state, int result) {
    if (state->done) return;
    state->done = 1;
    state->result = result;
    (void)rt_io_loop_remove(&state->loop, tool_http_connection_fd(state->connection));
    rt_io_loop_stop(&state->loop);
}

static int response_field(const char *headers, const char *name, char *out, size_t capacity) {
    size_t length = rt_strlen(name);
    out[0] = 0;
    while (*headers) {
        size_t end = 0;
        while (headers[end] && headers[end] != '\n') ++end;
        if (end > length && headers[length] == ':' &&
            tool_name_equals_ignore_case_ascii_n(headers, length, name)) {
            size_t begin = length + 1;
            if (headers[end - 1] == '\r') --end;
            while (begin < end && headers[begin] == ' ') ++begin;
            if (end - begin >= capacity) return -1;
            for (size_t i = begin; i < end; ++i)
                if (!is_safe_header_field_value_char((unsigned char)headers[i])) return -1;
            memcpy(out, headers + begin, end - begin);
            out[end - begin] = 0;
            break;
        }
        headers += end + (headers[end] == '\n');
    }
    return 0;
}

static int wget_http_consume(WgetHttpState *state, const char *buffer, size_t size) {
    if (!state->header_complete) {
        size_t body_offset = 0U;
        int status_code = 0;

        if (state->header_length + size >= sizeof(state->header_buffer)) return -1;
        memcpy(state->header_buffer + state->header_length, buffer, size);
        state->header_length += size;
        state->header_buffer[state->header_length] = '\0';
        int incomplete = tool_find_http_header_end(state->header_buffer, state->header_length, &body_offset);
        if ((incomplete && state->header_length >= WGET_HEADER_CAPACITY) || body_offset > WGET_HEADER_CAPACITY) {
            tool_write_error("wget", "response headers too large: ", state->url->host);
            return -1;
        }
        if (incomplete) return 0;

        state->header_complete = 1;
        {
            char saved_char = state->header_buffer[body_offset];
            state->header_buffer[body_offset] = '\0';
            if (state->options->show_headers && rt_write_all(2, state->header_buffer, body_offset) != 0) return -1;
            if (parse_http_headers(state->header_buffer, &status_code, state->redirect_url, state->redirect_size,
                                   &state->content_length, &state->has_content_length, &state->chunked) != 0) return -1;
            if (state->options->response_etag != 0 &&
                wget_etag_header(state->header_buffer, state->options->response_etag,
                                 state->options->response_etag_size) != 0) return -1;
            ToolDownload *reply = state->options->download;
            if (reply && (response_field(state->header_buffer, "Last-Modified", reply->modified, sizeof(reply->modified)) ||
                          response_field(state->header_buffer, "Retry-After", reply->retry_after, sizeof(reply->retry_after)))) return -1;
            state->header_buffer[body_offset] = saved_char;
        }

        if (status_code >= 300 && status_code < 400 && state->redirect_url[0] != '\0') return 1;
        if (state->options->response_status != 0) *state->options->response_status = status_code;
        if (status_code == 304 && (state->options->if_none_match || state->options->if_modified_since)) return 2;
        if (state->options->download && status_code != 200) return -1;
        if (state->options->limit && state->has_content_length && state->content_length > state->options->limit) return -1;
        if (status_code < 200 || status_code >= 300) return -1;
        if (open_output_for_url(state->options, state->url, state->output_path, sizeof(state->output_path), &state->output_fd) != 0) return -1;
        state->should_close_output = state->output_fd > 1;
        if (!state->options->quiet && !state->options->output_to_stdout) write_info_line("saving to ", state->output_path);
        buffer = state->header_buffer + body_offset;
        size = state->header_length - body_offset;
    }
    if (state->chunked) return wget_chunk_consume(state, buffer, size);
    if (state->options->limit && size > state->options->limit - state->body_written) return -1;
    if (write_body_bytes(state->output_fd, buffer, size, state->has_content_length,
                         state->content_length, &state->body_written) != 0) {
        return -1;
    }

    return state->has_content_length && state->body_written >= state->content_length ? 2 : 0;
}

static int wget_http_eof_result(const WgetHttpState *state) {
    if (!state->header_complete) return -1;
    if (state->chunked && state->chunk_phase != 5) return -1;
    if (state->has_content_length && state->body_written < state->content_length) return -1;
    return 0;
}

static void wget_http_ready(int fd, unsigned int events, void *arg) {
    WgetHttpState *state = (WgetHttpState *)arg;
    char buffer[WGET_BUFFER_CAPACITY];
    long bytes_read;
    int consume_result;

    (void)fd;
    if (state->done || (events & (RT_IO_READ | RT_IO_ERROR)) == 0U) return;
    bytes_read = tool_http_connection_read(state->connection, buffer, sizeof(buffer));
    if (bytes_read <= 0) {
        wget_http_finish(state, wget_http_eof_result(state));
        return;
    }
    state->last_activity_ns = platform_get_monotonic_time_ns();
    consume_result = wget_http_consume(state, buffer, (size_t)bytes_read);
    if (consume_result != 0) wget_http_finish(state, consume_result == 2 ? 0 : consume_result);
}

static void wget_http_timeout(void *arg) {
    WgetHttpState *state = (WgetHttpState *)arg;
    unsigned long long now;
    unsigned long long elapsed_ms;
    unsigned long long remaining_ms;

    if (state->done || state->options->timeout_ms == 0ULL) return;
    now = platform_get_monotonic_time_ns();
    elapsed_ms = now >= state->last_activity_ns ? (now - state->last_activity_ns) / 1000000ULL : 0ULL;
    if (elapsed_ms >= state->options->timeout_ms) {
        wget_http_finish(state, -1);
        return;
    }
    remaining_ms = state->options->timeout_ms - elapsed_ms;
    if (rt_io_loop_timer(&state->loop, remaining_ms, wget_http_timeout, state) != 0) wget_http_finish(state, -1);
}

static int fetch_http_body(
    const WgetUrl *url,
    const WgetOptions *options,
    char *redirect_url,
    size_t redirect_size
) {
    WgetConnection connection;
    int output_fd = -1;
    int should_close_output = 0;
    char output_path[512];
    char request[4096];
    size_t request_length = 0;
    char buffer[WGET_BUFFER_CAPACITY];
    long bytes_read = 0;
    WgetHttpState state;
    int consume_result = 0;

    if (tool_http_connection_connect_timeout(&connection, url->host, url->port, url->scheme == WGET_SCHEME_HTTPS,
                                             options->download ? (unsigned int)options->timeout_ms : 30000U) != 0) {
        return -1;
    }
    if (options->download && rt_strcmp(platform_tls_peer_verification_status(), "trusted") != 0) {
        tool_write_error("wget", "unverified peer: ", url->host);
        tool_http_connection_close(&connection);
        return -1;
    }

    request_length = tool_buffer_append_cstr(request, sizeof(request), request_length, "GET ");
    request_length = tool_buffer_append_cstr(request, sizeof(request), request_length, url->path[0] != '\0' ? url->path : "/");
    request_length = tool_buffer_append_cstr(request, sizeof(request), request_length, url->scheme == WGET_SCHEME_HTTPS ? " HTTP/1.1\r\nHost: " : " HTTP/1.0\r\nHost: ");
    request_length = tool_buffer_append_cstr(request, sizeof(request), request_length, url->host);
    if (url->port != tool_http_default_port(url->scheme == WGET_SCHEME_HTTPS)) {
        char port_text[16];
        rt_unsigned_to_string(url->port, port_text, sizeof(port_text));
        request_length = tool_buffer_append_char(request, sizeof(request), request_length, ':');
        request_length = tool_buffer_append_cstr(request, sizeof(request), request_length, port_text);
    }
    request_length = tool_buffer_append_cstr(request, sizeof(request), request_length, "\r\nUser-Agent: newos-wget/0.1\r\nAccept: */*\r\nConnection: close\r\n");
    if (options->if_none_match != 0) {
        if (!wget_valid_etag(options->if_none_match)) {
            tool_http_connection_close(&connection);
            return -1;
        }
        request_length = tool_buffer_append_cstr(request, sizeof(request), request_length, "If-None-Match: ");
        request_length = tool_buffer_append_cstr(request, sizeof(request), request_length, options->if_none_match);
        request_length = tool_buffer_append_cstr(request, sizeof(request), request_length, "\r\n");
    }
    if (options->if_modified_since) {
        request_length = tool_buffer_append_cstr(request, sizeof(request), request_length, "If-Modified-Since: ");
        request_length = tool_buffer_append_cstr(request, sizeof(request), request_length, options->if_modified_since);
        request_length = tool_buffer_append_cstr(request, sizeof(request), request_length, "\r\n");
    }
    request_length = tool_buffer_append_cstr(request, sizeof(request), request_length, "\r\n");

    if (request_length >= sizeof(request) - 1U ||
        tool_http_connection_write_all(&connection, request, request_length) != 0) {
        tool_write_error("wget", "cannot send request: ", url->host);
        tool_http_connection_close(&connection);
        return -1;
    }

    rt_memset(&state, 0, sizeof(state));
    state.connection = &connection;
    state.url = url;
    state.options = options;
    state.redirect_url = redirect_url;
    state.redirect_size = redirect_size;
    state.output_fd = -1;
    state.result = -1;

    if (!connection.use_tls) {
        state.last_activity_ns = platform_get_monotonic_time_ns();
        if (rt_io_loop_init(&state.loop) != 0 ||
            rt_io_loop_add(&state.loop, tool_http_connection_fd(&connection), RT_IO_READ | RT_IO_ERROR, wget_http_ready, &state) != 0 ||
            (options->timeout_ms != 0ULL && rt_io_loop_timer(&state.loop, options->timeout_ms, wget_http_timeout, &state) != 0) ||
            rt_io_loop_run(&state.loop) != 0) {
            state.result = -1;
        }
        rt_io_loop_destroy(&state.loop);
    } else {
        for (;;) {
            if (options->download && platform_get_monotonic_time_ns() >= options->deadline) {
                tool_write_error("wget","transfer deadline exceeded: ",url->host);
                state.done = 1;
                break;
            }
            bytes_read = tool_http_connection_read(&connection, buffer, sizeof(buffer));
            if (options->download && bytes_read < 0) {
                state.done = 1;
                break;
            }
            if (bytes_read < 0 && state.header_complete) bytes_read = 0;
            if (bytes_read <= 0) break;
            consume_result = wget_http_consume(&state, buffer, (size_t)bytes_read);
            if (consume_result != 0) {
                state.result = consume_result == 2 ? 0 : consume_result;
                state.done = 1;
                break;
            }
        }
        if (!state.done) state.result = wget_http_eof_result(&state);
    }

    if (state.result < 0 && !state.header_complete) {
        rt_write_cstr(2, "wget: incomplete HTTP headers, bytes received: ");
        rt_write_uint(2, state.header_length);
        rt_write_char(2, '\n');
    }
    tool_http_connection_close(&connection);
    output_fd = state.output_fd;
    should_close_output = state.should_close_output;
    rt_copy_string(output_path, sizeof(output_path), state.output_path);
    if (should_close_output && platform_close(output_fd) != 0) return -1;
    return state.result;
}

static int copy_file_url(const WgetUrl *url, int output_fd) {
    int input_fd = -1;
    int should_close = 0;
    int result;

    if (tool_open_input(url->path, &input_fd, &should_close) != 0) {
        return -1;
    }
    result = stream_fd_to_output(input_fd, output_fd);
    tool_close_input(input_fd, should_close);
    return result;
}

static int open_output_for_url(const WgetOptions *options, const WgetUrl *url, char *path_out, size_t path_out_size, int *fd_out) {
    char default_name[256];

    if (options->output_to_stdout) {
        *fd_out = 1;
        path_out[0] = '\0';
        return 0;
    }

    if (options->output_path != 0) {
        rt_copy_string(path_out, path_out_size, options->output_path);
    } else {
        derive_output_name(url->path, default_name, sizeof(default_name));
        rt_copy_string(path_out, path_out_size, default_name);
    }

    if (url->scheme == WGET_SCHEME_FILE && tool_paths_equal(url->path, path_out)) {
        tool_write_error("wget", "refusing to overwrite input file ", path_out);
        return -1;
    }

    *fd_out = platform_open_write(path_out, 0644U);
    return *fd_out < 0 ? -1 : 0;
}

static int fetch_one_url(const char *source_url, const WgetOptions *options) {
    char current_url[WGET_URL_CAPACITY];
    char redirect_url[WGET_URL_CAPACITY];
    int redirects = 0;

    if (rt_strlen(source_url) >= sizeof(current_url) ||
        (options->response_etag != 0 && options->response_etag_size == 0U)) return 1;
    rt_copy_string(current_url, sizeof(current_url), source_url);

    while (redirects < 5) {
        WgetUrl url;
        char output_path[512];
        int output_fd = -1;
        int result;
        if (options->response_etag != 0) options->response_etag[0] = '\0';
        if (options->response_status != 0) *options->response_status = 0;

        if (parse_url(current_url, &url) != 0 ||
            (options->download && (url.scheme != WGET_SCHEME_HTTPS || !is_safe_redirect_location(current_url)))) {
            tool_write_error("wget", "unsupported URL ", current_url);
            return 1;
        }
        if (options->if_none_match != 0 && url.scheme == WGET_SCHEME_FILE) {
            tool_write_error("wget", "conditional request requires HTTP: ", current_url);
            return 1;
        }

        if (url.scheme == WGET_SCHEME_FILE &&
            open_output_for_url(options, &url, output_path, sizeof(output_path), &output_fd) != 0) {
            tool_write_error("wget", "cannot open output for ", current_url);
            return 1;
        }

        if (url.scheme == WGET_SCHEME_FILE && !options->quiet && !options->output_to_stdout) {
            write_info_line("saving to ", output_path);
        }

        redirect_url[0] = '\0';
        if (url.scheme == WGET_SCHEME_FILE) {
            result = copy_file_url(&url, output_fd);
        } else {
            result = fetch_http_body(&url, options, redirect_url, sizeof(redirect_url));
        }

        if (url.scheme == WGET_SCHEME_FILE && output_fd > 1) {
            (void)platform_close(output_fd);
        }

        if (result == 0) {
            return 0;
        }

        if (result == 1) {
            if (compose_redirect_url(&url, redirect_url, current_url, sizeof(current_url)) != 0) {
                tool_write_error("wget", "cannot follow redirect for ", source_url);
                return 1;
            }
            if (!options->quiet) {
                write_info_line("redirecting to ", current_url);
            }
            redirects += 1;
            continue;
        }

        if (url.scheme == WGET_SCHEME_HTTP || url.scheme == WGET_SCHEME_HTTPS) {
            tool_write_error("wget", "request failed for ", current_url);
            if (url.scheme == WGET_SCHEME_HTTPS) {
                const char *tls_error = platform_tls_last_error();
                if (tls_error != 0 && rt_strcmp(tls_error, "none") != 0) {
                    tool_write_error("wget", "tls: ", tls_error);
                }
                if (tls_error != 0 && rt_strcmp(tls_error, "certificate verification failed") == 0) {
                    const char *peer_status = platform_tls_peer_verification_status();
                    if (peer_status != 0 && peer_status[0] != '\0') {
                        tool_write_error("wget", "tls peer: ", peer_status);
                    }
                }
            }
        } else {
            tool_write_error("wget", "cannot read ", url.path);
        }
        return 1;
    }

    tool_write_error("wget", "too many redirects for ", source_url);
    return 1;
}

int tool_download_https(const char *url, const char *path, size_t limit, unsigned int deadline_seconds,
                        const ToolDownload *previous, ToolDownload *response) {
    WgetOptions options = {0};
    if (!response || response == previous || !limit || !deadline_seconds || !path || rt_strlen(path) >= 512U || !url) return -1;
    rt_memset(response, 0, sizeof(*response));
    options.output_path = path;
    options.quiet = 1;
    options.timeout_ms = 20000;
    options.deadline = platform_get_monotonic_time_ns() + deadline_seconds * 1000000000ULL;
    options.limit = limit;
    options.download = response;
    options.response_status = &response->status;
    options.response_etag = response->etag;
    options.response_etag_size = sizeof(response->etag);
    if (previous && previous->etag[0]) options.if_none_match = previous->etag;
    if (previous && previous->modified[0]) {
        for (const char *p = previous->modified; *p; ++p)
            if ((unsigned char)*p < 32 || (unsigned char)*p > 126) return -1;
        options.if_modified_since = previous->modified;
    }
    return fetch_one_url(url, &options) == 0 ? 0 : -1;
}

#ifndef NEWOS_TOOL_LIBRARY
int main(int argc, char **argv) {
    ToolOptState options_state;
    WgetOptions options;
    int parse_result;
    int exit_code = 0;
    int index;

    rt_memset(&options, 0, sizeof(options));
    options.timeout_ms = WGET_DEFAULT_TIMEOUT_MS;
    tool_opt_init(&options_state, argc, argv, argv[0], "[-q] [-S] [-T TIMEOUT] [-O FILE] [--if-none-match ETAG] URL...");

    while ((parse_result = tool_opt_next(&options_state)) == TOOL_OPT_FLAG) {
        if (rt_strcmp(options_state.flag, "-q") == 0 || rt_strcmp(options_state.flag, "--quiet") == 0) {
            options.quiet = 1;
        } else if (rt_strcmp(options_state.flag, "-S") == 0 || rt_strcmp(options_state.flag, "--server-response") == 0) {
            options.show_headers = 1;
        } else if (rt_strcmp(options_state.flag, "-O") == 0) {
            if (tool_opt_require_value(&options_state) != 0) {
                return 1;
            }
            options.output_path = options_state.value;
        } else if (tool_starts_with(options_state.flag, "-O") && options_state.flag[2] != '\0') {
            options.output_path = options_state.flag + 2;
        } else if (rt_strcmp(options_state.flag, "-T") == 0 || rt_strcmp(options_state.flag, "--timeout") == 0) {
            if (tool_opt_require_value(&options_state) != 0 || tool_parse_duration_ms(options_state.value, &options.timeout_ms) != 0) {
                print_usage(argv[0]);
                return 1;
            }
        } else if (tool_starts_with(options_state.flag, "--timeout=")) {
            if (tool_parse_duration_ms(options_state.flag + 10, &options.timeout_ms) != 0) {
                print_usage(argv[0]);
                return 1;
            }
        } else if (rt_strcmp(options_state.flag, "--if-none-match") == 0) {
            if (tool_opt_require_value(&options_state) != 0 || !wget_valid_etag(options_state.value)) return 1;
            options.if_none_match = options_state.value;
        } else if (tool_starts_with(options_state.flag, "--if-none-match=")) {
            options.if_none_match = options_state.flag + 16;
            if (!wget_valid_etag(options.if_none_match)) return 1;
        } else {
            tool_write_error("wget", "unknown option: ", options_state.flag);
            print_usage(argv[0]);
            return 1;
        }
    }

    if (parse_result == TOOL_OPT_HELP) {
        print_usage(argv[0]);
        return 0;
    }

    if (options_state.argi >= argc) {
        print_usage(argv[0]);
        return 1;
    }

    if (options.output_path != 0 && tool_str_equal_ignore_case_ascii(options.output_path, "-")) {
        options.output_path = 0;
        options.output_to_stdout = 1;
    }

    if (options.output_path != 0 && argc - options_state.argi > 1) {
        tool_write_error("wget", "-O FILE expects a single URL", 0);
        return 1;
    }

    for (index = options_state.argi; index < argc; ++index) {
        if (fetch_one_url(argv[index], &options) != 0) {
            exit_code = 1;
        }
    }

    return exit_code;
}
#endif
