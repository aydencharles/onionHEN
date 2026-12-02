/* inih -- simple .INI file parser

SPDX-License-Identifier: BSD-3-Clause

Copyright (C) 2009-2020, Ben Hoyt

inih is released under the New BSD license (see LICENSE.txt). Go to the project
home page for more info:

https://github.com/benhoyt/inih

*/

#ifndef INI_H
#define INI_H

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* Make this header file easier to include in C++ code */
#ifdef __cplusplus
extern "C" {
#endif

#define MAX_LINE 256
#define MAX_PAIRS 100

typedef struct {
    char key[MAX_LINE];
    char value[MAX_LINE];
} KeyValue;

typedef struct {
    KeyValue pairs[MAX_PAIRS];
    int count;
} IniParser;

static inline void ini_trim(char* str) {
    if (!str) {
        return;
    }

    size_t start = 0;
    while (str[start] != '\0' && isspace((unsigned char)str[start])) {
        start++;
    }

    size_t len = strlen(str + start);
    while (len > 0 && isspace((unsigned char)str[start + len - 1])) {
        len--;
    }

    if (start > 0 && len > 0) {
        memmove(str, str + start, len);
    }
    str[len] = '\0';
}

static inline void ini_process_line(IniParser* parser, char* section,
                                    size_t section_cap, char* line) {
    ini_trim(line);

    if (line[0] == ';' || line[0] == '#' || line[0] == '\0') {
        return;
    }

    size_t line_len = strlen(line);
    if (line_len >= 2 && line[0] == '[' && line[line_len - 1] == ']') {
        size_t sec_len = line_len - 2;
        if (sec_len >= section_cap) {
            sec_len = section_cap - 1;
        }
        if (sec_len > 0) {
            memcpy(section, line + 1, sec_len);
        }
        section[sec_len] = '\0';
        ini_trim(section);
        return;
    }

    char* delimiter = strchr(line, '=');
    if (!delimiter || parser->count >= MAX_PAIRS) {
        return;
    }

    *delimiter = '\0';
    char* raw_key = line;
    ini_trim(raw_key);
    char* value = delimiter + 1;
    ini_trim(value);

    char full_key[MAX_LINE];
    int key_len = snprintf(full_key, sizeof(full_key), "%s.%s", section, raw_key);
    if (key_len < 0 || (size_t)key_len >= sizeof(full_key)) {
        return;
    }

    KeyValue* pair = &parser->pairs[parser->count];
    snprintf(pair->key, sizeof(pair->key), "%s", full_key);
    snprintf(pair->value, sizeof(pair->value), "%s", value);
    parser->count++;
}

static inline int ini_parser_load(IniParser* parser, const char* filename) {
    if (!parser || !filename) {
        return 0;
    }

    int fd = open(filename, O_RDONLY, 0);
    if (fd < 0) {
        return 0;
    }
    parser->count = 0;

    char io_buf[512];
    char line_buf[MAX_LINE];
    size_t line_len = 0;
    int line_truncated = 0;
    char section[MAX_LINE] = "";

    for (;;) {
        ssize_t bytes_read = read(fd, io_buf, sizeof(io_buf));
        if (bytes_read < 0) {
            if (errno == EINTR) {
                continue;
            }
            close(fd);
            return 0;
        }
        if (bytes_read == 0) {
            break;
        }

        for (ssize_t i = 0; i < bytes_read; i++) {
            unsigned char ch = (unsigned char)io_buf[i];
            if (ch == '\n') {
                if (!line_truncated) {
                    line_buf[line_len] = '\0';
                    ini_process_line(parser, section, sizeof(section), line_buf);
                }
                line_len = 0;
                line_truncated = 0;
            } else if (!line_truncated) {
                if (ch == '\0') {
                    continue;
                }
                if (line_len < sizeof(line_buf) - 1) {
                    line_buf[line_len++] = (char)ch;
                } else {
                    /* Discard overlong lines safely so subsequent entries still parse. */
                    line_truncated = 1;
                }
            }
        }
    }

    if (line_len > 0 && !line_truncated) {
        line_buf[line_len] = '\0';
        ini_process_line(parser, section, sizeof(section), line_buf);
    }

    close(fd);
    return 1;
}

static inline const char* ini_parser_get(IniParser* parser, const char* key, const char* default_value) {
    if (!parser || !key) {
        return default_value;
    }
    for (int i = 0; i < parser->count; i++) {
        if (strcmp(parser->pairs[i].key, key) == 0) {
            return parser->pairs[i].value;
        }
    }
    return default_value;
}

#ifdef __cplusplus
}
#endif

#endif /* INI_H */
