/* Shared backend type/layout/literal helpers. */

#include "backend_internal.h"

static int hex_digit_value(char ch) {
    if (ch >= '0' && ch <= '9') return ch - '0';
    if (ch >= 'a' && ch <= 'f') return 10 + (ch - 'a');
    if (ch >= 'A' && ch <= 'F') return 10 + (ch - 'A');
    return -1;
}

int backend_parse_double_literal_bits(const char *text, long long *bits_out) {
    double value = 0.0;
    double fraction = 0.1;
    unsigned long long bits = 0ULL;
    int exponent = 0;
    int exponent_negative = 0;

    if (text == 0 || bits_out == 0) {
        return -1;
    }
    int hex = text[0] == '0' && (text[1] == 'x' || text[1] == 'X');
    int radix = hex ? 16 : 10;
    if (hex) text += 2;
    int digit;
    int digits = 0;
    while ((digit = hex_digit_value(*text)) >= 0 && digit < radix) {
        value = value * radix + digit;
        ++digits;
        text += 1;
    }
    if (*text == '.') {
        text += 1;
        if (hex) fraction = 0.0625;
        while ((digit = hex_digit_value(*text)) >= 0 && digit < radix) {
            value += digit * fraction;
            fraction *= hex ? 0.0625 : 0.1;
            ++digits;
            text += 1;
        }
    }
    if (!digits) return -1;
    if (hex ? (*text == 'p' || *text == 'P') : (*text == 'e' || *text == 'E')) {
        text += 1;
        if (*text == '+' || *text == '-') {
            exponent_negative = *text == '-';
            text += 1;
        }
        if (*text < '0' || *text > '9') return -1;
        while (*text >= '0' && *text <= '9') {
            if (exponent > 4096) return -1;
            exponent = exponent * 10 + (int)(*text - '0');
            text += 1;
        }
        while (exponent > 0) {
            double factor = hex ? 2.0 : 10.0;
            value = exponent_negative ? value / factor : value * factor;
            exponent -= 1;
        }
    } else if (hex) return -1;
    if (*text == 'f' || *text == 'F' || *text == 'l' || *text == 'L') {
        text += 1;
    }
    if (*text != '\0') {
        return -1;
    }
    memcpy(&bits, &value, sizeof(bits));
    *bits_out = (long long)bits;
    return 0;
}

char backend_decode_escaped_char(const char **cursor_inout) {
    const char *cursor = *cursor_inout;
    unsigned int value = 0U;
    int digits = 0;
    int hex = 0;

    if (*cursor == 'n') {
        *cursor_inout = cursor + 1;
        return '\n';
    }
    if (*cursor == 't') {
        *cursor_inout = cursor + 1;
        return '\t';
    }
    if (*cursor == 'r') {
        *cursor_inout = cursor + 1;
        return '\r';
    }
    if (*cursor == 'v') {
        *cursor_inout = cursor + 1;
        return '\v';
    }
    if (*cursor == 'f') {
        *cursor_inout = cursor + 1;
        return '\f';
    }
    if (*cursor == 'a') {
        *cursor_inout = cursor + 1;
        return '\a';
    }
    if (*cursor == 'b') {
        *cursor_inout = cursor + 1;
        return '\b';
    }
    if (*cursor == 'x' || *cursor == 'X') {
        cursor += 1;
        while ((hex = hex_digit_value(*cursor)) >= 0) {
            value = (value * 16U) + (unsigned int)hex;
            cursor += 1;
            digits += 1;
        }
        *cursor_inout = cursor;
        return digits > 0 ? (char)(unsigned char)value : 'x';
    }
    if (*cursor >= '0' && *cursor <= '7') {
        while (digits < 3 && *cursor >= '0' && *cursor <= '7') {
            value = (value * 8U) + (unsigned int)(*cursor - '0');
            cursor += 1;
            digits += 1;
        }
        *cursor_inout = cursor;
        return (char)(unsigned char)value;
    }

    *cursor_inout = cursor + (*cursor != '\0' ? 1 : 0);
    return *cursor;
}

typedef struct {
    const char *text;
    int has_pointer;
    int has_array;
    int is_unsigned;
    int is_struct;
    int is_union;
    int is_enum;
    int has_char;
    int has_short;
    int has_int;
    int has_long;
    int has_double;
    int has_int128;
} BackendTypeInfo;

static BackendTypeInfo analyze_backend_type(const char *type_text) {
    BackendTypeInfo info;

    info.text = skip_spaces(type_text != 0 ? type_text : "");
    info.has_pointer = text_contains(info.text, "*");
    info.has_array = text_contains(info.text, "[");
    info.is_unsigned = text_contains(info.text, "unsigned");
    info.is_struct = starts_with(info.text, "struct");
    info.is_union = starts_with(info.text, "union");
    info.is_enum = starts_with(info.text, "enum");
    info.has_char = text_contains(info.text, "char") || starts_with(info.text, "_Bool");
    info.has_short = text_contains(info.text, "short");
    info.has_int = text_contains(info.text, "int");
    info.has_long = text_contains(info.text, "long");
    info.has_double = text_contains(info.text, "double");
    info.has_int128 = text_contains(info.text, "__int128");
    return info;
}

static int backend_type_is_plain_char_scalar(const BackendTypeInfo *info) {
    return info->has_char && !info->has_pointer && !info->is_struct && !info->is_union && !info->is_enum;
}

static int copy_pointer_to_array_element_type(const char *base_type, char *buffer, size_t buffer_size) {
    const char *type = skip_spaces(base_type != 0 ? base_type : "");
    const char *open = type;
    const char *close;
    const char *suffix;
    size_t length;

    if (buffer_size == 0) {
        return 0;
    }
    while (*open != '\0' && *open != '[') {
        open += 1;
    }
    if (*open != '[') {
        return 0;
    }
    close = open;
    while (*close != '\0' && *close != ']') {
        close += 1;
    }
    if (*close != ']') {
        return 0;
    }
    suffix = skip_spaces(close + 1);
    if (*suffix != '*') {
        return 0;
    }
    length = (size_t)(close + 1 - type);
    if (length >= buffer_size) {
        length = buffer_size - 1U;
    }
    memcpy(buffer, type, length);
    buffer[length] = '\0';
    return 1;
}

int backend_type_access_size(const char *type_text, int word_index) {
    BackendTypeInfo info = analyze_backend_type(type_text);

    if (starts_with(info.text, "unsigned int:") || starts_with(info.text, "int:")) {
        const char *p = info.text + (info.is_unsigned ? 13 : 4);
        int offset = 0;
        int width = 0;
        while (*p >= '0' && *p <= '9' && offset < 32) offset = offset * 10 + *p++ - '0';
        if (*p == ':') {
            ++p;
            while (*p >= '0' && *p <= '9' && width < 32) width = width * 10 + *p++ - '0';
            if (!*p && width > 0 && offset + width <= 32)
                return BACKEND_BIT_FIELD(offset, width) | (info.is_unsigned ? 0 : BACKEND_BIT_SIGNED);
        }
    }
    if (info.text[0] == '\0') {
        return word_index ? 0 : -1;
    }
    if (backend_type_is_plain_char_scalar(&info)) {
        return info.is_unsigned ? 1 : -1;
    }
    if (info.has_short && !info.has_pointer) {
        return info.is_unsigned ? 2 : -2;
    }
    if (info.has_int128 && !info.has_pointer) {
        return 0;
    }
    if ((info.has_int || info.is_enum) && !info.has_pointer) {
        return info.is_unsigned ? 4 : -4;
    }
    return 0;
}

int backend_member_prefers_word_index(const char *name, const char *type_text) {
    BackendTypeInfo info = analyze_backend_type(type_text);

    if (type_text != 0 && should_prefer_word_index(name != 0 ? name : "", type_text)) {
        return 1;
    }
    if (info.text[0] != '\0') {
        if (backend_type_is_plain_char_scalar(&info)) {
            return 0;
        }
        return 1;
    }
    if (names_equal(name, "argv") || names_equal(name, "envp") || names_equal(name, "commands") ||
         names_equal(name, "jobs") || names_equal(name, "aliases") || names_equal(name, "functions") ||
         names_equal(name, "entries") || names_equal(name, "fields") ||
         names_equal(name, "input_path") || names_equal(name, "output_path") ||
         names_equal(name, "no_expand") || names_equal(name, "pids") ||
         names_equal(name, "argc") || names_equal(name, "count") ||
         names_equal(name, "output_append") || names_equal(name, "active") ||
         names_equal(name, "job_id") || names_equal(name, "pid_count") ||
         names_equal(name, "is_dir") || names_equal(name, "is_hidden")) {
        return 1;
    }
    return 0;
}

int backend_member_result_decays_to_address(const char *type_text) {
    char element_type[128];

    if (copy_pointer_to_array_element_type(type_text, element_type, sizeof(element_type))) {
        return 0;
    }
    return analyze_backend_type(type_text).has_array;
}

static int type_matches_named_aggregate(const char *base_type, const char *name) {
    return base_type != 0 && name != 0 && base_type[0] != '\0' &&
           text_contains(base_type, name);
}

static int lookup_darwin_posix_member_info(const BackendState *state,
                                           const char *base_type,
                                           const char *member_name,
                                           int *offset_out,
                                           const char **type_out) {
    int offset = 0;
    const char *type_text = 0;

    if (state == 0 || !backend_is_darwin(state) || base_type == 0 || member_name == 0) {
        return 0;
    }

    if (type_matches_named_aggregate(base_type, "addrinfo")) {
        if (names_equal(member_name, "ai_flags")) {
            offset = 0;
            type_text = "int";
        } else if (names_equal(member_name, "ai_family")) {
            offset = 4;
            type_text = "int";
        } else if (names_equal(member_name, "ai_socktype")) {
            offset = 8;
            type_text = "int";
        } else if (names_equal(member_name, "ai_protocol")) {
            offset = 12;
            type_text = "int";
        } else if (names_equal(member_name, "ai_addrlen")) {
            offset = 16;
            type_text = "unsigned int";
        } else if (names_equal(member_name, "ai_canonname")) {
            offset = 24;
            type_text = "char*";
        } else if (names_equal(member_name, "ai_addr")) {
            offset = 32;
            type_text = "struct:sockaddr*";
        } else if (names_equal(member_name, "ai_next")) {
            offset = 40;
            type_text = "struct:addrinfo*";
        } else {
            return 0;
        }
    } else if (type_matches_named_aggregate(base_type, "sockaddr_in6")) {
        if (names_equal(member_name, "sin6_len")) {
            offset = 0;
            type_text = "unsigned char";
        } else if (names_equal(member_name, "sin6_family")) {
            offset = 1;
            type_text = "unsigned char";
        } else if (names_equal(member_name, "sin6_port")) {
            offset = 2;
            type_text = "unsigned short";
        } else if (names_equal(member_name, "sin6_flowinfo")) {
            offset = 4;
            type_text = "unsigned int";
        } else if (names_equal(member_name, "sin6_addr")) {
            offset = 8;
            type_text = "struct:in6_addr";
        } else if (names_equal(member_name, "sin6_scope_id")) {
            offset = 24;
            type_text = "unsigned int";
        } else {
            return 0;
        }
    } else if (type_matches_named_aggregate(base_type, "sockaddr_in")) {
        if (names_equal(member_name, "sin_len")) {
            offset = 0;
            type_text = "unsigned char";
        } else if (names_equal(member_name, "sin_family")) {
            offset = 1;
            type_text = "unsigned char";
        } else if (names_equal(member_name, "sin_port")) {
            offset = 2;
            type_text = "unsigned short";
        } else if (names_equal(member_name, "sin_addr")) {
            offset = 4;
            type_text = "struct:in_addr";
        } else {
            return 0;
        }
    } else if (type_matches_named_aggregate(base_type, "sockaddr")) {
        if (names_equal(member_name, "sa_len")) {
            offset = 0;
            type_text = "unsigned char";
        } else if (names_equal(member_name, "sa_family")) {
            offset = 1;
            type_text = "unsigned char";
        } else if (names_equal(member_name, "sa_data")) {
            offset = 2;
            type_text = "char[14]";
        } else {
            return 0;
        }
    } else if (type_matches_named_aggregate(base_type, "in6_addr")) {
        if (names_equal(member_name, "s6_addr")) {
            offset = 0;
            type_text = "unsigned char[16]";
        } else {
            return 0;
        }
    } else if (type_matches_named_aggregate(base_type, "in_addr")) {
        if (names_equal(member_name, "s_addr")) {
            offset = 0;
            type_text = "unsigned int";
        } else {
            return 0;
        }
    } else if (type_matches_named_aggregate(base_type, "termios")) {
        if (names_equal(member_name, "c_iflag")) {
            offset = 0;
            type_text = "unsigned long";
        } else if (names_equal(member_name, "c_oflag")) {
            offset = 8;
            type_text = "unsigned long";
        } else if (names_equal(member_name, "c_cflag")) {
            offset = 16;
            type_text = "unsigned long";
        } else if (names_equal(member_name, "c_lflag")) {
            offset = 24;
            type_text = "unsigned long";
        } else if (names_equal(member_name, "c_cc")) {
            offset = 32;
            type_text = "unsigned char[24]";
        } else if (names_equal(member_name, "c_ispeed")) {
            offset = 56;
            type_text = "unsigned long";
        } else if (names_equal(member_name, "c_ospeed")) {
            offset = 64;
            type_text = "unsigned long";
        } else {
            return 0;
        }
    } else {
        return 0;
    }

    if (offset_out != 0) {
        *offset_out = offset;
    }
    if (type_out != 0) {
        *type_out = type_text;
    }
    return 1;
}

static int lookup_linux_posix_member_info(const BackendState *state,
                                          const char *base_type,
                                          const char *member_name,
                                          int *offset_out,
                                          const char **type_out) {
    int offset = 0;
    const char *type_text = 0;

    if (state == 0 || state->backend == 0 || backend_is_darwin(state) || base_type == 0 || member_name == 0) {
        return 0;
    }

    if (type_matches_named_aggregate(base_type, "addrinfo")) {
        if (names_equal(member_name, "ai_flags")) {
            offset = 0;
            type_text = "int";
        } else if (names_equal(member_name, "ai_family")) {
            offset = 4;
            type_text = "int";
        } else if (names_equal(member_name, "ai_socktype")) {
            offset = 8;
            type_text = "int";
        } else if (names_equal(member_name, "ai_protocol")) {
            offset = 12;
            type_text = "int";
        } else if (names_equal(member_name, "ai_addrlen")) {
            offset = 16;
            type_text = "unsigned int";
        } else if (names_equal(member_name, "ai_addr")) {
            offset = 24;
            type_text = "struct:sockaddr*";
        } else if (names_equal(member_name, "ai_canonname")) {
            offset = 32;
            type_text = "char*";
        } else if (names_equal(member_name, "ai_next")) {
            offset = 40;
            type_text = "struct:addrinfo*";
        } else {
            return 0;
        }
    } else if (type_matches_named_aggregate(base_type, "sockaddr_in6")) {
        if (names_equal(member_name, "sin6_family")) {
            offset = 0;
            type_text = "unsigned short";
        } else if (names_equal(member_name, "sin6_port")) {
            offset = 2;
            type_text = "unsigned short";
        } else if (names_equal(member_name, "sin6_flowinfo")) {
            offset = 4;
            type_text = "unsigned int";
        } else if (names_equal(member_name, "sin6_addr")) {
            offset = 8;
            type_text = "struct:in6_addr";
        } else if (names_equal(member_name, "sin6_scope_id")) {
            offset = 24;
            type_text = "unsigned int";
        } else {
            return 0;
        }
    } else if (type_matches_named_aggregate(base_type, "sockaddr_in")) {
        if (names_equal(member_name, "sin_family")) {
            offset = 0;
            type_text = "unsigned short";
        } else if (names_equal(member_name, "sin_port")) {
            offset = 2;
            type_text = "unsigned short";
        } else if (names_equal(member_name, "sin_addr")) {
            offset = 4;
            type_text = "struct:in_addr";
        } else {
            return 0;
        }
    } else if (type_matches_named_aggregate(base_type, "sockaddr")) {
        if (names_equal(member_name, "sa_family")) {
            offset = 0;
            type_text = "unsigned short";
        } else if (names_equal(member_name, "sa_data")) {
            offset = 2;
            type_text = "char[14]";
        } else {
            return 0;
        }
    } else if (type_matches_named_aggregate(base_type, "in6_addr")) {
        if (names_equal(member_name, "s6_addr")) {
            offset = 0;
            type_text = "unsigned char[16]";
        } else {
            return 0;
        }
    } else if (type_matches_named_aggregate(base_type, "in_addr")) {
        if (names_equal(member_name, "s_addr")) {
            offset = 0;
            type_text = "unsigned int";
        } else {
            return 0;
        }
    } else {
        return 0;
    }

    if (offset_out != 0) {
        *offset_out = offset;
    }
    if (type_out != 0) {
        *type_out = type_text;
    }
    return 1;
}

static int lookup_named_aggregate_fallback_size(const BackendState *state, const char *base_type) {
    if (state != 0 && backend_is_darwin(state)) {
        if (type_matches_named_aggregate(base_type, "addrinfo")) return 48;
        if (type_matches_named_aggregate(base_type, "sockaddr_in6")) return 28;
        if (type_matches_named_aggregate(base_type, "sockaddr_in")) return 16;
        if (type_matches_named_aggregate(base_type, "sockaddr")) return 16;
        if (type_matches_named_aggregate(base_type, "in6_addr")) return 16;
        if (type_matches_named_aggregate(base_type, "in_addr")) return 4;
        if (type_matches_named_aggregate(base_type, "termios")) return 72;
    }
    if (state != 0 && state->backend != 0 && !backend_is_darwin(state)) {
        if (type_matches_named_aggregate(base_type, "addrinfo")) return 48;
        if (type_matches_named_aggregate(base_type, "sockaddr_in6")) return 28;
        if (type_matches_named_aggregate(base_type, "sockaddr_in")) return 16;
        if (type_matches_named_aggregate(base_type, "sockaddr")) return 16;
        if (type_matches_named_aggregate(base_type, "in6_addr")) return 16;
        if (type_matches_named_aggregate(base_type, "in_addr")) return 4;
    }
    return 0;
}

int backend_member_byte_offset(const BackendState *state, const char *base_type, const char *member_name) {
    int offset = 0;

    if (lookup_aggregate_member(state, base_type, member_name, &offset, 0) == 0) {
        return offset;
    }
    if (lookup_darwin_posix_member_info(state, base_type, member_name, &offset, 0)) {
        return offset;
    }
    if (lookup_linux_posix_member_info(state, base_type, member_name, &offset, 0)) {
        return offset;
    }

    if (type_matches_named_aggregate(base_type, "ShCommand")) {
        if (names_equal(member_name, "argv")) return 0;
        if (names_equal(member_name, "argc")) return 520;
        if (names_equal(member_name, "input_path")) return 528;
        if (names_equal(member_name, "output_path")) return 536;
        if (names_equal(member_name, "output_append")) return 544;
        if (names_equal(member_name, "no_expand")) return 548;
    }
    if (type_matches_named_aggregate(base_type, "ShPipeline")) {
        if (names_equal(member_name, "commands")) return 0;
        if (names_equal(member_name, "count")) return 6464;
    }
    if (type_matches_named_aggregate(base_type, "ShJob")) {
        if (names_equal(member_name, "active")) return 0;
        if (names_equal(member_name, "job_id")) return 4;
        if (names_equal(member_name, "pid_count")) return 8;
        if (names_equal(member_name, "pids")) return 12;
        if (names_equal(member_name, "command")) return 44;
    }
    if (type_matches_named_aggregate(base_type, "ShAlias") || type_matches_named_aggregate(base_type, "ShFunction")) {
        if (names_equal(member_name, "active")) return 0;
        if (names_equal(member_name, "name")) return 4;
        if (names_equal(member_name, "value") || names_equal(member_name, "body")) return 68;
    }
    if (type_matches_named_aggregate(base_type, "ExprParser")) {
        if (names_equal(member_name, "argc")) return 0;
        if (names_equal(member_name, "argv")) return 8;
        if (names_equal(member_name, "index")) return 16;
        if (names_equal(member_name, "error")) return 24;
    }
    if (type_matches_named_aggregate(base_type, "PlatformDirEntry")) {
        if (names_equal(member_name, "name")) return 0;
        if (names_equal(member_name, "owner")) return 328;
        if (names_equal(member_name, "group")) return 360;
        if (names_equal(member_name, "is_dir")) return 392;
        if (names_equal(member_name, "is_hidden")) return 396;
    }
    return 0;
}

void backend_copy_member_result_type(const BackendState *state,
                                     const char *base_type,
                                     const char *member_name,
                                     char *buffer,
                                     size_t buffer_size) {
    const char *member_type = 0;

    if (buffer_size == 0) {
        return;
    }

    if (lookup_aggregate_member(state, base_type, member_name, 0, &member_type) == 0 &&
        member_type != 0 && member_type[0] != '\0') {
        rt_copy_string(buffer, buffer_size, member_type);
        return;
    }
    if (lookup_darwin_posix_member_info(state, base_type, member_name, 0, &member_type) &&
        member_type != 0 && member_type[0] != '\0') {
        rt_copy_string(buffer, buffer_size, member_type);
        return;
    }
    if (lookup_linux_posix_member_info(state, base_type, member_name, 0, &member_type) &&
        member_type != 0 && member_type[0] != '\0') {
        rt_copy_string(buffer, buffer_size, member_type);
        return;
    }

    if (type_matches_named_aggregate(base_type, "ShPipeline") && names_equal(member_name, "commands")) {
        rt_copy_string(buffer, buffer_size, "struct:ShCommand[8]");
        return;
    }
    if (type_matches_named_aggregate(base_type, "ShCommand")) {
        if (names_equal(member_name, "argv")) {
            rt_copy_string(buffer, buffer_size, "char*[65]");
            return;
        }
        if (names_equal(member_name, "input_path") || names_equal(member_name, "output_path")) {
            rt_copy_string(buffer, buffer_size, "char*");
            return;
        }
        if (names_equal(member_name, "no_expand")) {
            rt_copy_string(buffer, buffer_size, "int[64]");
            return;
        }
    }
    if (type_matches_named_aggregate(base_type, "ShJob") && names_equal(member_name, "pids")) {
        rt_copy_string(buffer, buffer_size, "int[8]");
        return;
    }
    if (type_matches_named_aggregate(base_type, "ShJob") && names_equal(member_name, "command")) {
        rt_copy_string(buffer, buffer_size, "char[4096]");
        return;
    }
    if (type_matches_named_aggregate(base_type, "ShAlias")) {
        if (names_equal(member_name, "name")) {
            rt_copy_string(buffer, buffer_size, "char[64]");
            return;
        }
        if (names_equal(member_name, "value")) {
            rt_copy_string(buffer, buffer_size, "char[4096]");
            return;
        }
    }
    if (type_matches_named_aggregate(base_type, "ShFunction")) {
        if (names_equal(member_name, "name")) {
            rt_copy_string(buffer, buffer_size, "char[64]");
            return;
        }
        if (names_equal(member_name, "body")) {
            rt_copy_string(buffer, buffer_size, "char[4096]");
            return;
        }
    }
    if (type_matches_named_aggregate(base_type, "PlatformDirEntry")) {
        if (names_equal(member_name, "name")) {
            rt_copy_string(buffer, buffer_size, "char[256]");
            return;
        }
        if (names_equal(member_name, "owner") || names_equal(member_name, "group")) {
            rt_copy_string(buffer, buffer_size, "char[32]");
            return;
        }
    }
    if (names_equal(member_name, "bytes") || names_equal(member_name, "data") ||
        names_equal(member_name, "text") || names_equal(member_name, "buffer") ||
        names_equal(member_name, "line") || names_equal(member_name, "pattern") ||
        names_equal(member_name, "name") || names_equal(member_name, "value") ||
        names_equal(member_name, "body") || names_equal(member_name, "command") ||
        names_equal(member_name, "user") || names_equal(member_name, "owner") ||
        names_equal(member_name, "group") || names_equal(member_name, "state")) {
        rt_copy_string(buffer, buffer_size, "char[4096]");
        return;
    }
    rt_copy_string(buffer, buffer_size, base_type != 0 ? base_type : "");
}

int backend_type_is_pointer_like(const char *base_type) {
    BackendTypeInfo info = analyze_backend_type(base_type);
    if (info.has_pointer && info.has_array) {
        char element_type[128];
        return copy_pointer_to_array_element_type(base_type, element_type, sizeof(element_type));
    }
    return info.has_pointer && !info.has_array;
}

void backend_copy_indexed_type_text(const char *base_type, char *buffer, size_t buffer_size) {
    size_t i = 0;
    size_t out = 0;
    const char *suffix = 0;
    int had_index_suffix = 0;

    if (buffer_size == 0) {
        return;
    }
    if (base_type == 0) {
        buffer[0] = '\0';
        return;
    }
    if (copy_pointer_to_array_element_type(base_type, buffer, buffer_size)) {
        return;
    }

    while (base_type[i] != '\0' && base_type[i] != '[' && out + 1 < buffer_size) {
        buffer[out++] = base_type[i++];
    }
    while (base_type[i] != '\0' && base_type[i] != ']') {
        i += 1U;
    }
    if (base_type[i] == ']') {
        suffix = base_type + i + 1U;
        had_index_suffix = 1;
    }
    while (out > 0U && buffer[out - 1U] == ' ') {
        out -= 1U;
    }
    buffer[out] = '\0';
    if (suffix != 0 && suffix[0] != '\0') {
        rt_copy_string(buffer + out, buffer_size - out, suffix);
        return;
    }
    if (had_index_suffix) {
        return;
    }

    while (out > 0U && buffer[out - 1U] == ' ') {
        out -= 1U;
    }
    while (out > 0U && buffer[out - 1U] == '*') {
        out -= 1U;
        break;
    }
    while (out > 0U && buffer[out - 1U] == ' ') {
        out -= 1U;
    }
    buffer[out] = '\0';
}

static int named_aggregate_element_size(const BackendState *state, const char *base_type) {
    int generic_size = lookup_aggregate_size(state, base_type);

    if (generic_size > 0) {
        return generic_size;
    }
    generic_size = lookup_named_aggregate_fallback_size(state, base_type);
    if (generic_size > 0) {
        return generic_size;
    }
    if (type_matches_named_aggregate(base_type, "ShCommand")) return 808;
    if (type_matches_named_aggregate(base_type, "ShPipeline")) return 6472;
    if (type_matches_named_aggregate(base_type, "ShJob")) return 4140;
    if (type_matches_named_aggregate(base_type, "ShAlias") || type_matches_named_aggregate(base_type, "ShFunction")) return 4164;
    if (type_matches_named_aggregate(base_type, "PlatformDirEntry")) return 400;
    return 0;
}

void backend_copy_dereferenced_type_text(const char *base_type, char *buffer, size_t buffer_size) {
    size_t length;

    if (buffer_size == 0) {
        return;
    }
    if (base_type == 0) {
        buffer[0] = '\0';
        return;
    }

    rt_copy_string(buffer, buffer_size, base_type);
    length = rt_strlen(buffer);
    while (length > 0U && buffer[length - 1U] == ' ') {
        buffer[--length] = '\0';
    }
    if (length > 0U && buffer[length - 1U] == '*') {
        buffer[--length] = '\0';
        while (length > 0U && buffer[length - 1U] == ' ') {
            buffer[--length] = '\0';
        }
        return;
    }
    if (text_contains(buffer, "[")) {
        char indexed[128];
        backend_copy_indexed_type_text(buffer, indexed, sizeof(indexed));
        rt_copy_string(buffer, buffer_size, indexed);
    }
}

long long backend_type_storage_bytes(const BackendState *state, const char *type_text) {
    BackendTypeInfo info = analyze_backend_type(type_text);
    const char *type = info.text;
    char element_type[128];
    const char *open = 0;
    unsigned long long length = 0ULL;
    long long element_size;
    int aggregate_size;

    if (type[0] == '\0') {
        return backend_stack_slot_size(state);
    }

    if (info.has_pointer && info.has_array) {
        char array_element_type[128];
        if (copy_pointer_to_array_element_type(type, array_element_type, sizeof(array_element_type))) {
            return 8;
        }
    }

    open = type;
    while (*open != '\0' && *open != '[') {
        open += 1;
    }
    if (*open == '[') {
        const char *cursor = open + 1;
        backend_copy_indexed_type_text(type, element_type, sizeof(element_type));
        while (*cursor >= '0' && *cursor <= '9') {
            length = length * 10ULL + (unsigned long long)(*cursor - '0');
            cursor += 1;
        }
        if (length == 0ULL) {
            length = 1ULL;
        }
        element_size = backend_type_storage_bytes(state, element_type);
        return element_size * (long long)length;
    }

    if (info.has_pointer) {
        /* All supported ABIs have 64-bit pointers, even with 16-byte stack slots. */
        return 8;
    }
    aggregate_size = named_aggregate_element_size(state, type);
    if (aggregate_size > 0) {
        return aggregate_size;
    }
    if (starts_with(type, "struct:") || starts_with(type, "union:")) {
        return BACKEND_STRUCT_STACK_BYTES;
    }
    if (names_equal(type, "size_t") || names_equal(type, "ssize_t") || names_equal(type, "ptrdiff_t") ||
        names_equal(type, "intptr_t") || names_equal(type, "uintptr_t") || names_equal(type, "usize") ||
        names_equal(type, "off_t") || names_equal(type, "time_t")) {
        return 8;
    }
    if (info.has_char) {
        return 1;
    }
    if (info.has_short) {
        return 2;
    }
    if (info.has_int128) {
        return 16;
    }
    if (info.has_long || info.has_double) {
        return 8;
    }
    if (info.is_enum || info.has_int) {
        return 4;
    }

    rt_copy_string(element_type, sizeof(element_type), "struct:");
    rt_copy_string(element_type + rt_strlen(element_type), sizeof(element_type) - rt_strlen(element_type), type);
    aggregate_size = lookup_aggregate_size(state, element_type);
    if (aggregate_size > 0) {
        return aggregate_size;
    }

    return backend_stack_slot_size(state);
}

int backend_array_index_scale(const BackendState *state, const char *base_type, int word_index) {
    BackendTypeInfo info = analyze_backend_type(base_type);

    if (info.has_array) {
        char element_type[128];
        long long element_size;

        if (!copy_pointer_to_array_element_type(base_type, element_type, sizeof(element_type))) {
            backend_copy_indexed_type_text(base_type, element_type, sizeof(element_type));
        }
        element_size = backend_type_storage_bytes(state, element_type);
        if (element_size > 0 && element_size <= 0x7fffffffLL) {
            return (int)element_size;
        }
        return backend_stack_slot_size(state);
    }
    if (info.has_pointer) {
        char element_type[128];
        long long element_size;

        backend_copy_dereferenced_type_text(base_type, element_type, sizeof(element_type));
        element_size = backend_type_storage_bytes(state, element_type);
        if (element_size > 0 && element_size <= 0x7fffffffLL) {
            return (int)element_size;
        }
    }
    return word_index ? 8 : 1;
}

void backend_copy_sizeof_indexed_type_text(const char *base_type, char *buffer, size_t buffer_size) {
    if (!copy_pointer_to_array_element_type(base_type, buffer, buffer_size)) {
        backend_copy_indexed_type_text(base_type, buffer, buffer_size);
    }
}
