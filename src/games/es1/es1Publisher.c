#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <wincrypt.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "es1Publisher.h"
#include "log/log.h"

static bool read_publisher_key(const Es1PublisherKey *publisher, unsigned char *publicKey)
{
    FILE *keyring = fopen(publisher->keyringPath, "rb");
    if (!keyring)
    {
        log_error(plfBoot, "ES1: cannot open %s", publisher->keyringPath);
        return false;
    }

    /* Supported keyrings end in a transferable publisher public key. */
    size_t size = publisher->publicKeySize;
    bool readKey = fseek(keyring, -(long)size, SEEK_END) == 0 && fread(publicKey, 1, size, keyring) == size;
    fclose(keyring);

    unsigned char digest[sizeof(publisher->sha256)];
    DWORD digestSize = sizeof(digest);
    bool verified = readKey && CryptHashCertificate2(L"SHA256", 0, NULL, publicKey, (DWORD)size, digest, &digestSize) &&
                    digestSize == sizeof(digest) && memcmp(digest, publisher->sha256, sizeof(digest)) == 0;
    if (!verified)
        log_error(plfBoot, "ES1: publisher key verification failed for %s", publisher->keyringPath);
    return verified;
}

static bool write_registered_key(const Es1PublisherKey *publisher, const unsigned char *publicKey)
{
    char temporary[MAX_PATH];
    if (!GetTempFileNameA("kitten", "es1", 0, temporary))
        return false;

    FILE *output = fopen(temporary, "wb");
    size_t size = publisher->publicKeySize;
    bool written = output && fwrite(publicKey, 1, size, output) == size;
    if (output && fclose(output) != 0)
        written = false;
    if (written && MoveFileExA(temporary, publisher->registeredPath, MOVEFILE_REPLACE_EXISTING))
        return true;

    DeleteFileA(temporary);
    return false;
}

bool es1_register_publisher_key(const Es1PublisherKey *publisher)
{
    size_t size = publisher->publicKeySize;
    if (!size || size > LONG_MAX)
        return false;
    unsigned char *publicKey = malloc(size);
    if (!publicKey)
        return false;

    bool registered = false;
    if (read_publisher_key(publisher, publicKey))
    {
        registered = write_registered_key(publisher, publicKey);
        if (registered)
            log_info(plfBoot, "ES1: registered publisher key from %s", publisher->keyringPath);
        else
            log_error(plfBoot, "ES1: cannot register publisher key in %s", publisher->registeredPath);
    }
    free(publicKey);
    return registered;
}
