#include <string.h>
#include "wmmt4MsaaTargets.h"

#define GL_DEPTH_STENCIL 0x84F9
#define GL_DEPTH24_STENCIL8 0x88F0
#define GL_DEPTH32F_STENCIL8 0x8CAD

static bool same_size(const Wmmt4MsaaSurface *a, const Wmmt4MsaaSurface *b)
{
    return a->width == b->width && a->height == b->height;
}

Wmmt4MsaaKind wmmt4_msaa_classify(const Wmmt4MsaaTarget *target, bool depthOfMultiple)
{
    if (target->hasOtherAttachment || !target->colorCount || !target->depth.texture)
        return WMMT4_MSAA_NONE;
    for (unsigned i = 0; i < target->colorCount; i++)
        if (!same_size(&target->colors[i], &target->depth))
            return WMMT4_MSAA_NONE;
    if (target->colorCount >= 2)
        return WMMT4_MSAA_MULTIPLE;
    return depthOfMultiple ? WMMT4_MSAA_ALIAS : WMMT4_MSAA_NONE;
}

static bool same_surface(const Wmmt4MsaaSurface *a, const Wmmt4MsaaSurface *b)
{
    return a->texture == b->texture && a->format == b->format && same_size(a, b);
}

bool wmmt4_msaa_same_target(const Wmmt4MsaaTarget *a, const Wmmt4MsaaTarget *b)
{
    if (a->colorCount != b->colorCount || a->hasOtherAttachment != b->hasOtherAttachment ||
        !same_surface(&a->depth, &b->depth))
        return false;
    for (unsigned i = 0; i < a->colorCount; i++)
        if (!same_surface(&a->colors[i], &b->colors[i]))
            return false;
    return true;
}

int wmmt4_msaa_sample_count(int requested, int driverLimit)
{
    if (requested != 0 && requested != 2 && requested != 4 && requested != 8)
        return -1;
    if (requested > driverLimit)
        return driverLimit >= 2 ? driverLimit : 0;
    return requested;
}

bool wmmt4_msaa_format_has_stencil(uint32_t depthFormat)
{
    return depthFormat == GL_DEPTH_STENCIL || depthFormat == GL_DEPTH24_STENCIL8 || depthFormat == GL_DEPTH32F_STENCIL8;
}
