#pragma once

#include <stdint.h>

typedef enum {
    WMMT4_JPN,
    WMMT4_CHN,
    WMMT4_EXP
} wmmt4Client;

typedef struct {
    uint32_t crc;
    const char *name;
    wmmt4Client client;
} wmmt4Version;

const wmmt4Version *wmmt4_get_version(uint32_t crc);