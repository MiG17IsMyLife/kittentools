#include "../config/config.h"
#include "../log/log.h"
#include "network.h"
#include <stdlib.h>
#include <string.h>
#include <winsock2.h>
#include <ws2tcpip.h>


netFunc g_netFunc = {0};

enum { DNS_NAME_CAPACITY = 256 };

typedef struct
{
    char from[DNS_NAME_CAPACITY];
    char to[DNS_NAME_CAPACITY];
} DnsRedirect;

static DnsRedirect *dnsRedirects;
static size_t dnsRedirectCount;

bool dns_hook_add(const char *from, const char *to)
{
    size_t fromLength = strlen(from) + 1;
    size_t toLength = strlen(to) + 1;
    if (fromLength > DNS_NAME_CAPACITY || toLength > DNS_NAME_CAPACITY)
        return false;

    DnsRedirect *redirects = realloc(dnsRedirects, (dnsRedirectCount + 1) * sizeof(*redirects));
    if (!redirects)
        return false;

    dnsRedirects = redirects;
    DnsRedirect *entry = &redirects[dnsRedirectCount++];
    memcpy(entry->from, from, fromLength);
    memcpy(entry->to, to, toLength);
    return true;
}

void InitNetworkBridge(netFunc *netFunc)
{
    g_netFunc = *netFunc;
    log_debug(plfBoot, "Game specific network functions initialized.");
}


void dns_entry_init(void)
{
    const struct { const char *from, *to; } redirects[] = {
        {"tenporouter.loc", Config.network.router},
        {"bbrouter.loc", Config.network.router},
        {"naominet.jp", Config.network.redirect},
        {"sc.naominet.jp", Config.network.redirect},
        {"ib.naominet.jp", Config.network.redirect},
    };
    for (size_t i = 0; i < sizeof(redirects) / sizeof(redirects[0]); ++i) {
        if (!dns_hook_add(redirects[i].from, redirects[i].to))
            return;
    }
}

static bool match_domain(const char *target, const char *pattern)
{
    if (strcmp(pattern, target) == 0)
    {
        return true;
    }

    int pattern_ptr_index = 0;
    int target_ptr_index = 0;

    while (pattern[pattern_ptr_index] != '\0' && target[target_ptr_index] != '\0')
    {
        if (pattern[pattern_ptr_index] == '*')
        {
            pattern_ptr_index++; // Check next character for wildcard match.

            while (pattern[pattern_ptr_index] != target[target_ptr_index])
            {
                target_ptr_index++;

                if (target[target_ptr_index] == '\0')
                    return false;
            }
        }
        else if (pattern[pattern_ptr_index] != target[target_ptr_index])
        {
            return false;
        }
        else
        {
            pattern_ptr_index++;
            target_ptr_index++;
        }
    }

    return pattern[pattern_ptr_index] == '\0' && target[target_ptr_index] == '\0';
}

const char *dns_hook_resolve(const char *name, bool followRedirects)
{
    if (!name)
        return NULL;

    for (size_t i = 0; i < dnsRedirectCount; ++i) {
        const DnsRedirect *entry = &dnsRedirects[i];
        if (!match_domain(name, entry->from))
            continue;
        if (!followRedirects)
            return entry->to;
        log_debug(plfNetwork, "[DNS] Redirect: %s -> %s", entry->from, entry->to);
        name = entry->to;
    }
    return name;
}

int handleNetworkIoctl(int fd, unsigned long request, void *argp)
{
    uint32_t host_addr = getNetHostAddr();
    uint32_t net_mask = getNetHostMask();
    struct ifreq {
        char ifr_name[16]; 
        union {
            struct sockaddr ifr_addr;      
            struct sockaddr ifr_netmask;   
            struct sockaddr ifr_broadaddr;
            short ifr_flags;             
            int ifr_ifindex;
        } ifr_ifru;
    };
    
    #define ifr_addr ifr_ifru.ifr_addr
    #define ifr_netmask ifr_ifru.ifr_netmask
    #define ifr_flags ifr_ifru.ifr_flags
    
    struct ifreq *ifr = (struct ifreq *)argp;
    
    switch (request) {
        case SIOCGIFFLAGS:
            ifr->ifr_flags = 0x0043; // IFF_UP | IFF_RUNNING | IFF_BROADCAST
            break;
            
        case SIOCGIFADDR:
            {
                if (host_addr)
                {
                    struct sockaddr_in *addr = (struct sockaddr_in *)&ifr->ifr_addr;
                    addr->sin_family = AF_INET;
                    addr->sin_addr.s_addr = host_addr;
                }
            }
            break;
            
        case SIOCGIFNETMASK:
            {
                if (net_mask)
                {
                    struct sockaddr_in *netmask = (struct sockaddr_in *)&ifr->ifr_netmask;
                    netmask->sin_family = AF_INET;
                    netmask->sin_addr.s_addr = net_mask;
                }
            }
            break;
            
        default:
            log_info(plfNetwork, "NetworkIoctl: Unsupported ioctl request 0x%lx\n", request);
            return -1;
    }
    
    return 0;
}
