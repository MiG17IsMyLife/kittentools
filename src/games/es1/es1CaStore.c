#include <winsock2.h>
#include <windows.h>
#include <wincrypt.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "es1CaStore.h"
#include "hooks/file.h"
#include "log/log.h"

static const char guestDirectory[] = "/etc/ssl/certs/";
static const char hostDirectory[] = "kitten/rootfs/etc/ssl/certs";

enum { MAX_CERTIFICATE_FILE_SIZE = 1 << 20 };

/* PEM names OpenSSL 0.9.8 reads as a certificate (PEM_read_bio_X509_AUX). */
static const char *const certificateLabels[] = {
    "CERTIFICATE",
    "X509 CERTIFICATE",
    "TRUSTED CERTIFICATE",
};

static bool is_decimal_digit(char c)
{
    return c >= '0' && c <= '9';
}

static bool is_lowercase_hex_digit(char c)
{
    return is_decimal_digit(c) || (c >= 'a' && c <= 'f');
}

/*
 * The hash a file name stands for. OpenSSL 0.9.8's hashed directory lookup
 * opens "%08lx.%d", so only eight lowercase hex digits, a dot and a decimal
 * number without leading zeros are ever read.
 */
static bool hash_from_name(const char *name, unsigned long *hash)
{
    for (int i = 0; i < 8; ++i)
        if (!is_lowercase_hex_digit(name[i]))
            return false;
    if (name[8] != '.' || !is_decimal_digit(name[9]))
        return false;
    if (name[9] == '0' && name[10] != '\0')
        return false;
    for (const char *digit = name + 9; *digit; ++digit)
        if (!is_decimal_digit(*digit))
            return false;

    char hex[9];
    memcpy(hex, name, 8);
    hex[8] = '\0';
    *hash = strtoul(hex, NULL, 16);
    return true;
}

/*
 * The size of the DER SEQUENCE at the start of der, or 0. A TRUSTED
 * CERTIFICATE carries trust settings after the certificate itself, so the
 * certificate is only this first SEQUENCE.
 */
static DWORD der_sequence_size(const BYTE *der, DWORD size)
{
    if (size < 2 || der[0] != 0x30)
        return 0;

    DWORD headerSize = 2;
    DWORD contentSize = der[1];
    if (der[1] & 0x80)
    {
        /* Long form: the low bits give how many length bytes follow. */
        DWORD lengthBytes = der[1] & 0x7f;
        if (lengthBytes == 0 || lengthBytes > 3 || headerSize + lengthBytes > size)
            return 0;
        contentSize = 0;
        for (DWORD i = 0; i < lengthBytes; ++i)
            contentSize = (contentSize << 8) | der[headerSize + i];
        headerSize += lengthBytes;
    }

    DWORD total = headerSize + contentSize;
    return total <= size ? total : 0;
}

/*
 * X509_NAME_hash in OpenSSL 0.9.8 (subject_hash_old in OpenSSL 1.0 and
 * later): the first four bytes of the MD5 of the DER subject, little-endian.
 */
static bool subject_hash(const BYTE *der, DWORD size, unsigned long *hash)
{
    DWORD certificateSize = der_sequence_size(der, size);
    if (!certificateSize)
        return false;
    PCCERT_CONTEXT certificate = CertCreateCertificateContext(X509_ASN_ENCODING, der, certificateSize);
    if (!certificate)
        return false;

    BYTE md5[16];
    DWORD md5Size = sizeof(md5);
    const CERT_NAME_BLOB *subject = &certificate->pCertInfo->Subject;
    bool hashed = CryptHashCertificate2(L"MD5", 0, NULL, subject->pbData, subject->cbData, md5, &md5Size) &&
                  md5Size == sizeof(md5);
    CertFreeCertificateContext(certificate);
    if (!hashed)
        return false;

    *hash = (unsigned long)md5[0] | (unsigned long)md5[1] << 8 | (unsigned long)md5[2] << 16 |
            (unsigned long)md5[3] << 24;
    return true;
}

/* The label of a "-----BEGIN <label>-----" line that names a certificate. */
static const char *certificate_label(const char *line)
{
    static const char begin[] = "-----BEGIN ";
    if (strncmp(line, begin, sizeof(begin) - 1) != 0)
        return NULL;
    const char *label = line + sizeof(begin) - 1;
    for (size_t i = 0; i < sizeof(certificateLabels) / sizeof(certificateLabels[0]); ++i)
    {
        size_t length = strlen(certificateLabels[i]);
        if (strncmp(label, certificateLabels[i], length) == 0 && strncmp(label + length, "-----", 5) == 0)
            return certificateLabels[i];
    }
    return NULL;
}

/* The DER bytes of a PEM body, to be freed by the caller, or NULL. */
static BYTE *decode_base64(const char *body, size_t bodySize, DWORD *derSize)
{
    *derSize = 0;
    if (!CryptStringToBinaryA(body, (DWORD)bodySize, CRYPT_STRING_BASE64, NULL, derSize, NULL, NULL))
        return NULL;
    BYTE *der = malloc(*derSize);
    if (der && !CryptStringToBinaryA(body, (DWORD)bodySize, CRYPT_STRING_BASE64, der, derSize, NULL, NULL))
    {
        free(der);
        return NULL;
    }
    return der;
}

/* Reports one certificate whose hash does not lead OpenSSL to this file. */
static void check_certificate(const char *name, int index, const char *body, size_t bodySize)
{
    DWORD derSize;
    BYTE *der = decode_base64(body, bodySize, &derSize);
    if (!der)
    {
        log_warn(plfNetwork, "CA store: %s: certificate %d is not valid base64", name, index);
        return;
    }
    unsigned long hash;
    bool hashed = subject_hash(der, derSize, &hash);
    free(der);
    if (!hashed)
    {
        log_warn(plfNetwork, "CA store: %s: certificate %d is not an X.509 certificate", name, index);
        return;
    }

    unsigned long nameHash;
    if (!hash_from_name(name, &nameHash))
        log_warn(plfNetwork, "CA store: %s is never opened by OpenSSL 0.9.8; name it %08lx.0 "
                 "(or .1, .2 and so on if that name is taken)", name, hash);
    else if (nameHash != hash)
        log_warn(plfNetwork, "CA store: %s: certificate %d has subject hash %08lx, so OpenSSL 0.9.8 "
                 "looks for it as %08lx.0 (or .1, .2 and so on if that name is taken)", name, index, hash, hash);
}

/* The whole of one file in the store as a string, to be freed by the
 * caller, or NULL after reporting why it is not checked. */
static char *read_store_file(const char *name)
{
    char path[MAX_PATH];
    snprintf(path, sizeof(path), "%s/%s", hostDirectory, name);
    FILE *file = fopen(path, "rb");
    if (!file)
    {
        log_warn(plfNetwork, "CA store: cannot read %s", path);
        return NULL;
    }

    /* One byte more than the limit, to tell a full file from a larger one. */
    char *text = malloc(MAX_CERTIFICATE_FILE_SIZE + 1);
    if (!text)
    {
        fclose(file);
        log_warn(plfNetwork, "CA store: %s is not checked (out of memory)", name);
        return NULL;
    }
    size_t size = fread(text, 1, MAX_CERTIFICATE_FILE_SIZE + 1, file);
    fclose(file);
    if (size > MAX_CERTIFICATE_FILE_SIZE)
    {
        free(text);
        log_warn(plfNetwork, "CA store: %s is not checked (larger than %d bytes)", name, MAX_CERTIFICATE_FILE_SIZE);
        return NULL;
    }
    text[size] = '\0';
    return text;
}

/* Checks every PEM certificate in one file and returns how many it holds. */
static int check_file(const char *name)
{
    char *text = read_store_file(name);
    if (!text)
        return 0;

    int count = 0;
    const char *line = text;
    while (line)
    {
        const char *label = certificate_label(line);
        if (label)
        {
            /* The base64 body runs from the line after BEGIN to the END line. */
            const char *beginEnd = strchr(line, '\n');
            const char *body = beginEnd ? beginEnd + 1 : line + strlen(line);
            char end[64];
            snprintf(end, sizeof(end), "-----END %s-----", label);
            const char *footer = strstr(body, end);
            if (!footer)
            {
                log_warn(plfNetwork, "CA store: %s: certificate %d has no \"%s\" line", name, count + 1, end);
                break;
            }
            ++count;
            check_certificate(name, count, body, (size_t)(footer - body));
            line = footer;
        }
        const char *newline = strchr(line, '\n');
        line = newline ? newline + 1 : NULL;
    }
    free(text);

    if (!count)
        log_warn(plfNetwork, "CA store: %s holds no PEM certificate (OpenSSL 0.9.8 reads this store as PEM)", name);
    return count;
}

void es1_map_ca_store(void)
{
    if (!file_map_directory(guestDirectory, hostDirectory))
    {
        log_error(plfNetwork, "CA store: cannot serve %s from %s", guestDirectory, hostDirectory);
        return;
    }

    char pattern[MAX_PATH];
    snprintf(pattern, sizeof(pattern), "%s/*", hostDirectory);
    WIN32_FIND_DATAA entry;
    HANDLE find = FindFirstFileA(pattern, &entry);
    if (find == INVALID_HANDLE_VALUE)
    {
        log_info(plfNetwork, "CA store: %s/ does not exist, so %s is empty; HTTPS that relies on the "
                 "cabinet's CA store (Mucha) fails its certificate check", hostDirectory, guestDirectory);
        return;
    }

    int files = 0;
    int certificates = 0;
    do
    {
        if (entry.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
            continue;
        ++files;
        certificates += check_file(entry.cFileName);
    } while (FindNextFileA(find, &entry));
    FindClose(find);

    log_info(plfNetwork, "CA store: %s is served from %s/ (%d certificates in %d files)",
             guestDirectory, hostDirectory, certificates, files);
}
