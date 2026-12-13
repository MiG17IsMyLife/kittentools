#pragma once

/* Which of the game's framebuffer objects get multisampling. Free of GL and Windows for the tests. */

#include <stdbool.h>
#include <stdint.h>

#define WMMT4_MSAA_COLORS 4

typedef struct {
    uint32_t texture, format, width, height;
} Wmmt4MsaaSurface;

typedef struct {
    Wmmt4MsaaSurface colors[WMMT4_MSAA_COLORS];
    unsigned colorCount;
    Wmmt4MsaaSurface depth;
    /* A renderbuffer, a cube map face or a mipmap level. */
    bool hasOtherAttachment;
} Wmmt4MsaaTarget;

typedef enum {
    WMMT4_MSAA_NONE,
    /* Two or more colors and a depth texture. */
    WMMT4_MSAA_MULTIPLE,
    /* One color and the depth texture of a WMMT4_MSAA_MULTIPLE one. */
    WMMT4_MSAA_ALIAS,
} Wmmt4MsaaKind;

Wmmt4MsaaKind wmmt4_msaa_classify(const Wmmt4MsaaTarget *target, bool depthOfMultiple);
bool wmmt4_msaa_same_target(const Wmmt4MsaaTarget *a, const Wmmt4MsaaTarget *b);

/* -1 unless requested is 0, 2, 4 or 8. A count above the driver's limit becomes the limit. */
int wmmt4_msaa_sample_count(int requested, int driverLimit);
bool wmmt4_msaa_format_has_stencil(uint32_t depthFormat);
