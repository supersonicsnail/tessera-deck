#pragma once
/* Hex digits in the console's lines. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* 0-15, or -1. Lowercase only, as image ids and image data are written. */
static inline int hex_digit(char c)
{
    return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
}

/* Reads 2 * len digits of either case (the text must be that long) into out; false at anything else. */
static inline bool hex_decode(const char *text, uint8_t *out, size_t len)
{
    for (size_t i = 0; i < 2 * len; ++i) {
        const char c = text[i];
        const int digit = hex_digit(c >= 'A' && c <= 'F' ? (char)(c - 'A' + 'a') : c);
        if (digit < 0) return false;
        out[i / 2] = (uint8_t)(i % 2 ? out[i / 2] | digit : digit << 4);
    }
    return true;
}
