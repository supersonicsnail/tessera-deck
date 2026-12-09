#pragma once
#include <stddef.h>
#include <stdint.h>
typedef struct {
    int type, subtype;
    uint32_t address, size;
    char label[17];
} esp_partition_t;
