#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <winsock2.h>
#include "../config/config.h"
#include "jvs.h"
#include "../log/log.h"
#include <time.h>

#define SERIAL_STRING Config.sysconf.pcb_serial

#define IOCTL_GET_VERSION_STRING 0x8004BC02
#define IOCTL_SEND_COMMAND 0xC020BC06
#define IOCTL_WAIT_ACK 0xC020BC07

#define BC_CMD_INIT 0x300
#define BC_CMD_SHM 0x400
#define BC_CMD_SYS_INFO_GET 0x120
#define BC_CMD_SYS_FLASH_WRITE 0x180
#define BC_CMD_JVS_SENSE 0x210
#define BC_CMD_JVS_UPDATE 0x220
#define BC_CMD_SRAM_COPY_FROM 0x601
#define BC_CMD_SRAM_COPY_TO 0x600

#define SHARED_MEMORY_SIZE 0x80000

#define TICKET_COUNT 128
#define TICKET_SHIFT 24
#define TICKET_COMMAND_MASK 0x00FFFFFF
#define TICKET_DONE 0x80000000

/* -EFAULT: basebd.ko's status for a ticket with no request behind it. */
#define ACK_STATUS_OK 1
#define ACK_STATUS_FAILED (-14)

#define SYS_INFO_SIZE 0xF0
#define SYS_INFO_SERIAL_OFFSET 0x60
#define SYS_INFO_SERIAL_SIZE 16

typedef struct
{
    uint32_t cmd;
    uint32_t args[7];
} BC_REQ;

typedef struct
{
    uint32_t cmd;
    int32_t status;
    uint32_t results[6];
} BC_RET;

typedef struct
{
    bool pending;
    uint64_t lastUsed;
    BC_RET reply;
} Ticket;

typedef struct
{
    uint32_t *data;
    uint32_t offset;
    uint32_t size;
} readData_t;

typedef struct
{
    uint32_t offset;
    uint32_t *data;
    uint32_t size;
} writeData_t;

static FILE *sram = NULL;

static uint8_t sharedMemory[SHARED_MEMORY_SIZE];
static uint32_t sharedMemoryPosition;

static Ticket tickets[TICKET_COUNT];
static uint64_t ticketClock;

int initBaseboard()
{
    sram = fopen(Config.path.sram_path, "rb+");
    if (sram == NULL)
    {
        sram = fopen(Config.path.sram_path, "w+b");
        if (sram == NULL)
        {
            log_error(plfBoot, "Cannot create sram file.");
            return -1;
        }
    }
    fseek(sram, 0, SEEK_SET);

    if (!Config.path.emulate_jvs)
        log_error(plfJvs, "emulate_jvs is off, but a real JVS board is not supported: there will be no input");

    return 0;
}

static bool sharedMemoryContains(uint32_t address, size_t size)
{
    return address <= SHARED_MEMORY_SIZE && size <= SHARED_MEMORY_SIZE - address;
}

ssize_t baseboardRead(int fd, void *buf, size_t count)
{
    if (!sharedMemoryContains(sharedMemoryPosition, count))
    {
        log_error(plfBoot, "Baseboard read outside the shared memory: %X, %zu bytes", sharedMemoryPosition, count);
        errno = EFAULT;
        return -1;
    }

    memcpy(buf, sharedMemory + sharedMemoryPosition, count);
    sharedMemoryPosition += (uint32_t)count;
    return (ssize_t)count;
}

ssize_t baseboardWrite(int fd, const void *buf, size_t count)
{
    if (!sharedMemoryContains(sharedMemoryPosition, count))
    {
        log_error(plfBoot, "Baseboard write outside the shared memory: %X, %zu bytes", sharedMemoryPosition, count);
        errno = EFAULT;
        return -1;
    }

    memcpy(sharedMemory + sharedMemoryPosition, buf, count);
    sharedMemoryPosition += (uint32_t)count;
    return (ssize_t)count;
}

static bool updateJvs(const BC_REQ *req, BC_RET *reply)
{
    uint32_t sourceAddress = req->args[0];
    uint32_t sourceSize = req->args[1];
    uint32_t replyAddress = req->args[2];
    uint32_t replyCapacity = req->args[3];

    if (!Config.path.emulate_jvs)
        return false;

    if (sourceSize > sizeof(io.m_jvsInData) || !sharedMemoryContains(sourceAddress, sourceSize))
    {
        log_error(plfJvs, "Bad JVS request: address %X, %u bytes", sourceAddress, sourceSize);
        return false;
    }

    int replySize = 0;
    memcpy(io.m_jvsInData, sharedMemory + sourceAddress, sourceSize);
    JvsHandle(&replySize);

    if (replySize < 0 || replySize > JVS_MAX_PACKET_SIZE || (uint32_t)replySize > replyCapacity ||
        !sharedMemoryContains(replyAddress, (size_t)replySize))
    {
        log_error(plfJvs, "JVS reply does not fit: address %X, %d of %u bytes", replyAddress, replySize, replyCapacity);
        return false;
    }

    memcpy(sharedMemory + replyAddress, getOutputBuffer(), (size_t)replySize);
    reply->results[0] = replyAddress;
    reply->results[1] = (uint32_t)replySize;
    return true;
}

/* Only the serial number is known; the other fields stay zero. */
static bool writeSystemInfo(const BC_REQ *req)
{
    uint32_t address = req->args[0];
    uint32_t capacity = req->args[1];

    if (capacity < SYS_INFO_SIZE || !sharedMemoryContains(address, SYS_INFO_SIZE))
    {
        log_error(plfBoot, "Bad system info request: address %X, %u bytes", address, capacity);
        return false;
    }

    uint8_t *info = sharedMemory + address;
    memset(info, 0, SYS_INFO_SIZE);
    memcpy(info + SYS_INFO_SERIAL_OFFSET, SERIAL_STRING, strnlen(SERIAL_STRING, SYS_INFO_SERIAL_SIZE));
    return true;
}

static bool executeCommand(const BC_REQ *req, BC_RET *reply)
{
    switch (req->cmd & TICKET_COMMAND_MASK)
    {
        case BC_CMD_JVS_UPDATE:
            return updateJvs(req, reply);

        case BC_CMD_JVS_SENSE:
            reply->results[0] = (uint32_t)getSenseLine();
            return true;

        case BC_CMD_SYS_INFO_GET:
            return writeSystemInfo(req);

        default:
            log_error(plfBoot, "Unsupported baseboard command %X", req->cmd & TICKET_COMMAND_MASK);
            return false;
    }
}

/* Like basebd.ko: the longest free ticket, or the oldest reply nobody collected. */
static uint32_t takeTicket(void)
{
    uint32_t best = 0;
    for (uint32_t i = 1; i < TICKET_COUNT; i++)
    {
        if (tickets[i].pending != tickets[best].pending)
        {
            if (!tickets[i].pending)
                best = i;
        }
        else if (tickets[i].lastUsed < tickets[best].lastUsed)
            best = i;
    }

    if (tickets[best].pending)
        log_warn(plfBoot, "No free baseboard ticket, dropping the reply to %X", tickets[best].reply.cmd);
    return best;
}

static int processSendCommand(BC_REQ *req)
{
    uint32_t index = takeTicket();
    Ticket *ticket = &tickets[index];

    memset(&ticket->reply, 0, sizeof(ticket->reply));
    ticket->reply.status = executeCommand(req, &ticket->reply) ? ACK_STATUS_OK : ACK_STATUS_FAILED;
    ticket->reply.cmd = TICKET_DONE | index << TICKET_SHIFT | (req->cmd & TICKET_COMMAND_MASK);
    ticket->pending = true;
    ticket->lastUsed = ++ticketClock;

    req->cmd = ticket->reply.cmd;
    return 0;
}

static int processWaitAck(BC_RET *ret)
{
    Ticket *ticket = &tickets[ret->cmd >> TICKET_SHIFT & (TICKET_COUNT - 1)];

    if (!ticket->pending)
    {
        log_error(plfBoot, "No baseboard request behind ticket %X", ret->cmd);
        *ret = (BC_RET){.cmd = ret->cmd | TICKET_DONE, .status = ACK_STATUS_FAILED};
        return 0;
    }

    *ret = ticket->reply;
    ticket->pending = false;
    ticket->lastUsed = ++ticketClock;
    return 0;
}

int baseboardIoctl(int fd, unsigned long request, void *data)
{
    switch (request)
    {

        case IOCTL_GET_VERSION_STRING:
            uint8_t versionData[4] = {0x00, 0x19, 0x20, 0x07};
            memcpy(data, versionData, 4);
            return 0;
            break;

        case BC_CMD_SRAM_COPY_FROM:
            fseek(sram, ((readData_t *)data)->offset, SEEK_SET);
            fread(((readData_t *)data)->data, 1, ((readData_t *)data)->size, sram);
            return 0;
            break;

        case BC_CMD_SRAM_COPY_TO:
            fseek(sram, ((writeData_t *)data)->offset, SEEK_SET);
            fwrite(((writeData_t *)data)->data, 1, ((writeData_t *)data)->size, sram);
            fflush(sram);
            return 0;
            break;

        case IOCTL_SEND_COMMAND:
            return processSendCommand((BC_REQ *)data);

        case IOCTL_WAIT_ACK:
            return processWaitAck((BC_RET *)data);

        case BC_CMD_SHM:
            sharedMemoryPosition = (uint32_t)(uintptr_t)data;
            break;

        case BC_CMD_INIT:
            break;

        default:
            log_error(plfBoot, "Unknown BC_CMD %lX\n", request);
    }

    return 0;
}