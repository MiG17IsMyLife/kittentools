#include <stdint.h>
#include <stdbool.h>
#define MAX_DEVICE_COUNT 6

typedef enum {
    DEVICE_TYPE_NONE,
    DEVICE_TYPE_BASEBOARD,
    DEVICE_TYPE_EEPROM,
    DEVICE_TYPE_SERIAL0,
    DEVICE_TYPE_SERIAL1,
    DEVICE_TYPE_PCI_CARD_000,
    DEVICE_TYPE_SERIAL2,
    DEVICE_TYPE_SERIAL3
} DeviceTypeNew;

typedef int (*DeviceInitFunc)();
typedef int (*DeviceOpenFunc)(const char *pathname, int flags, int mode);
typedef int (*DeviceCloseFunc)(int fd);
typedef ssize_t (*DeviceReadFunc)(int fd, void *buf, size_t count);
typedef ssize_t (*DeviceWriteFunc)(int fd, const void *buf, size_t count);
typedef int (*DeviceIoctlFunc)(int fd, unsigned long request, void *data);
struct linux_termios;
typedef int (*DeviceSetAttrFunc)(int fd, const struct linux_termios *termios);
typedef bool (*DeviceReadReadyFunc)(int fd);


typedef struct {
    int fd;
    char *mountPoint;
    const char *alternateMountPoint;
    char *redirectPoint;
    uint8_t emulate;                      
    DeviceTypeNew type;             
    const char *name;         
    DeviceInitFunc init;   
    DeviceIoctlFunc ioctl;   
    DeviceReadFunc read;     
    DeviceWriteFunc write;   
    DeviceCloseFunc close;
    DeviceSetAttrFunc setattr;
    DeviceReadReadyFunc readReady;
    void *privateData;         
} DeviceDescriptor;


void InitDevices();
DeviceDescriptor* getDevice(int fd);
DeviceDescriptor* getDeviceByType(DeviceTypeNew type);
int setDeviceFdByType(DeviceTypeNew type, int fd);
int attachDevice(DeviceDescriptor* device);
DeviceDescriptor* getDeviceByPath(const char *path);
