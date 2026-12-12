#pragma once

#include <stdbool.h>
#include <stddef.h>

typedef struct
{
    const char *keyringPath;
    const char *registeredPath;
    size_t publicKeySize;
    unsigned char sha256[32];
} Es1PublisherKey;

bool es1_register_publisher_key(const Es1PublisherKey *publisher);
