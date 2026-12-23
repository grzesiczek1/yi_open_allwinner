/*
 * MIT License
 *
 * Copyright (c) 2026 roleo
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in all
 * copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
 * SOFTWARE.
 */

/**
 * @file json.h
 * @brief Minimal JSON parser (RFC 8259: objects, arrays, strings, numbers, true/false/null).
 *
 * The whole document is parsed into a tree of nodes; strings are decoded
 * (\\uXXXX to UTF-8). Enough for the configuration file of avd.
 */

#ifndef JSON_H
#define JSON_H

#include <stddef.h>
#include <stdio.h>

/** @brief Type of a JSON value. */
enum json_type { JSON_NULL, JSON_BOOL, JSON_NUMBER, JSON_STRING, JSON_ARRAY, JSON_OBJECT };

/** @brief A node of the tree: one JSON value. */
struct json {
    enum json_type type;        /**< type of the value */
    char *key;                  /**< member name when the parent is an object */
    int line;                   /**< line of the value in the source (for messages) */
    int boolean;                /**< JSON_BOOL: the value */
    double number;              /**< JSON_NUMBER: the value */
    char *string;               /**< JSON_STRING: the decoded value */
    struct json *child;         /**< first element / member */
    struct json *next;          /**< next sibling */
};

/**
 * @brief Parse text.
 * @param text   JSON document, 0 terminated
 * @param err    receives the error message ("line L, column C: ...")
 * @param errlen size of err
 * @return the tree (free with json_free()), or NULL on error
 */
struct json *json_parse(const char *text, char *err, size_t errlen);
/**
 * @brief Free a node, its children and its following siblings.
 * @param j node (NULL is allowed)
 */
void json_free(struct json *j);

/**
 * @brief Member of an object by name, or by dotted path ("video.fps").
 * @param obj  object
 * @param path name or dotted path
 * @return the member, or NULL if missing (or a step is not an object)
 */
struct json *json_get(const struct json *obj, const char *path);
/**
 * @brief Name of a type, for messages.
 * @param t type
 * @return "null", "boolean", "number", "string", "array", "object", or "?"
 */
const char *json_type_name(enum json_type t);

/**
 * @brief New empty node (free with json_free()).
 * @param t type of the node
 * @return the node, or NULL if out of memory
 */
struct json *json_new(enum json_type t);
/**
 * @brief Member at a dotted path of obj, created if missing.
 *
 * Missing members are created (with their sections) at the end of their
 * object; an existing member is turned into type t (children/string dropped)
 * if it has another type, keeping its position. The caller sets
 * boolean/number/string.
 *
 * @param obj  object
 * @param path dotted path
 * @param t    type of the member
 * @return the member, or NULL on errors
 */
struct json *json_set(struct json *obj, const char *path, enum json_type t);
/**
 * @brief Write the tree as indented JSON (4 spaces), with a final newline.
 * @param f output
 * @param j root of the tree
 */
void json_write(FILE *f, const struct json *j);

#endif
