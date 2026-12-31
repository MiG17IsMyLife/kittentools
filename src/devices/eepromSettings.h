#include <stddef.h>
#include <stdio.h>

typedef struct
{
    uint32_t m_Crc;
    uint8_t Rsv04[10];
    uint8_t m_Region;
    char m_strSerialId[17];
} AM_SYSDATAwH_STATIC, *PAM_SYSDATAwH_STATIC;

// amSysData_InitStatic in ID4 and ID5: region byte at 0x0E, serial from 0x0F, 0x20 bytes in all
_Static_assert(offsetof(AM_SYSDATAwH_STATIC, m_Region) == 0x0E, "region offset");
_Static_assert(offsetof(AM_SYSDATAwH_STATIC, m_strSerialId) == 0x0F, "serial offset");
_Static_assert(sizeof(AM_SYSDATAwH_STATIC) == 0x20, "static size");

// amCreditIsValidConfig in ID4 and ID5 gives the ranges
typedef struct
{
    // 9-99
    uint8_t MaxCredit;
    // 1-99
    uint8_t MaxService;
    // 1-4
    uint8_t Players;
    // 0 = Common, 1 = Individual
    uint8_t ChuteType;
    // 0 = Common, 1 = Individual
    uint8_t ServiceType;
    uint8_t Rsv05;
    // 0-1
    uint8_t Preset;
    // 0 = Normal, 1 = Freeplay
    uint8_t Operation;
    // 1-9
    uint8_t CoinRate[2];
    // 0, 2-9
    uint8_t BonusAdder;
    // 1-9
    uint8_t CreditRate;
    // 1-9
    uint8_t Cost[8];
    uint8_t Rsv14[12];
} AM_CREDIT_CONFIG, *PAM_CREDIT_CONFIG;

typedef struct
{
    uint32_t m_Crc;
    uint8_t Rsv04[28];
    AM_CREDIT_CONFIG m_Config;
} AM_SYSDATAwH_CREDIT, *PAM_SYSDATAwH_CREDIT;

_Static_assert(sizeof(AM_CREDIT_CONFIG) == 0x20, "credit config size");
_Static_assert(offsetof(AM_SYSDATAwH_CREDIT, m_Config) == 0x20, "credit config offset");
_Static_assert(offsetof(AM_SYSDATAwH_CREDIT, m_Config.Operation) == 0x27, "operation offset");
_Static_assert(offsetof(AM_SYSDATAwH_CREDIT, m_Config.Cost) == 0x2C, "cost offset");
_Static_assert(sizeof(AM_SYSDATAwH_CREDIT) == 0x40, "credit size");


typedef struct {
    uint32_t m_Flag;
    uint32_t m_IpAddress;
    uint32_t m_SubnetMask;
    uint32_t m_Gateway;
    uint32_t m_PrimaryDns;
    uint32_t m_SecondaryDns;
} AM_SYSDATA_NETWORK_IF, * PAM_SYSDATA_NETWORK_IF;

typedef struct {
    uint32_t m_Crc;
    uint8_t Rsv04[4];
    AM_SYSDATA_NETWORK_IF m_Eth;
} AM_SYSDATAwH_NETWORK, * PAM_SYSDATAwH_NETWORK;

typedef AM_SYSDATAwH_NETWORK AM_SYSDATAwH_NETWORK_ETH0;
typedef AM_SYSDATAwH_NETWORK AM_SYSDATAwH_NETWORK_ETH1;

typedef struct
{
    uint16_t offset;
    uint16_t size;
} EepromOffsets;

#define AM_SYSDATAwH_STATIC_REG 0x000
#define AM_SYSDATAwH_STATIC_DUP 0x200
#define AM_SYSDATAwH_CREDIT_REG 0x100
#define AM_SYSDATAwH_CREDIT_DUP 0x300
#define AM_SYSDATAwH_NETWORK_ETH0_REG 0x0B0
#define AM_SYSDATAwH_NETWORK_ETH0_DUP 0x2B0
#define AM_SYSDATAwH_NETWORK_ETH1_REG 0x0D0
#define AM_SYSDATAwH_NETWORK_ETH1_DUP 0x2D0

int eepromSettingsInit();