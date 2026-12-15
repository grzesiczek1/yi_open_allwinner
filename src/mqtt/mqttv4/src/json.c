/*
 * json.c - minimal JSON parser (see json.h)
 */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "json.h"

#define MAX_DEPTH 32

struct parser {
    const char *s, *p, *line_start;
    int line;
    char *err;
    size_t errlen;
    int failed;
};

static void fail(struct parser *ps, const char *fmt, ...)
{
    va_list ap;
    int n;

    if (ps->failed) return;
    ps->failed = 1;
    n = snprintf(ps->err, ps->errlen, "line %d, column %d: ", ps->line, (int) (ps->p - ps->line_start) + 1);
    if (n < 0 || (size_t) n >= ps->errlen) return;
    va_start(ap, fmt);
    vsnprintf(ps->err + n, ps->errlen - n, fmt, ap);
    va_end(ap);
}

static void skip_ws(struct parser *ps)
{
    for (;;) {
        if (*ps->p == '\n') {
            ps->line++;
            ps->line_start = ++ps->p;
        } else if (*ps->p == ' ' || *ps->p == '\t' || *ps->p == '\r') {
            ps->p++;
        } else {
            return;
        }
    }
}

static struct json *new_node(struct parser *ps, enum json_type t)
{
    struct json *j = calloc(1, sizeof(*j));

    if (!j) {
        fail(ps, "out of memory");
        return NULL;
    }
    j->type = t;
    j->line = ps->line;
    return j;
}

static int hex4(const char *p, unsigned *v)
{
    int i;

    *v = 0;
    for (i = 0; i < 4; i++) {
        char c = p[i];
        *v <<= 4;
        if (c >= '0' && c <= '9') *v |= c - '0';
        else if (c >= 'a' && c <= 'f') *v |= c - 'a' + 10;
        else if (c >= 'A' && c <= 'F') *v |= c - 'A' + 10;
        else return -1;
    }
    return 0;
}

/* String at ps->p (on the opening quote): returns a malloc'ed decoded copy */
static char *parse_string(struct parser *ps)
{
    const char *p = ps->p + 1;
    char *out, *o;
    size_t cap = 0;

    /* the decoded string is never longer than the source */
    while (p[cap] && p[cap] != '"') cap += (p[cap] == '\\' && p[cap + 1]) ? 2 : 1;
    out = o = malloc(cap + 1);
    if (!out) {
        fail(ps, "out of memory");
        return NULL;
    }
    ps->p++;
    for (;;) {
        unsigned char c = *ps->p;
        if (c == '"') {
            ps->p++;
            break;
        }
        if (c == 0 || c == '\n') {
            fail(ps, "unterminated string");
            free(out);
            return NULL;
        }
        if (c < 0x20) {
            fail(ps, "control character in string");
            free(out);
            return NULL;
        }
        if (c != '\\') {
            *o++ = c;
            ps->p++;
            continue;
        }
        ps->p++;
        switch (*ps->p) {
        case '"': *o++ = '"'; break;
        case '\\': *o++ = '\\'; break;
        case '/': *o++ = '/'; break;
        case 'b': *o++ = '\b'; break;
        case 'f': *o++ = '\f'; break;
        case 'n': *o++ = '\n'; break;
        case 'r': *o++ = '\r'; break;
        case 't': *o++ = '\t'; break;
        case 'u': {
            unsigned u, u2;
            if (hex4(ps->p + 1, &u) < 0) {
                fail(ps, "bad \\u escape");
                free(out);
                return NULL;
            }
            ps->p += 4;
            if (u >= 0xD800 && u < 0xDC00 && ps->p[1] == '\\' && ps->p[2] == 'u' &&
                hex4(ps->p + 3, &u2) == 0 && u2 >= 0xDC00 && u2 < 0xE000) {
                u = 0x10000 + ((u - 0xD800) << 10) + (u2 - 0xDC00);
                ps->p += 6;
            }
            /* UTF-8: at most 4 bytes, the escape took at least 6 */
            if (u < 0x80) {
                *o++ = u;
            } else if (u < 0x800) {
                *o++ = 0xC0 | (u >> 6);
                *o++ = 0x80 | (u & 0x3F);
            } else if (u < 0x10000) {
                *o++ = 0xE0 | (u >> 12);
                *o++ = 0x80 | ((u >> 6) & 0x3F);
                *o++ = 0x80 | (u & 0x3F);
            } else {
                *o++ = 0xF0 | (u >> 18);
                *o++ = 0x80 | ((u >> 12) & 0x3F);
                *o++ = 0x80 | ((u >> 6) & 0x3F);
                *o++ = 0x80 | (u & 0x3F);
            }
            break;
        }
        default:
            fail(ps, "bad escape \\%c", *ps->p ? *ps->p : '?');
            free(out);
            return NULL;
        }
        ps->p++;
    }
    *o = 0;
    return out;
}

static struct json *parse_value(struct parser *ps, int depth);

static struct json *parse_container(struct parser *ps, int depth, int object)
{
    struct json *j = new_node(ps, object ? JSON_OBJECT : JSON_ARRAY), **tail;
    char close = object ? '}' : ']';

    if (!j) return NULL;
    tail = &j->child;
    ps->p++;
    skip_ws(ps);
    if (*ps->p == close) {
        ps->p++;
        return j;
    }
    for (;;) {
        char *key = NULL;
        struct json *v;

        skip_ws(ps);
        if (object) {
            if (*ps->p != '"') {
                fail(ps, "expected member name");
                break;
            }
            if (!(key = parse_string(ps))) break;
            skip_ws(ps);
            if (*ps->p != ':') {
                fail(ps, "expected ':' after \"%s\"", key);
                free(key);
                break;
            }
            ps->p++;
        }
        v = parse_value(ps, depth + 1);
        if (!v) {
            free(key);
            break;
        }
        v->key = key;
        *tail = v;
        tail = &v->next;
        skip_ws(ps);
        if (*ps->p == ',') {
            ps->p++;
            continue;
        }
        if (*ps->p == close) {
            ps->p++;
            return j;
        }
        fail(ps, "expected ',' or '%c'", close);
        break;
    }
    json_free(j);
    return NULL;
}

static struct json *parse_value(struct parser *ps, int depth)
{
    struct json *j;
    char *end;

    if (depth > MAX_DEPTH) {
        fail(ps, "nesting too deep");
        return NULL;
    }
    skip_ws(ps);
    switch (*ps->p) {
    case '{':
        return parse_container(ps, depth, 1);
    case '[':
        return parse_container(ps, depth, 0);
    case '"':
        if (!(j = new_node(ps, JSON_STRING))) return NULL;
        if (!(j->string = parse_string(ps))) {
            free(j);
            return NULL;
        }
        return j;
    case 't':
    case 'f':
    case 'n':
        if (!strncmp(ps->p, "true", 4) || !strncmp(ps->p, "false", 5)) {
            if (!(j = new_node(ps, JSON_BOOL))) return NULL;
            j->boolean = (*ps->p == 't');
            ps->p += j->boolean ? 4 : 5;
            return j;
        }
        if (!strncmp(ps->p, "null", 4)) {
            ps->p += 4;
            return new_node(ps, JSON_NULL);
        }
        break;
    default:
        if (*ps->p == '-' || (*ps->p >= '0' && *ps->p <= '9')) {
            if (!(j = new_node(ps, JSON_NUMBER))) return NULL;
            j->number = strtod(ps->p, &end);
            if (end == ps->p) {
                free(j);
                break;
            }
            ps->p = end;
            return j;
        }
    }
    fail(ps, *ps->p ? "unexpected character '%c'" : "unexpected end of file", *ps->p);
    return NULL;
}

struct json *json_parse(const char *text, char *err, size_t errlen)
{
    struct parser ps = { text, text, text, 1, err, errlen, 0 };
    struct json *j;

    if (errlen) err[0] = 0;
    j = parse_value(&ps, 0);
    if (!j) return NULL;
    skip_ws(&ps);
    if (*ps.p) {
        fail(&ps, "unexpected data after the end");
        json_free(j);
        return NULL;
    }
    return j;
}

void json_free(struct json *j)
{
    while (j) {
        struct json *next = j->next;
        json_free(j->child);
        free(j->key);
        free(j->string);
        free(j);
        j = next;
    }
}

struct json *json_get(const struct json *obj, const char *path)
{
    const char *dot;
    struct json *c;
    size_t n;

    while (obj && path && *path) {
        if (obj->type != JSON_OBJECT) return NULL;
        dot = strchr(path, '.');
        n = dot ? (size_t) (dot - path) : strlen(path);
        for (c = obj->child; c; c = c->next)
            if (c->key && strlen(c->key) == n && !strncmp(c->key, path, n)) break;
        if (!c) return NULL;
        if (!dot) return c;
        obj = c;
        path = dot + 1;
    }
    return NULL;
}

const char *json_type_name(enum json_type t)
{
    static const char *names[] = { "null", "boolean", "number", "string", "array", "object" };

    return (t <= JSON_OBJECT) ? names[t] : "?";
}

/* ------------------------------------------------------------------------ */
/* building and writing                                                     */

struct json *json_new(enum json_type t)
{
    struct json *j = calloc(1, sizeof(*j));

    if (j) j->type = t;
    return j;
}

struct json *json_set(struct json *obj, const char *path, enum json_type t)
{
    const char *dot;
    struct json *c, **tail;
    size_t n;

    while (obj && path && *path) {
        if (obj->type != JSON_OBJECT) return NULL;
        dot = strchr(path, '.');
        n = dot ? (size_t) (dot - path) : strlen(path);
        tail = &obj->child;
        for (c = obj->child; c; c = c->next) {
            if (c->key && strlen(c->key) == n && !strncmp(c->key, path, n)) break;
            tail = &c->next;
        }
        if (!c) {                               /* new member at the end */
            c = json_new(dot ? JSON_OBJECT : t);
            if (!c || !(c->key = strndup(path, n))) {
                free(c);
                return NULL;
            }
            *tail = c;
        }
        if (!dot) {
            if (c->type != t) {                 /* replace the value, keep the position */
                json_free(c->child);
                c->child = NULL;
                free(c->string);
                c->string = NULL;
                c->type = t;
            }
            return c;
        }
        if (c->type != JSON_OBJECT) {           /* a value where a section is needed */
            free(c->string);
            c->string = NULL;
            c->type = JSON_OBJECT;
        }
        obj = c;
        path = dot + 1;
    }
    return NULL;
}

static void write_string(FILE *f, const char *s)
{
    fputc('"', f);
    for (; s && *s; s++) {
        unsigned char ch = (unsigned char) *s;

        if (ch == '"' || ch == '\\') fprintf(f, "\\%c", ch);
        else if (ch == '\n') fputs("\\n", f);
        else if (ch == '\t') fputs("\\t", f);
        else if (ch < 0x20) fprintf(f, "\\u%04x", ch);
        else fputc(ch, f);
    }
    fputc('"', f);
}

static void write_value(FILE *f, const struct json *j, int level)
{
    const struct json *c;

    switch (j->type) {
    case JSON_NULL: fputs("null", f); break;
    case JSON_BOOL: fputs(j->boolean ? "true" : "false", f); break;
    case JSON_NUMBER:
        if (j->number == (double) (long long) j->number) fprintf(f, "%lld", (long long) j->number);
        else fprintf(f, "%.10g", j->number);
        break;
    case JSON_STRING: write_string(f, j->string); break;
    case JSON_ARRAY:
    case JSON_OBJECT:
        if (!j->child) {
            fputs(j->type == JSON_OBJECT ? "{}" : "[]", f);
            break;
        }
        fputc(j->type == JSON_OBJECT ? '{' : '[', f);
        for (c = j->child; c; c = c->next) {
            fprintf(f, "\n%*s", 4 * (level + 1), "");
            if (j->type == JSON_OBJECT) {
                write_string(f, c->key);
                fputs(": ", f);
            }
            write_value(f, c, level + 1);
            if (c->next) fputc(',', f);
        }
        fprintf(f, "\n%*s%c", 4 * level, "", j->type == JSON_OBJECT ? '}' : ']');
        break;
    }
}

void json_write(FILE *f, const struct json *j)
{
    write_value(f, j, 0);
    fputc('\n', f);
}
