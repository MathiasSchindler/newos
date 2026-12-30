#include "awk_impl.h"

typedef struct {
    const char *p, *end;
    AwkProgram *program;
    AwkState *state;
    unsigned int depth, loops;
    AwkClauseKind clause;
} Parser;

static void *allocate(Parser *s, size_t size) {
    void *item = rt_arena_alloc(&s->state->program, size);
    if (item) rt_memset(item, 0, size);
    return item;
}

static void spaces(Parser *s) {
    for (;;) {
        if (*s->p == '#') while (*s->p && *s->p != '\n') ++s->p;
        if (*s->p == '\\' && s->p[1] == '\n') s->p += 2;
        else if (*s->p != '\n' && rt_is_space(*s->p)) ++s->p;
        else break;
    }
}

static void lines(Parser *s) {
    spaces(s);
    while (*s->p == '\n') { ++s->p; spaces(s); }
}

static int take(Parser *s, char ch) {
    spaces(s);
    if (*s->p != ch) return 0;
    ++s->p;
    return 1;
}

static int keyword(Parser *s, const char *name) {
    size_t n = rt_strlen(name);
    return !rt_strncmp(s->p, name, n) && !tool_ascii_is_identifier_char(s->p[n]);
}

static int consume(Parser *s, const char *name) {
    if (!keyword(s, name)) return 0;
    s->p += rt_strlen(name);
    return 1;
}

static AwkExpression *node(Parser *s, int op, AwkExpression *left, AwkExpression *right) {
    unsigned int depth = left ? left->depth : 0;
    if (right && right->depth > depth) depth = right->depth;
    if (depth >= AWK_MAX_DEPTH) return 0;
    AwkExpression *e = allocate(s, sizeof(*e));
    if (e) { e->op = op; e->left = left; e->right = right; e->depth = depth + 1U; }
    return e;
}

static AwkExpression *literal(Parser *s, int op, AwkExpression *left) {
    char quote = *s->p++;
    const char *start = s->p;
    while (*s->p && *s->p != quote) {
        if (*s->p == '\\' && s->p[1]) ++s->p;
        ++s->p;
    }
    if (!*s->p) return 0;
    size_t n = (size_t)(s->p++ - start);
    char *text = allocate(s, n + 1U);
    AwkExpression *e = node(s, op, left, 0);
    if (!text || !e) return 0;
    if (quote == '/') {
        memcpy(text, start, n);
        e->pattern = allocate(s, sizeof(*e->pattern));
        if (!e->pattern || tool_regex_prepare(e->pattern, text)) return 0;
    } else {
        size_t used = 0;
        while (start < s->p - 1) {
            int ch = (unsigned char)*start++;
            if (ch == '\\') ch = tool_format_escape(&start, 0);
            if (ch <= 0) return 0;
            text[used++] = (char)ch;
        }
        e->literal = (AwkText){text, used};
    }
    return e;
}

static AwkExpression *expression(Parser *s, int min);

static AwkExpression *primary(Parser *s) {
    static const char builtins[][9] = {"NR","FNR","NF","ARGC","FILENAME","FS","OFS","RS","ORS"};
    spaces(s);
    char c = *s->p;
    if (c == '"') return literal(s, LITERAL, 0);
    if (c == '/') return literal(s, MATCH, 0);
    if (take(s, '(')) {
        AwkExpression *e = expression(s, 2);
        return take(s, ')') ? e : 0;
    }
    if (tool_ascii_is_digit(c) || c == '.' ||
        ((c == '-' || c == '+') && (tool_ascii_is_digit(s->p[1]) || s->p[1] == '.'))) {
        size_t used;
        AwkExpression *e = node(s, CONSTANT, 0, 0);
        if (!e || tool_decimal_value(s->p, (size_t)(s->end - s->p), &e->number, &used) || !used) return 0;
        if (used >= 16U) {
            size_t i = c == '-' || c == '+';
            while (i < used && tool_ascii_is_digit(s->p[i])) ++i;
            if (i == used && (e->number >= 0x1p53 || e->number <= -0x1p53)) {
                e->op = EXACT_INTEGER;
                e->literal = (AwkText){s->p, used};
            }
        }
        s->p += used;
        return e;
    }
    if (c == '-' || c == '+' || c == '!') {
        ++s->p;
        int update = c != '!' && *s->p == c;
        s->p += update;
        AwkExpression *arg = expression(s, 10);
        if (!arg || (update && arg->op != VARIABLE)) return 0;
        int op = update ? (c == '+' ? PRE_INC : PRE_DEC) : c == '-' ? NEGATE : c == '+' ? POSITIVE : '!';
        return node(s, op, arg, 0);
    }
    if (take(s, '$')) {
        spaces(s);
        if (consume(s, "NF")) {
            s->program->needs_nf = 1;
            return node(s, LAST_FIELD, 0, 0);
        }
        if (!tool_ascii_is_digit(*s->p)) {
            AwkExpression *arg = expression(s, 10);
            s->program->max_field = ~0ULL;
            s->program->needs_nf = 1;
            return arg ? node(s, INDIRECT, arg, 0) : 0;
        }
        unsigned long long n = 0;
        while (tool_ascii_is_digit(*s->p)) {
            unsigned int digit = (unsigned int)(*s->p++ - '0');
            if (n > (~0ULL - digit) / 10U) return 0;
            n = n * 10U + digit;
        }
        if (n > s->program->max_field) s->program->max_field = n;
        AwkExpression *e = node(s, n ? FIELD : RECORD, 0, 0);
        if (e) e->field = n;
        return e;
    }
    if (!tool_ascii_is_identifier_start(c)) return 0;
    if (keyword(s, "length") || keyword(s, "int")) {
        int op = consume(s, "length") ? LENGTH : INTEGER;
        if (op == INTEGER) s->p += 3;
        AwkExpression *arg;
        if (take(s, '(')) {
            if (op == LENGTH && take(s, ')')) arg = node(s, RECORD, 0, 0);
            else {
                arg = expression(s, 2);
                if (!take(s, ')')) return 0;
            }
        } else arg = op == LENGTH ? node(s, RECORD, 0, 0) : 0;
        return arg ? node(s, op, arg, 0) : 0;
    }
    for (size_t i = 0; i < sizeof(builtins) / sizeof(builtins[0]); ++i) {
        if (consume(s, builtins[i])) {
            int op = NR + (int)i;
            if (op == NF) s->program->needs_nf = 1;
            AwkExpression *e = node(s, op, 0, 0);
            if (e) e->name = builtins[i];
            return e;
        }
    }
    const char *start = s->p;
    while (tool_ascii_is_identifier_char(*s->p)) ++s->p;
    size_t n = (size_t)(s->p - start);
    if (n >= AWK_MAX_TEXT || *s->p == '(') return 0;
    char *name = allocate(s, n + 1U);
    AwkExpression *e = node(s, VARIABLE, 0, 0);
    if (!name || !e) return 0;
    memcpy(name, start, n);
    e->variable = awk_variable(s->state, name);
    if (!e->variable) return 0;
    spaces(s);
    if ((*s->p == '+' || *s->p == '-') && s->p[1] == *s->p) {
        s->p += 2;
        return node(s, s->p[-1] == '+' ? POST_INC : POST_DEC, e, 0);
    }
    return e;
}

static int binary(Parser *s, int *op, int *width) {
    char c = *s->p;
    if (!c) return 0;
    char d = s->p[1];
    *width = 2;
    if (c == '|' && d == '|') { *op = OR; return 3; }
    if (c == '&' && d == '&') { *op = AND; return 4; }
    if (c == '!' && d == '~') { *op = NOT_MATCH; return 5; }
    if (d == '=') {
        if (c == '=' || c == '!' || c == '<' || c == '>') {
            *op = c == '=' ? EQ : c == '!' ? NE : c == '<' ? LE : GE;
            return 6;
        }
        if (tool_contains_char("+-*/%", c)) {
            *op = c == '+' ? ADD_ASSIGN : c == '-' ? SUB_ASSIGN : c == '*' ? MUL_ASSIGN :
                  c == '/' ? DIV_ASSIGN : MOD_ASSIGN;
            return 1;
        }
    }
    *width = 1;
    *op = c;
    if (c == '=') return 1;
    if (c == '?') return 2;
    if (c == '~') { *op = MATCH; return 5; }
    if (c == '<' || c == '>') return 6;
    if (c == '+' || c == '-') return 8;
    if (c == '*' || c == '/' || c == '%') return 9;
    if (c == '"' || c == '$' || c == '(' || tool_ascii_is_digit(c) ||
        (tool_ascii_is_identifier_start(c) && !keyword(s, "else") && !keyword(s, "print") && !keyword(s, "printf"))) {
        *op = CONCAT;
        *width = 0;
        return 7;
    }
    return 0;
}

static AwkExpression *expression(Parser *s, int min) {
    if (++s->depth > AWK_MAX_DEPTH) return 0;
    AwkExpression *left = primary(s);
    while (left) {
        spaces(s);
        int op, width;
        int level = binary(s, &op, &width);
        if (level < min) break;
        if (level == 1 && left->op != VARIABLE && left->op != NR && left->op != FNR &&
            (left->op < FS || left->op > ORS)) return 0;
        s->p += width;
        lines(s);
        if (op == MATCH || op == NOT_MATCH) {
            if (*s->p != '/') return 0;
            left = literal(s, op, left);
            continue;
        }
        AwkExpression *right = expression(s, op == '?' ? 2 : level + 1);
        if (!right || !(left = node(s, op, left, right))) return 0;
        if (op == '?') {
            if (!take(s, ':') || !(left->other = expression(s, 2))) return 0;
            if (left->other->depth >= AWK_MAX_DEPTH) return 0;
            if (left->depth <= left->other->depth) left->depth = left->other->depth + 1U;
        }
    }
    --s->depth;
    return left;
}

static int boundary(Parser *s) {
    spaces(s);
    return !*s->p || *s->p == ';' || *s->p == '\n' || *s->p == '}';
}

static int block(Parser *s, AwkStatement **out);

int awk_format_part(const char **cursor, AwkFormat *part) {
    const char *p = *cursor;
    if (*p == '%' && p[1] != '%') {
        *cursor = p + 1;
        part->text.length = 0;
        return tool_format_spec(cursor, &part->field);
    }
    if (*p == '%') ++p;
    part->text.data = p++;
    while (*p && *p != '%') ++p;
    part->text.length = (size_t)(p - part->text.data);
    *cursor = p;
    return 0;
}

static int prepare_format(Parser *s, AwkStatement *st) {
    const char *p = st->expr->literal.data;
    AwkFormat **next = &st->format;
    while (*p) {
        AwkFormat *part = allocate(s, sizeof(*part));
        if (!part) return -1;
        if (awk_format_part(&p, part)) {
            /* Diagnose malformed formats only when the statement executes. */
            st->format = 0;
            break;
        }
        *next = part;
        next = &part->next;
    }
    return 0;
}

static int statement(Parser *s, AwkStatement *st) {
    if (keyword(s, "for") || keyword(s, "while") || keyword(s, "if")) {
        int loop = consume(s, "for");
        st->kind = loop || consume(s, "while") ? LOOP : IF;
        if (st->kind == IF) s->p += 2;
        if (!take(s, '(')) return -1;
        if (loop && !take(s, ';')) {
            st->init = expression(s, 1);
            if (!st->init || !take(s, ';')) return -1;
        }
        if (!loop || !take(s, ';')) {
            st->expr = expression(s, 2);
            if (!st->expr || (loop && !take(s, ';'))) return -1;
        }
        if (loop && !take(s, ')')) {
            st->step = expression(s, 1);
            if (!st->step || !take(s, ')')) return -1;
        } else if (!loop && !take(s, ')')) return -1;
        if (st->kind == LOOP) ++s->loops;
        lines(s);
        if (block(s, &st->body)) return -1;
        if (st->kind == LOOP) --s->loops;
        else {
            const char *end = s->p;
            take(s, ';');
            lines(s);
            if (consume(s, "else")) {
                lines(s);
                if (block(s, &st->otherwise)) return -1;
            } else s->p = end;
        }
        return 0;
    }
    if (consume(s, "break")) { st->kind = BREAK; return s->loops ? 0 : -1; }
    if (consume(s, "continue")) { st->kind = CONTINUE; return s->loops ? 0 : -1; }
    if (consume(s, "next")) { st->kind = NEXT; return s->clause == AWK_CLAUSE_MAIN ? 0 : -1; }
    if (consume(s, "exit")) {
        st->kind = EXIT;
        if (!boundary(s) && !(st->expr = expression(s, 2))) return -1;
        return 0;
    }
    if (keyword(s, "printf") || keyword(s, "print")) {
        st->kind = consume(s, "printf") ? PRINTF : PRINT;
        if (st->kind == PRINT) s->p += 5;
        if (boundary(s)) return st->kind == PRINT ? 0 : -1;
        int wrapped = st->kind == PRINTF && take(s, '(');
        AwkExpression **arg = &st->expr;
        do {
            lines(s);
            if (!(*arg = expression(s, 2))) return -1;
            arg = &(*arg)->next;
        } while (take(s, ','));
        if (wrapped && !take(s, ')')) return -1;
        return st->kind == PRINTF && st->expr->op == LITERAL ? prepare_format(s, st) : 0;
    }
    st->kind = EXPR;
    st->expr = expression(s, 1);
    return st->expr ? 0 : -1;
}

static int block(Parser *s, AwkStatement **out) {
    if (++s->depth > AWK_MAX_DEPTH) return -1;
    int braces = take(s, '{');
    for (;;) {
        lines(s);
        if (braces && take(s, '}')) break;
        if (take(s, ';')) {
            if (!braces) break;
            continue;
        }
        AwkStatement *st = allocate(s, sizeof(*st));
        if (!st || statement(s, st)) return -1;
        *out = st;
        out = &st->next;
        if (!braces) break;
        if (!boundary(s) && st->kind != LOOP && st->kind != IF) return -1;
    }
    --s->depth;
    return 0;
}

int parse_program(const char *text, AwkProgram *program, AwkState *state) {
    Parser parser = {text, text + rt_strlen(text), program, state, 0, 0, AWK_CLAUSE_MAIN};
    Parser *s = &parser;
    AwkClause **tails[3] = {&program->clauses[0], &program->clauses[1], &program->clauses[2]};
    for (;;) {
        lines(s);
        if (!*s->p) break;
        if (take(s, ';')) continue;
        AwkClause *clause = allocate(s, sizeof(*clause));
        if (!clause) return -1;
        s->clause = consume(s, "BEGIN") ? AWK_CLAUSE_BEGIN :
                    consume(s, "END") ? AWK_CLAUSE_END : AWK_CLAUSE_MAIN;
        if (s->clause != AWK_CLAUSE_MAIN) lines(s);
        else if (*s->p != '{' && !keyword(s, "print") && !keyword(s, "printf")) {
            clause->condition = expression(s, 1);
            if (!clause->condition) return -1;
        }
        if (*s->p == '{' || keyword(s, "print") || keyword(s, "printf") ||
            (s->clause != AWK_CLAUSE_MAIN && *s->p)) {
            if (block(s, &clause->body)) return -1;
        } else if (clause->condition && boundary(s) && *s->p != '}') {
            clause->body = allocate(s, sizeof(*clause->body));
            if (!clause->body) return -1;
            int op = clause->condition->op;
            if (op == '=' || (op >= ADD_ASSIGN && op <= MOD_ASSIGN)) {
                clause->body->kind = EXPR;
                clause->body->expr = clause->condition;
                clause->condition = 0;
            } else clause->body->kind = PRINT;
        } else return -1;
        *tails[s->clause] = clause;
        tails[s->clause] = &clause->next;
    }
    const AwkClause *main = program->clauses[AWK_CLAUSE_MAIN];
    if (main && !main->condition && !main->next && main->body && !main->body->next &&
        main->body->kind == PRINT) program->simple_print = main->body;
    return main || program->clauses[AWK_CLAUSE_BEGIN] || program->clauses[AWK_CLAUSE_END] ? 0 : -1;
}
