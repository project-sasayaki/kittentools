#include "amLib.h"
#include "../elfLoader/symbol.h"
#include "../devices/securityBoard.h"
#include "../games/patchlib.h"
#include "../log/log.h"
#include "../config/config.h"
#include <winsock2.h>
#include <minwindef.h>
#include <MinHook.h>

static m_Boot s_arcadeContext;

void setupGameId(const char* _pcGameId)
{
    memcpy(s_arcadeContext.m_GameId, _pcGameId, 4);
}

int amDongleUserInfoEx(int a, int b, char* _arcadeContext)
{
    m_Boot* bp = (m_Boot*)_arcadeContext;
    if (*(int*)s_arcadeContext.m_GameId != 0)
        memcpy(bp->m_GameId, s_arcadeContext.m_GameId, 4);
    else
        if(Config.sysconf.game_id[0] != 0)
            memcpy(bp->m_GameId, Config.sysconf.game_id, 4);
    return 0;
}

int amDipswGetData(uint8_t* dip)
{
    uint8_t result;
    uint32_t data;

    securityBoardIn(0x38, &data);

    result = 0x00;
    if ((~data & 0x10) != 0)
        result |= 0x01; // Dip 7
    if ((~data & 0x20) != 0)
        result |= 0x02; // Dip 8
    if ((~data & 0x40) != 0)
        result |= 0x04; // Dip 1
    if ((~data & 0x80) != 0)
        result |= 0x08; // Dip 2
    if ((~data & 0x100) != 0)
        result |= 0x10; // Rotation Dip 3
    if ((~data & 0x200) != 0)
        result |= 0x20; // Resolution Dip 4
    if ((~data & 0x400) != 0)
        result |= 0x40; // Resolution Dip 5
    if ((~data & 0x800) != 0)
        result |= 0x80; // Resolution Dip 6
    *dip = result;
    return 0;
}

int amOsinfoGetNetworkProperty(void* out)
{
    if (!Config.network.enable)
        return -2;

    AM_SYSDATAwH_NETWORK* np = (AM_SYSDATAwH_NETWORK*)out;

    np->m_Flag = Config.sysconf.enableDHCP ? 1 : 0; // DHCP enabled
    np->m_IpAddress = Config.sysconf.ip_address;
    np->m_SubnetMask = Config.sysconf.subnet_mask;
    np->m_Gateway = Config.sysconf.gateway; // 192.168.37.254
    np->m_PrimaryDns = Config.sysconf.primary_dns; // 192.168.37.254
    np->m_SecondaryDns = Config.sysconf.secondary_dns; // 192.168.37.254

    return 0;
}

static bool s_eth0AddressSet = false;
static uint32_t s_eth0IpAddress;
static uint32_t s_eth0SubnetMask;

// am_osinfo.c: kills dhcpcd, deletes the eth0 routes, unlinks /etc/resolv.conf, then sets the address and mask
static int amOsinfoModifyNetworkAdr(uint32_t ipAddress, uint32_t subnetMask)
{
    s_eth0AddressSet = true;
    s_eth0IpAddress = ipAddress;
    s_eth0SubnetMask = subnetMask;

    const uint8_t* ip = (const uint8_t*)&ipAddress;
    const uint8_t* mask = (const uint8_t*)&subnetMask;
    log_info(plfNetwork, "eth0 set to %u.%u.%u.%u/%u.%u.%u.%u by the game",
             ip[0], ip[1], ip[2], ip[3], mask[0], mask[1], mask[2], mask[3]);
    return 0;
}

static int amOsinfoGetNetworkPropertyEth0(AM_OSINFO_NETWORK_ETH0* np)
{
    if (!np)
        return -2;

    if (s_eth0AddressSet)
    {
        np->m_Flag &= ~1u;
        np->m_IpAddress = s_eth0IpAddress;
        np->m_SubnetMask = s_eth0SubnetMask;
        np->m_Gateway = 0;
        np->m_PrimaryDns = 0;
        np->m_SecondaryDns = 0;
        return 0;
    }

    if (Config.sysconf.enableDHCP)
        np->m_Flag |= 1u;
    else
        np->m_Flag &= ~1u;
    np->m_IpAddress = Config.sysconf.ip_address;
    np->m_SubnetMask = Config.sysconf.subnet_mask;
    np->m_Gateway = Config.sysconf.gateway;
    np->m_PrimaryDns = Config.sysconf.primary_dns;
    np->m_SecondaryDns = Config.sysconf.secondary_dns;
    return 0;
}

void InitAmOsinfoEth0AddressHooks(void)
{
    MH_CreateHook((LPVOID)get_native_symbol_ptr("amOsinfoModifyNetworkAdr"), amOsinfoModifyNetworkAdr, NULL);
    MH_CreateHook((LPVOID)get_native_symbol_ptr("amOsinfoGetNetworkPropertyEth0"), amOsinfoGetNetworkPropertyEth0, NULL);
}

int InitAmLibHooks() {
    log_info(plfBoot, "Initializing AmLibs...");
    // Debug Variables
    if (Config.sysconf.log_level <= LOG_DEBUG)
    {
        setVariable((size_t)(uintptr_t)get_variable_symbol_ptr("amBackupDebugLevel"), 2);
        setVariable((size_t)(uintptr_t)get_variable_symbol_ptr("amCreditDebugLevel"), 2);
        setVariable((size_t)(uintptr_t)get_variable_symbol_ptr("amDipswDebugLevel"), 2);
        setVariable((size_t)(uintptr_t)get_variable_symbol_ptr("amDongleDebugLevel"), 2);
        setVariable((size_t)(uintptr_t)get_variable_symbol_ptr("amEepromDebugLevel"), 2);
        setVariable((size_t)(uintptr_t)get_variable_symbol_ptr("amHwmonitorDebugLevel"), 2);
        setVariable((size_t)(uintptr_t)get_variable_symbol_ptr("amJvsDebugLevel"), 2);
        setVariable((size_t)(uintptr_t)get_variable_symbol_ptr("amLibDebugLevel"), 2);
        setVariable((size_t)(uintptr_t)get_variable_symbol_ptr("amMiscDebugLevel"), 2);
        setVariable((size_t)(uintptr_t)get_variable_symbol_ptr("amSysDataDebugLevel"), 2);
        setVariable((size_t)(uintptr_t)get_variable_symbol_ptr("amOsinfoDebugLevel"), 2);
        setVariable((size_t)(uintptr_t)get_variable_symbol_ptr("bcLibDebugLevel"), 2);
        setVariable((size_t)(uintptr_t)get_variable_symbol_ptr("s_logMask"), 0xFFFFFFFF);
    }

    // Dongle patches
    MH_CreateHook((LPVOID)get_native_symbol_ptr("amDongleInit"), stubRetZero, NULL);
    MH_CreateHook((LPVOID)get_native_symbol_ptr("amDongleIsAvailable"), stubRetOne, NULL);
    MH_CreateHook((LPVOID)get_native_symbol_ptr("amDongleUpdate"), stubRetZero, NULL);
    MH_CreateHook((LPVOID)get_native_symbol_ptr("amDongleUserInfoEx"), amDongleUserInfoEx, NULL); // Read Info
    MH_CreateHook((LPVOID)get_native_symbol_ptr("amDongleDecryptEx"), stubRetZero, NULL);


    // DipSW patches
    MH_CreateHook((LPVOID)get_native_symbol_ptr("amDipswInit"), stubRetZero, NULL);
    MH_CreateHook((LPVOID)get_native_symbol_ptr("amDipswExit"), stubRetZero, NULL);
    MH_CreateHook((LPVOID)get_native_symbol_ptr("amDipswGetData"), amDipswGetData, NULL);
    MH_CreateHook((LPVOID)get_native_symbol_ptr("amDipswSetLed"), stubRetZero, NULL);

    // amOs
    MH_CreateHook((LPVOID)get_native_symbol_ptr("amOsinfoGetNetworkProperty"), amOsinfoGetNetworkProperty, NULL); // Need to be changed on demand for EXP
    MH_CreateHook((LPVOID)get_native_symbol_ptr("amOsinfoExecDhcpNic"), stubRetZero, NULL);
    MH_CreateHook((LPVOID)get_native_symbol_ptr("amsInit"), stubRetZero, NULL);

    return 0;
}