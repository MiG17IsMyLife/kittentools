#include "es1Jvs.h"
#include "devices/device.h"
#include "devices/namcoJvio.h"
#include "log/log.h"

enum { LINUX_TIOCMGET = 0x5415, LINUX_TIOCM_CTS = 0x020 };

static int es1_jvs_ioctl(int fd, unsigned long request, void *data)
{
    if (request == LINUX_TIOCMGET && data)
    {
        /* The ES1 master sees the addressed JVS board on serial CTS. */
        *(int *)data = namcoJvioSense() == 1 ? LINUX_TIOCM_CTS : 0;
        return 0;
    }
    return namcoJvioIoctl(fd, request, data);
}

void es1_jvs_attach(JVS_OPS *inputs)
{
    DeviceDescriptor jvs = {
        .fd = -1,
        .mountPoint = "/dev/tnt0",
        .alternateMountPoint = "/dev/ttyS2",
        .redirectPoint = "NUL",
        .emulate = 1,
        .type = DEVICE_TYPE_SERIAL2,
        .name = "NA-JV",
        .init = namcoJvioReset,
        .ioctl = es1_jvs_ioctl,
        .read = namcoJvioRead,
        .write = namcoJvioWrite,
        .close = namcoJvioClose,
    };
    initJVS(NAMCO_NA_JV);
    getJVSIO()->ops = inputs;
    if (attachDevice(&jvs) == 0)
        log_info(plfJvs, "ES1 JVS on %s: %s", jvs.mountPoint, getJVSIO()->capabilities.name);
    else
        log_error(plfJvs, "ES1: cannot attach JVS on %s", jvs.mountPoint);
}
