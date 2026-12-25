/* Appending to a JSON text in a fixed buffer. Private to this component. */
#pragma once
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>

/* Writes at json + used and returns the new length. A text that does not fit is cut at the end of the buffer, and
 * whatever is appended after it is dropped: the length never passes size - 1. */
__attribute__((format(printf, 4, 5)))
static inline size_t json_append(char *json, size_t size, size_t used, const char *format, ...)
{
    if (used >= size) {
        return used;
    }
    va_list args;
    va_start(args, format);
    const int n = vsnprintf(json + used, size - used, format, args);
    va_end(args);
    if (n < 0) {
        json[used] = '\0';
        return used;
    }
    return (size_t)n < size - used ? used + (size_t)n : size - 1;
}
