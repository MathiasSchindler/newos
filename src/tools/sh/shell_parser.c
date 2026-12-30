#include "shell_shared.h"

enum { END = SH_HERE + 1, NL, SEMI, DSEMI, PIPE, AMP, AND, OR, LP, RP };
typedef struct {
    const char *p;
    ShProgram *program;
    ShWord *docs, **tail;
    char *word;
    int token, fd, error;
    unsigned int depth;
} Parser;

/* Skip nested syntax without evaluating it. The same boundaries are used
   when expanding the selected branches later. */
const char *sh_balanced(const char *open, unsigned int depth) {
    if (depth >= SH_MAX_DEPTH) return 0;
    char end = *open == '(' ? ')' : *open == '{' ? '}' : *open;
    const char *p = open + 1;
    while (*p && *p != end) {
        if (end != '\'' && *p == '\\' && p[1]) p += 2;
        else if (end != '\'' && *p == '$' && (p[1] == '(' || p[1] == '{')) {
            p = sh_balanced(p + 1, depth + 1U);
            if (!p) return 0;
        } else if ((end == ')' || end == '}') && (*p == '\'' || *p == '"' || (*p == '(' && end == ')'))) {
            p = sh_balanced(p, depth + 1U);
            if (!p) return 0;
        } else ++p;
    }
    return *p ? p + 1 : 0;
}

static void fail(Parser *s) {
    if (!s->error) s->error = s->token == END ? -2 : -1;
    s->token = END;
}

static void *alloc(Parser *s, size_t n) {
    void *p = rt_arena_alloc(&s->program->arena, n);
    if (!p) {
        s->error = -1;
        s->token = END;
    }
    return p;
}

static char *copy(Parser *s, const char *begin, const char *end) {
    size_t n = (size_t)(end - begin);
    char *text = alloc(s, n + 1U);
    if (text) { memcpy(text, begin, n); text[n] = 0; }
    return text;
}

static size_t space(const char *p) {
    if ((unsigned char)*p < 128U) return *p != '\n' && tool_ascii_is_space(*p);
    size_t n = 0, len = 1;
    unsigned int cp;
    while (len < 4U && p[len]) ++len;
    return !rt_utf8_decode(p, len, &n, &cp) && rt_unicode_is_space(cp) ? n : 0;
}

static int documents(Parser *s) {
    for (ShWord *doc = s->docs; doc; doc = doc->next_doc) {
        const char *start = s->p;
        const char *tag = doc->text;
        size_t n = rt_strlen(tag);
        if (n >= 2U && (*tag == '\'' || *tag == '"') && tag[n - 1U] == *tag) {
            ++tag;
            n -= 2U;
        }
        for (;;) {
            if (!*s->p) return -2;
            const char *line = s->p;
            while (*s->p && *s->p != '\n') ++s->p;
            size_t length = (size_t)(s->p - line);
            if (length && line[length - 1U] == '\r') --length;
            if (*s->p) ++s->p;
            if (length == n && !memcmp(line, tag, n)) {
                doc->here = copy(s, start, line);
                if (!doc->here) return -1;
                break;
            }
        }
    }
    s->docs = 0;
    s->tail = &s->docs;
    return 0;
}

static void next(Parser *s) {
    s->token = END;
    if (s->error) return;
    const char *p = s->p;
    for (;;) {
        size_t n = space(p);
        if (n) p += n;
        else if (*p == '\\' && p[1] == '\n') {
            p += 2;
            if (!*p) { s->error = -2; return; }
        } else if (*p == '#') {
            while (*p && *p != '\n') ++p;
        } else break;
    }
    if (!*p) { if (s->docs) s->error = -2; return; }
    s->fd = -1;
    if (tool_ascii_is_digit(*p) && (p[1] == '<' || p[1] == '>')) {
        s->fd = *p++ - '0';
        if (s->fd > 2) { s->error = -1; return; }
    }
    char c = *p++;
    if (c == '\n') {
        s->p = p;
        s->token = NL;
        if (s->docs && (s->error = documents(s))) s->token = END;
        return;
    }
    if (c == '(') s->token = LP;
    else if (c == ')') s->token = RP;
    else if (c == ';' || c == '|' || c == '&') {
        int twice = *p == c;
        p += twice;
        s->token = c == ';' ? (twice ? DSEMI : SEMI) : c == '|' ? (twice ? OR : PIPE) : (twice ? AND : AMP);
    } else if (c == '<' || c == '>') {
        if (s->fd < 0) s->fd = c == '>';
        if (*p == '&') { ++p; s->token = SH_DUP; }
        else if (*p == c) { ++p; s->token = c == '<' ? SH_HERE : SH_APPEND; }
        else s->token = c == '<' ? SH_IN : SH_OUT;
    } else {
        const char *begin = --p;
        while (*p && *p != '\n' && !space(p) && !tool_contains_char(";&|<>()", *p)) {
            if (*p == '\\') {
                if (!p[1] || (p[1] == '\n' && !p[2])) { s->error = -2; return; }
                p += 2;
            } else if (*p == '\'' || *p == '"' || (*p == '$' && (p[1] == '(' || p[1] == '{'))) {
                p = sh_balanced(p + (*p == '$'), 0);
                if (!p) { s->error = -2; return; }
            } else ++p;
        }
        s->token = SH_WORD;
        s->word = copy(s, begin, p);
    }
    s->p = p;
}

static int is(Parser *s, const char *word) {
    return s->token == SH_WORD && !rt_strcmp(s->word, word);
}

static int take(Parser *s, const char *word) {
    if (!is(s, word)) return 0;
    next(s);
    return 1;
}

static void lines(Parser *s) {
    while (s->token == NL) next(s);
}

static ShNode *node(Parser *s, int type) {
    ShNode *n = alloc(s, sizeof(*n));
    if (n) {
        *n = (ShNode){0};
        n->type = type;
        n->owner = s->program;
    }
    return n;
}

static ShWord *word(Parser *s) {
    ShWord *w = alloc(s, sizeof(*w));
    if (!w) return 0;
    *w = (ShWord){0};
    w->type = s->token;
    w->fd = s->fd;
    if (w->type != SH_WORD) next(s);
    if (s->token != SH_WORD) { fail(s); return 0; }
    w->text = s->word;
    if (w->type == SH_HERE) {
        *s->tail = w;
        s->tail = &w->next_doc;
    }
    next(s);
    return w;
}

static ShNode *list(Parser *s);

static int valid_name(const char *p) {
    if (!sh_is_name_start_char(*p)) return 0;
    while (*++p) if (!sh_is_name_char(*p)) return 0;
    return 1;
}

static int stopped(Parser *s) {
    return s->token == END || s->token == RP || s->token == DSEMI ||
           is(s, "}") || is(s, "then") || is(s, "else") || is(s, "elif") || is(s, "fi") ||
           is(s, "do") || is(s, "done") || is(s, "esac");
}

static ShNode *command(Parser *s) {
    ShNode *n = node(s, SH_SIMPLE);
    if (!n) return 0;
    if (take(s, "if")) {
        ShNode *branch = n;
        for (;;) {
            branch->type = SH_IF;
            branch->condition = list(s);
            if (!branch->condition || !take(s, "then")) goto bad;
            branch->body = list(s);
            if (!branch->body) goto bad;
            if (!take(s, "elif")) break;
            branch->other = node(s, SH_IF);
            if (!(branch = branch->other)) return 0;
        }
        if (take(s, "else")) {
            branch->other = list(s);
            if (!branch->other) goto bad;
        }
        if (!take(s, "fi")) goto bad;
    } else if (is(s, "while") || is(s, "for")) {
        if (take(s, "while")) {
            n->type = SH_WHILE;
            n->condition = list(s);
            if (!n->condition) goto bad;
        } else {
            n->type = SH_FOR;
            next(s);
            if (s->token != SH_WORD || !valid_name(s->word)) goto bad;
            n->name = s->word;
            next(s);
            lines(s);
            if (take(s, "in")) {
                n->condition = node(s, SH_SIMPLE);
                if (!n->condition) return 0;
                ShWord **tail = &n->condition->words;
                while (s->token == SH_WORD) {
                    if (!(*tail = word(s))) return 0;
                    tail = &(*tail)->next;
                }
                if (s->token != SEMI && s->token != NL) goto bad;
            }
            if (s->token == SEMI) next(s);
            lines(s);
        }
        if (!take(s, "do")) goto bad;
        n->body = list(s);
        if (!n->body || !take(s, "done")) goto bad;
    } else if (take(s, "case")) {
        n->type = SH_CASE;
        if (s->token != SH_WORD) goto bad;
        n->name = s->word;
        next(s);
        lines(s);
        if (!take(s, "in")) goto bad;
        lines(s);
        ShNode **tail = &n->body;
        while (!is(s, "esac")) {
            ShNode *arm = node(s, SH_CASE);
            if (!arm) return 0;
            *tail = arm;
            tail = &arm->next;
            if (s->token == LP) next(s);
            ShWord **patterns = &arm->words;
            for (;;) {
                if (s->token != SH_WORD || !(*patterns = word(s))) goto bad;
                patterns = &(*patterns)->next;
                if (s->token != PIPE) break;
                next(s);
            }
            if (s->token != RP) goto bad;
            next(s);
            arm->body = list(s);
            if (s->token != DSEMI) break;
            next(s);
            lines(s);
        }
        if (!take(s, "esac")) goto bad;
    } else if (s->token == LP || is(s, "{")) {
        n->type = s->token == LP ? SH_SUB : SH_BRACE;
        next(s);
        n->body = list(s);
        if (!n->body || !(n->type == SH_SUB ? s->token == RP : is(s, "}"))) goto bad;
        next(s);
    } else {
        ShWord **tail = &n->words;
        while (s->token <= SH_HERE) {
            ShWord *w = word(s);
            if (!w) return 0;
            if (!n->words && w->type == SH_WORD && s->token == LP && valid_name(w->text)) {
                n->type = SH_DEFINE;
                n->name = w->text;
                next(s);
                if (s->token != RP) goto bad;
                next(s);
                lines(s);
                if (!take(s, "{")) goto bad;
                n->body = list(s);
                if (!n->body || !take(s, "}")) goto bad;
                return n;
            }
            *tail = w;
            tail = &w->next;
        }
        if (!n->words) goto bad;
        return n;
    }
    ShWord **redirect = &n->words;
    while (*redirect) redirect = &(*redirect)->next;
    while (s->token > SH_WORD && s->token <= SH_HERE) {
        if (!(*redirect = word(s))) return 0;
        redirect = &(*redirect)->next;
    }
    return n;
bad:
    fail(s);
    return 0;
}

static ShNode *list(Parser *s) {
    if (++s->depth > SH_MAX_DEPTH) { fail(s); return 0; }
    ShNode *head = 0, **tail = &head, **chain = tail;
    lines(s);
    while (!stopped(s)) {
        int negate = take(s, "!");
        ShNode *first = command(s);
        if (!first) break;
        first->negate = negate;
        *tail = first;
        tail = &first->next;
        ShNode *last = first;
        while (s->token == PIPE) {
            next(s);
            lines(s);
            last->pipe = command(s);
            if (!(last = last->pipe)) break;
        }
        int t = s->token;
        if (t == RP || t == END || t == DSEMI) break;
        if (t == AND) first->link = SH_AND;
        else if (t == OR) first->link = SH_OR;
        else if (t == AMP) {
            /* '&' backgrounds the complete AND-OR list, not its last stage. */
            if (*chain != first) {
                ShNode *group = node(s, SH_SUB);
                if (!group) break;
                group->body = *chain;
                *chain = group;
                tail = &group->next;
            }
            (*chain)->link = SH_BACKGROUND;
        } else if (t != NL && t != SEMI) { fail(s); break; }
        if (t != AND && t != OR) chain = tail;
        next(s);
        lines(s);
        if ((t == AND || t == OR) && stopped(s)) fail(s);
    }
    --s->depth;
    return head;
}

int sh_parse(ShProgram *program, const char *text) {
    Parser s = {0};
    s.program = program;
    s.p = text;
    s.tail = &s.docs;
    next(&s);
    program->root = list(&s);
    if (s.token != END) fail(&s);
    return s.error;
}
