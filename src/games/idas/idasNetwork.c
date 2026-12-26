#include <winsock2.h>
#include <string.h>

#include <windows.h>
#include <MinHook.h>

#include "idas.h"
#include "idasNetwork.h"
#include "idasServerBox.h"
#include "../elfLoader/symbol.h"
#include "../hooks/network.h"
#include "../hooks/amLib.h"
#include "../config/config.h"
#include "../log/log.h"

static int idas_connect(SOCKET s, const struct sockaddr *name, int namelen);
static int idas_bind(SOCKET s, const struct sockaddr *name, int namelen);
static int idas_send(SOCKET s, const char *buf, int len, int flags);
static int idas_recvfrom(SOCKET s, char *buf, int len, int flags, struct sockaddr *from, int *fromlen);
static int idas_sendto(SOCKET s, const char *buf, int len, int flags, const struct sockaddr *to, int tolen);
static const netFunc idas_net_func = {
    .connect            = idas_connect,
    .bind               = idas_bind,
    .send               = idas_send,
    .recvfrom           = idas_recvfrom,
    .sendto             = idas_sendto,
};

static void overrideSubnet(uintptr_t addr)
{
    if(!addr) return;
    uint8_t subnet[17];
    int length = strlen(Config.network.subnet);
    if (strstr(Config.network.subnet, "0.0.0.0") != NULL)
        return;
    memcpy(subnet, Config.network.subnet, length);
    if (length < 16)
        memset(subnet + length, 0, 16 - length);

    for (int i = 0; i < 4; i++)
    {
        patchMemory((void*)addr, subnet + i * 4, 4);
        addr += 11;
    }
}

/* ===================================================================== */
/* Network function hooks for IDAS to redirect ServerBox network traffic */
/* ===================================================================== */
static int idas_connect(SOCKET s, const struct sockaddr *name, int namelen)
{
    if (name->sa_family == AF_INET && idasServerBoxEmuEnabled())
    {
        uint32_t addr = ntohl(((SOCKADDR_IN*)name)->sin_addr.s_addr);
        uint16_t port = ntohs(((SOCKADDR_IN*)name)->sin_port);

        SOCKADDR_IN out;
        if (idasServerBoxEmuConnect(addr, port, &out))
            return connect(s, (SOCKADDR*)&out, sizeof(out));
        /* Client mode connects to the host directly. */
        return connect(s, name, namelen);
    }

    return connect(s, name, namelen);
}

static int idas_bind(SOCKET s, const struct sockaddr *name, int namelen)
{
    return bind(s, name, namelen);
}

static int idas_send(SOCKET s, const char *buf, int len, int flags)
{
    return send(s, buf, len, flags);
}

static int idas_recvfrom(SOCKET s, char *buf, int len, int flags, struct sockaddr *from, int *fromlen)
{
    int ret = recvfrom(s, buf, len, flags, from, fromlen);
    idasServerBoxEmuObserveRecvfrom(buf, ret > 0 ? ret : 0, from, ret);
    return ret;
}

static int idas_sendto(SOCKET s,const char *buf,int len,int flags,const struct sockaddr *to,int tolen)
{
    PSOCKADDR_IN in = (PSOCKADDR_IN)to;

    uint32_t addr = ntohl(in->sin_addr.s_addr);
    uint16_t port_host = ntohs(in->sin_port);

    if (len == 8 && buf[0] == 0x08 && buf[1] == 0x00) {
        SOCKADDR_IN self = *in;
        int host = getNetHostAddr();
        if (host != 0)
            self.sin_addr.s_addr = host;

        log_debug(plfNetwork, "(probable) Ping to: %d.%d.%d.%d (%d). Answered locally",
            addr >> 24, (addr >> 16) & 0xff, (addr >> 8) & 0xff, addr & 0xff,
            in->sin_port, ntohs(((uint16_t*)buf)[3]));

        return sendto(s, buf, len, flags, (SOCKADDR*)&self, tolen);
    }

    if (in->sin_family == AF_INET && idasServerBoxEmuEnabled())
    {
        uint32_t new_addr = 0;
        uint16_t new_port = 0;

        if (idasServerBoxEmuUdpRedirect(addr, port_host, (const unsigned char*)buf, len, &new_addr, &new_port))
        {
            SOCKADDR_IN hub = *in;
            hub.sin_addr.s_addr = htonl(new_addr);
            hub.sin_port = htons(new_port);
            return sendto(s, buf, len, flags, (SOCKADDR*)&hub, sizeof(hub));
        }

        return sendto(s, buf, len, flags, to, tolen);
    }

    return sendto(s, buf, len, flags, to, tolen);
}

bool init_idas_network(const struct _IDAS_InitialData *init)
{
    bool serverBox = false;

    InitNetworkBridge((netFunc *)&idas_net_func);
    if (init)
    {
        serverBox = strstr(init->verName, "Server Box") != NULL;
        setServerBox(serverBox);

        // Network patches
        patchMachineCode(init->networkPatch.SkipInitialization.addr,
            !Config.network.enable ? init->networkPatch.SkipInitialization.newStr2 :
            Config.sysconf.skipInitCard ? init->networkPatch.SkipInitialization.newStr : init->networkPatch.SkipInitialization.newStr3);
        patchMachineCode(init->networkPatch.KEYCHECK.addr, init->networkPatch.KEYCHECK.newStr); // for D5 EXP

        if (init->networkPatch.assignsEth0Address)
            InitAmOsinfoEth0AddressHooks();
    }

    if (Config.network.enable)
        dns_entry_init();

    // Network patches
    setVariable((size_t)(uintptr_t)get_variable_symbol_ptr("_ZN8DEMOMODE7NETWORKE"),
                (size_t)(uintptr_t)Config.network.subnet);

    for(int i = 0; i < 2; i++)
        overrideSubnet(init->networkPatch.InstoreSubnet[i]);

    idasServerBoxEmuInit(init);

    return serverBox;
}
