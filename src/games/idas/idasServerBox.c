/*
 * ServerBox emulation facade.
 *
 * bind_ip now has a single meaning: the IP address of the ServerBox.  When it
 * is empty (or points at this machine) the embedded emulator is the ServerBox;
 * otherwise this machine is a client and ServerBox traffic is redirected to
 * that address.  The old game_ip / dual-IP scheme is gone.
 */

#include <string.h>

#include <winsock2.h>
#include <windows.h>

#include "idasServerBox.h"
#include "idasServerBoxCore.h"
#include "idas.h"
#include "../config/config.h"
#include "../log/log.h"

static const idas_sbox_profile_t *g_emu_profile = NULL;
static bool g_bind_ready = false;
static uint32_t g_bind_addr = 0; /* host byte order; 0 = unset */

static void ensure_bind_addr(void)
{
    if (g_bind_ready) return;
    g_bind_ready = true;
    const char *bind_ip = Config.network.bind_ip;
    if (bind_ip != NULL && bind_ip[0] != '\0') {
        g_bind_addr = ntohl(inet_addr(bind_ip));
        if (g_bind_addr == 0xFFFFFFFFu || g_bind_addr == 0) {
            log_error(plfNetwork, "Invalid network.bind_ip %s, ignoring", bind_ip);
            g_bind_addr = 0;
        }
    }
}

static uint32_t local_addr(void)
{
    return (uint32_t)ntohl(getNetHostAddr());
}

static uint32_t sbox_addr(void)
{
    uint32_t bind = g_bind_addr;
    if (bind == 0) bind = local_addr();
    if (bind == 0) bind = INADDR_LOOPBACK;
    return bind;
}

bool idasServerBoxEmuEnabled(void)
{
    return Config.network.simulateNetwork && !isServerBox() &&
           g_emu_profile != NULL;
}

void idasServerBoxEmuInit(const struct _IDAS_InitialData *init)
{
    const idas_sbox_profile_t *profile;

    ensure_bind_addr();
    profile = idas_sbox_profile_lookup(init != NULL ? init->gameID : NULL);
    if (profile == NULL) {
        g_emu_profile = NULL;
        if (Config.network.simulateNetwork && !isServerBox())
            log_info(plfNetwork, "serverbox_emu: no profile for game id %s, disabled",
                     init != NULL && init->gameID != NULL ? init->gameID : "(unknown)");
        return;
    }
    g_emu_profile = profile;

    if (!Config.network.simulateNetwork || isServerBox()) {
        log_info(plfNetwork, "serverbox_emu(%s): off (simulateNetwork=%d serverbox=%d)",
                 profile->log_name, Config.network.simulateNetwork, isServerBox());
        return;
    }

    bool client = g_bind_addr != 0 && g_bind_addr != local_addr();
    idas_sbox_select_profile(profile, client, sbox_addr());

    if (!client)
        idas_sbox_udp_start(profile);

    log_info(plfNetwork,
             "serverbox_emu(%s): mode=%s sbox=%u.%u.%u.%u watch=%u game=%u db=%u alive=%u",
             profile->log_name, client ? "client" : "host",
             (sbox_addr() >> 24) & 0xff, (sbox_addr() >> 16) & 0xff,
             (sbox_addr() >> 8) & 0xff, sbox_addr() & 0xff,
             profile->watch_port, profile->game_port, profile->db_port,
             profile->alive_port);
}

void idasServerBoxEmuObserveRecvfrom(const char *buf, int len,
                                     const struct sockaddr *from, int result)
{
    if (!idasServerBoxEmuEnabled()) return;
    idas_sbox_observe_recvfrom(g_emu_profile, buf, len, from, result);
}

bool idasServerBoxEmuUdpRedirect(uint32_t addr_host, uint16_t port_host,
                                 const unsigned char *buf, int len,
                                 uint32_t *new_addr_host, uint16_t *new_port_host)
{
    if (!idasServerBoxEmuEnabled()) return false;
    return idas_sbox_redirect_sendto(g_emu_profile, addr_host, port_host,
                                     buf, len, new_addr_host, new_port_host);
}

bool idasServerBoxEmuConnect(uint32_t addr_host, uint16_t port_host,
                             SOCKADDR_IN *out)
{
    if (!idasServerBoxEmuEnabled()) return false;
    return idas_sbox_connect(g_emu_profile, addr_host, port_host, out);
}
