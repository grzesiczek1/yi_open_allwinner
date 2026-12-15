/*
 * json.h - minimal JSON parser (RFC 8259: objects, arrays, strings, numbers, true/false/null)
 *
 * The whole document is parsed into a tree of nodes; strings are decoded
 * (\uXXXX to UTF-8). Enough for the configuration file of avd.
 */
#ifndef JSON_H
#define JSON_H

#include <stddef.h>
#include <stdio.h>

enum json_type { JSON_NULL, JSON_BOOL, JSON_NUMBER, JSON_STRING, JSON_ARRAY, JSON_OBJECT };

struct json {
    enum json_type type;
    char *key;                  /* member name when the parent is an object */
    int line;                   /* line of the value in the source (for messages) */
    int boolean;
    double number;
    char *string;
    struct json *child;         /* first element / member */
    struct json *next;          /* next sibling */
};

/* Parse text; NULL on error, with a message ("line L, column C: ...") in err */
struct json *json_parse(const char *text, char *err, size_t errlen);
void json_free(struct json *j);

/* Member of an object by name, or by dotted path ("video.fps"); NULL if missing */
struct json *json_get(const struct json *obj, const char *path);
const char *json_type_name(enum json_type t);

/* New empty node (free with json_free) */
struct json *json_new(enum json_type t);
/*
 * Member at a dotted path of obj, created (with its sections) if missing and
 * turned into type t (children/string dropped) if it has another type. The
 * caller sets boolean/number/string. NULL on errors.
 */
struct json *json_set(struct json *obj, const char *path, enum json_type t);
/* Write the tree as indented JSON (4 spaces), with a final newline */
void json_write(FILE *f, const struct json *j);

#endif
