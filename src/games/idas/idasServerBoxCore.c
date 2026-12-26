/*
 * Generic ServerBox emulation engine core (IDAS).
 */

#include <stdio.h>
#include <string.h>
#include <time.h>

#include "idasServerBoxCore.h"
#include "../../config/config.h"
#include "../../log/log.h"

#define SBOX_CLIENT_MAX 16

typedef struct {
    bool used;
    bool pair_logged;
    uint8_t marker;
    uint8_t seat;
    uint32_t src_ip;    /* network byte order */
    uint32_t frame_ip;  /* host byte order */
    DWORD last_seen;
} sbox_client_t;

static const idas_sbox_profile_t *g_profile = NULL;
static bool g_client_mode = false;
static uint32_t g_sbox_addr = 0; /* host byte order */
static int g_client_max = SBOX_CLIENT_MAX;

static volatile LONG g_locks_state = 0;
static CRITICAL_SECTION g_hub_lock;
static volatile LONG g_server_ip = 0; /* network byte order */
static volatile LONG g_watch_state = 0;
static volatile LONG g_db_state = 0;
static volatile LONG g_alive_state = 0;
static SOCKET g_udp_sock = INVALID_SOCKET;
static SOCKET g_db_listen = INVALID_SOCKET;
static SOCKET g_alive_sock = INVALID_SOCKET;

#define SBOX_BUF_MAX 2048
static sbox_client_t g_clients[SBOX_CLIENT_MAX];

/* ------------------------------------------------------------------------- */
/* Small helpers                                                             */

static uint32_t get_u32(const unsigned char *p) { uint32_t v; memcpy(&v, p, sizeof(v)); return v; }
static uint16_t get_u16(const unsigned char *p) { uint16_t v; memcpy(&v, p, sizeof(v)); return v; }
static void put_u32(unsigned char *p, uint32_t v) { memcpy(p, &v, sizeof(v)); }
static void put_u16(unsigned char *p, uint16_t v) { memcpy(p, &v, sizeof(v)); }

static const char *ipv4_str(uint32_t ip_host)
{
    static char bufs[16][16];
    static volatile LONG next = 0;
    unsigned idx = (unsigned)(InterlockedIncrement(&next) - 1) & 15u;
    char *buf = bufs[idx];
    snprintf(buf, 16, "%u.%u.%u.%u",
             (unsigned)((ip_host >> 24) & 0xFFu), (unsigned)((ip_host >> 16) & 0xFFu),
             (unsigned)((ip_host >> 8) & 0xFFu), (unsigned)(ip_host & 0xFFu));
    buf[15] = '\0';
    return buf;
}

static void locks_init(void)
{
    if (InterlockedCompareExchange(&g_locks_state, 1, 0) == 0) {
        InitializeCriticalSection(&g_hub_lock);
        InterlockedExchange(&g_locks_state, 2);
    } else {
        while (InterlockedCompareExchange(&g_locks_state, 0, 0) != 2)
            Sleep(1);
    }
}

static void ensure_winsock(void)
{
    static volatile LONG state = 0;
    if (InterlockedCompareExchange(&state, 1, 0) == 0) {
        WSADATA data;
        if (WSAStartup(MAKEWORD(2, 2), &data) != 0) {
            log_error(plfNetwork, "serverbox_emu: WSAStartup failed: %d",
                      WSAGetLastError());
            InterlockedExchange(&state, 0); /* retry from a later call */
            return;
        }
        InterlockedExchange(&state, 2);
    } else {
        while (InterlockedCompareExchange(&state, 0, 0) != 2)
            Sleep(1);
    }
}

void idas_sbox_select_profile(const idas_sbox_profile_t *p, bool is_client,
                              uint32_t sbox_addr_host)
{
    g_profile = p;
    g_client_mode = is_client;
    g_sbox_addr = sbox_addr_host;
    g_client_max = p->client_max;
    if (g_client_max > SBOX_CLIENT_MAX) {
        log_error(plfNetwork, "serverbox_emu(%s): client_max %d > %d, clamped",
                  p->log_name, g_client_max, SBOX_CLIENT_MAX);
        g_client_max = SBOX_CLIENT_MAX;
    }
}

bool idas_sbox_is_client(void) { return g_client_mode; }

uint32_t idas_sbox_sbox_addr_host(void) { return g_sbox_addr; }

uint32_t idas_sbox_server_ip_host(void)
{
    uint32_t ip = (uint32_t)InterlockedCompareExchange(&g_server_ip, 0, 0);
    return ip ? ntohl(ip) : 0;
}

/* ------------------------------------------------------------------------- */
/* Client registry                                                           */

static bool client_valid(const idas_sbox_profile_t *p, uint8_t marker, uint8_t seat)
{
    if (p->register_standalone && marker == 'Z' && seat == 0)
        return true;

    return seat >= 1 && seat <= p->seat_max &&
           marker != 0 && marker != 0x20 && marker != 'Z' && marker != 0xFF;
}

static sbox_client_t *client_find_locked(const idas_sbox_profile_t *p,
                                         uint8_t marker, uint8_t seat)
{
    for (int i = 0; i < g_client_max; ++i) {
        if (g_clients[i].used && g_clients[i].marker == marker &&
            g_clients[i].seat == seat)
            return &g_clients[i];
    }
    return NULL;
}

static void client_prune_locked(const idas_sbox_profile_t *p, DWORD now)
{
    for (int i = 0; i < g_client_max; ++i) {
        if (g_clients[i].used &&
            (DWORD)(now - g_clients[i].last_seen) > p->client_timeout_ms) {
            log_info(plfNetwork,
                     "serverbox_emu(%s): watch client expired marker=%c seat=%u @ %s",
                     p->log_name, g_clients[i].marker, g_clients[i].seat,
                     ipv4_str(ntohl(g_clients[i].src_ip)));
            g_clients[i].used = false;
        }
    }
}

static sbox_client_t *client_register_locked(const idas_sbox_profile_t *p,
                                             uint8_t marker, uint8_t seat,
                                             uint32_t src_ip, uint32_t frame_ip)
{
    sbox_client_t *slot = client_find_locked(p, marker, seat);

    if (slot == NULL) {
        for (int i = 0; i < g_client_max; ++i) {
            if (!g_clients[i].used) {
                slot = &g_clients[i];
                memset(slot, 0, sizeof(*slot));
                slot->used = true;
                slot->marker = marker;
                slot->seat = seat;
                break;
            }
        }
    }
    if (slot == NULL) return NULL;

    slot->src_ip = src_ip;
    slot->frame_ip = frame_ip;
    slot->last_seen = GetTickCount();
    return slot;
}

static uint8_t partner_seat(uint8_t seat)
{
    return (uint8_t)(((seat - 1) ^ 1) + 1);
}

/* ------------------------------------------------------------------------- */
/* Watch UDP hub                                                             */

static int watch_send_to(SOCKET s, const void *data, int len,
                         uint32_t dst_ip_net, uint16_t dst_port_host,
                         const idas_sbox_profile_t *p)
{
    SOCKADDR_IN dst;
    memset(&dst, 0, sizeof(dst));
    dst.sin_family = AF_INET;
    dst.sin_addr.s_addr = dst_ip_net;
    dst.sin_port = htons(dst_port_host);
    return sendto(s, (const char *)data, len, 0, (SOCKADDR *)&dst, sizeof(dst));
}


static int watch_build_reply(const idas_sbox_profile_t *p,
                             const unsigned char *req, int len,
                             unsigned char *out, uint8_t kind, int slot)
{
    const idas_sbox_watch_layout_t *w = p->watch;

    if (len != w->msg_len || memcmp(req, w->req_magic, 4) != 0)
        return 0;
    memcpy(out, req, (size_t)len);
    memcpy(out, w->rep_magic, 4);
    put_u32(out + w->off_cmd, kind);
    put_u32(out + w->off_time, (uint32_t)time(NULL));
    put_u32(out + w->off_flags, 1);
    put_u32(out + w->off_frame_ip, g_sbox_addr);
    out[w->off_seat] = 0xff;
    out[w->off_marker] = 0x20;
    put_u32(out + w->off_slot, slot > 0 ? (uint32_t)slot : 0);
    return len;
}

static void watch_handle_packet(SOCKET s, const unsigned char *buf, int len,
                                const SOCKADDR_IN *from)
{
    const idas_sbox_profile_t *p = g_profile;
    const idas_sbox_watch_layout_t *w;
    unsigned char out[SBOX_BUF_MAX];
    unsigned char fwd[SBOX_BUF_MAX];
    uint32_t kind, src_host, frame_ip, sender_ip_net;
    uint8_t marker, seat;
    DWORD now;
    int rlen;

    if (p == NULL || p->watch == NULL) return;
    w = p->watch;

    if (len != w->msg_len || memcmp(buf, w->req_magic, 4) != 0 ||
        (get_u32(buf + w->off_flags) & 1u) == 0) {
        locks_init();
        EnterCriticalSection(&g_hub_lock);
        sbox_client_t *sender = NULL;
        for (int i = 0; i < g_client_max; ++i) {
            if (g_clients[i].used && g_clients[i].src_ip == from->sin_addr.s_addr) {
                sender = &g_clients[i];
                break;
            }
        }
        sbox_client_t *partner = sender != NULL
            ? client_find_locked(p, sender->marker, partner_seat(sender->seat))
            : NULL;
        uint32_t partner_ip = partner != NULL ? partner->src_ip : 0;
        LeaveCriticalSection(&g_hub_lock);

        if (partner_ip != 0 && len <= (int)sizeof(fwd))
            watch_send_to(s, buf, len, partner_ip, p->game_port, p);
        return;
    }

    now = GetTickCount();
    kind = get_u32(buf + w->off_cmd);
    marker = buf[w->off_marker];
    seat = buf[w->off_seat];
    frame_ip = get_u32(buf + w->off_frame_ip);
    sender_ip_net = from->sin_addr.s_addr;
    src_host = ntohl(sender_ip_net);

    locks_init();

    if (kind == p->kind_auth) {
        int slot = 0;
        EnterCriticalSection(&g_hub_lock);
        client_prune_locked(p, now);
        if (client_valid(p, marker, seat)) {
            sbox_client_t *c = client_register_locked(p, marker, seat,
                                                      sender_ip_net, frame_ip);
            if (c != NULL) {
                slot = c->seat;
                log_info(plfNetwork,
                         "serverbox_emu(%s): watch client marker=%c seat=%u @ %s",
                         p->log_name, marker, seat, ipv4_str(src_host));
            }
        }
        LeaveCriticalSection(&g_hub_lock);

        rlen = watch_build_reply(p, buf, len, out, p->kind_reply, slot);
        if (rlen > 0)
            watch_send_to(s, out, rlen, sender_ip_net, p->game_port, p);
        return;
    }

    EnterCriticalSection(&g_hub_lock);
    client_prune_locked(p, now);
    sbox_client_t *sender = NULL;
    if (client_valid(p, marker, seat)) {
        sender = client_find_locked(p, marker, seat);
        if (sender != NULL) {
            sender->src_ip = sender_ip_net;
            if (frame_ip != 0) sender->frame_ip = frame_ip;
            sender->last_seen = GetTickCount();
        }
    }
    sbox_client_t *partner = client_find_locked(p, marker, partner_seat(seat));
    uint32_t partner_ip = partner != NULL ? partner->src_ip : 0;
    uint8_t pseat = partner != NULL ? partner->seat : 0;
    LeaveCriticalSection(&g_hub_lock);

    if (kind == p->kind_hb && !p->forward_hb) {
        if (partner_ip != 0 && ntohl(partner_ip) == g_sbox_addr &&
            len <= (int)sizeof(fwd)) {
            memcpy(fwd, buf, (size_t)len);
            put_u32(fwd + w->off_frame_ip, src_host);
            watch_send_to(s, fwd, len, partner_ip, p->game_port, p);
        }
        rlen = watch_build_reply(p, buf, len, out, p->kind_hb, 0);
        if (rlen > 0)
            watch_send_to(s, out, rlen, sender_ip_net, p->game_port, p);
        return;
    }

    if (partner == NULL)
        return;


    if (len <= (int)sizeof(fwd)) {
        memcpy(fwd, buf, (size_t)len);
        put_u32(fwd + w->off_frame_ip, src_host);
        int sent = watch_send_to(s, fwd, len, partner_ip, p->game_port, p);
        if (sent > 0 && kind == p->kind_pair && sender != NULL && !sender->pair_logged) {
            sender->pair_logged = true;
            log_info(plfNetwork,
                     "serverbox_emu(%s): paired marker=%c seat %u -> seat %u @ %s",
                     p->log_name, marker, seat, pseat, ipv4_str(ntohl(partner_ip)));
        }
    }

    if (kind == p->kind_hb) {
        rlen = watch_build_reply(p, buf, len, out, p->kind_hb, 0);
        if (rlen > 0)
            watch_send_to(s, out, rlen, sender_ip_net, p->game_port, p);
    }
}

static DWORD WINAPI watch_thread(LPVOID param)
{
    unsigned char buf[SBOX_BUF_MAX];
    (void)param;
    for (;;) {
        SOCKADDR_IN from;
        int fromlen = sizeof(from);
        int r = recvfrom(g_udp_sock, (char *)buf, sizeof(buf), 0,
                         (SOCKADDR *)&from, &fromlen);
        if (r == SOCKET_ERROR) {
            if (WSAGetLastError() == WSAEINTR) break;
            Sleep(10);
            continue;
        }
        if (fromlen < (int)sizeof(SOCKADDR_IN) || from.sin_family != AF_INET)
            continue;
        watch_handle_packet(g_udp_sock, buf, r, &from);
    }
    return 0;
}

static DWORD WINAPI keepalive_thread(LPVOID param)
{
    const idas_sbox_profile_t *p = g_profile;
    const idas_sbox_watch_layout_t *w = p != NULL ? p->watch : NULL;
    unsigned char frame[SBOX_BUF_MAX];
    (void)param;
    if (p == NULL || w == NULL) return 0;
    for (;;) {
        Sleep(p->keepalive_ms);
        memset(frame, 0, (size_t)w->msg_len);
        memcpy(frame, w->rep_magic, 4);
        put_u32(frame + w->off_cmd, p->kind_hb);
        put_u32(frame + w->off_time, (uint32_t)time(NULL));
        put_u32(frame + w->off_flags, 1);
        put_u32(frame + w->off_frame_ip, g_sbox_addr);
        frame[w->off_seat] = 0xff;
        frame[w->off_marker] = 0x20;

        DWORD now = GetTickCount();
        locks_init();
        EnterCriticalSection(&g_hub_lock);
        for (int i = 0; i < g_client_max; ++i) {
            if (!g_clients[i].used) continue;
            if ((DWORD)(now - g_clients[i].last_seen) > p->client_timeout_ms)
                continue;
            watch_send_to(g_udp_sock, frame, w->msg_len, g_clients[i].src_ip,
                          p->game_port, p);
        }
        LeaveCriticalSection(&g_hub_lock);
    }
    return 0;
}                                                   */

static DWORD WINAPI alive_thread(LPVOID param)
{
    unsigned char buf[SBOX_BUF_MAX];
    const idas_sbox_profile_t *p = g_profile;
    (void)param;
    for (;;) {
        SOCKADDR_IN from;
        int fromlen = sizeof(from);
        int r = recvfrom(g_alive_sock, (char *)buf, sizeof(buf), 0,
                         (SOCKADDR *)&from, &fromlen);
        if (r == SOCKET_ERROR) {
            if (WSAGetLastError() == WSAEINTR) break;
            Sleep(10);
            continue;
        }
        if (p != NULL && p->alive_exact_len > 0 && r != p->alive_exact_len)
            continue;
        if (fromlen < (int)sizeof(SOCKADDR_IN) || from.sin_family != AF_INET)
            continue;
        sendto(g_alive_sock, (const char *)buf, r, 0, (SOCKADDR *)&from,
               fromlen);
    }
    return 0;
}

static DWORD WINAPI db_accept_thread(LPVOID param)
{
    SOCKET listen_sock = (SOCKET)(uintptr_t)param;
    const idas_sbox_profile_t *p = g_profile;
    unsigned char req[SBOX_BUF_MAX];
    unsigned char resp[SBOX_BUF_MAX];

    for (;;) {
        SOCKET c = accept(listen_sock, NULL, NULL);
        int got = 0;
        const idas_sbox_db_entry_t *e = NULL;
        DWORD timeout_ms = 10000;

        if (c == INVALID_SOCKET) break;

        setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, (const char *)&timeout_ms,
                   sizeof(timeout_ms));


        while (got < 2) {
            int r = recv(c, (char *)req + got, (int)sizeof(req) - got, 0);
            if (r <= 0) goto done;
            got += r;
        }
        for (int i = 0; i < p->db_count; ++i) {
            if (get_u16(req) == p->db_table[i].cmd) {
                e = &p->db_table[i];
                break;
            }
        }
        if (e != NULL) {
            /* Drain the exact request length so the peer never sees a reset. */
            while (got < e->req_len) {
                int r = recv(c, (char *)req + got, (int)sizeof(req) - got, 0);
                if (r <= 0) goto done;
                got += r;
            }
            if (e->rep_len > (int)sizeof(resp)) goto done;
            memset(resp, 0, e->rep_len);
            put_u16(resp, e->rep_cmd);
            put_u16(resp + 2, e->rep_arg);
            if (e->rep_d1 != 0) put_u32(resp + 4, e->rep_d1);
            if (e->rep_d2 != 0) put_u32(resp + 8, e->rep_d2);

            int sent = 0;
            while (sent < e->rep_len) {
                int n = send(c, (const char *)resp + sent, e->rep_len - sent, 0);
                if (n <= 0) break;
                sent += n;
            }
        } else {
            log_info(plfNetwork,
                     "serverbox_emu(%s) TCP %u: unknown request (%d bytes, cmd %04X)",
                     p->log_name, p->db_port, got, get_u16(req));
        }
done:
        closesocket(c);
    }
    return 0;
}
                                                            */

static SOCKET udp_listen(uint16_t port, const idas_sbox_profile_t *p,
                         const char *what)
{
    SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    SOCKADDR_IN sa;
    BOOL reuse = TRUE;

    if (s == INVALID_SOCKET) {
        log_error(plfNetwork, "serverbox_emu(%s): UDP %u socket failed: %d",
                  p->log_name, port, WSAGetLastError());
        return INVALID_SOCKET;
    }
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, (const char *)&reuse, sizeof(reuse));
    memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_addr.s_addr = INADDR_ANY;
    sa.sin_port = htons(port);
    if (bind(s, (SOCKADDR *)&sa, sizeof(sa)) != 0) {
        log_error(plfNetwork, "serverbox_emu(%s): %s UDP %u bind failed: %d",
                  p->log_name, what, port, WSAGetLastError());
        closesocket(s);
        return INVALID_SOCKET;
    }
    return s;
}

static void watch_start(const idas_sbox_profile_t *p)
{
    HANDLE th;
    if (InterlockedCompareExchange(&g_watch_state, 1, 0) != 0) return;

    g_udp_sock = udp_listen(p->watch_port, p, "Watch");
    if (g_udp_sock == INVALID_SOCKET) {
        g_watch_state = 2;
        return;
    }
    th = CreateThread(NULL, 0, watch_thread, NULL, 0, NULL);
    if (th == NULL) {
        log_error(plfNetwork, "serverbox_emu(%s): Watch UDP thread failed: %lu",
                  p->log_name, (unsigned long)GetLastError());
        closesocket(g_udp_sock);
        g_udp_sock = INVALID_SOCKET;
        g_watch_state = 2;
        return;
    }
    CloseHandle(th);
    log_info(plfNetwork, "serverbox_emu(%s): Watch UDP %u active on 0.0.0.0",
             p->log_name, p->watch_port);
}

static void keepalive_start(const idas_sbox_profile_t *p)
{
    static volatile LONG state = 0;
    HANDLE th;
    if (InterlockedCompareExchange(&state, 1, 0) != 0) return;
    th = CreateThread(NULL, 0, keepalive_thread, NULL, 0, NULL);
    if (th == NULL) {
        log_error(plfNetwork, "serverbox_emu(%s): keepalive thread failed: %lu",
                  p->log_name, (unsigned long)GetLastError());
        return;
    }
    CloseHandle(th);
}

static void alive_start(const idas_sbox_profile_t *p)
{
    HANDLE th;
    if (InterlockedCompareExchange(&g_alive_state, 1, 0) != 0) return;

    g_alive_sock = udp_listen(p->alive_port, p, "alive");
    if (g_alive_sock == INVALID_SOCKET) {
        g_alive_state = 2;
        return;
    }
    th = CreateThread(NULL, 0, alive_thread, NULL, 0, NULL);
    if (th == NULL) {
        log_error(plfNetwork, "serverbox_emu(%s): UDP %u thread failed: %lu",
                  p->log_name, p->alive_port, (unsigned long)GetLastError());
        closesocket(g_alive_sock);
        g_alive_sock = INVALID_SOCKET;
        g_alive_state = 2;
        return;
    }
    CloseHandle(th);
    log_info(plfNetwork, "serverbox_emu(%s): UDP %u alive echo active on 0.0.0.0",
             p->log_name, p->alive_port);
}

static void db_start(const idas_sbox_profile_t *p)
{
    SOCKET ls;
    SOCKADDR_IN sa;
    HANDLE th;
    BOOL reuse = TRUE;
    if (InterlockedCompareExchange(&g_db_state, 1, 0) != 0) return;

    ls = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (ls == INVALID_SOCKET) {
        log_error(plfNetwork, "serverbox_emu(%s): TCP %u socket failed: %d",
                  p->log_name, p->db_port, WSAGetLastError());
        g_db_state = 2;
        return;
    }
    setsockopt(ls, SOL_SOCKET, SO_REUSEADDR, (const char *)&reuse, sizeof(reuse));
    memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_addr.s_addr = INADDR_ANY;
    sa.sin_port = htons(p->db_port);
    if (bind(ls, (SOCKADDR *)&sa, sizeof(sa)) != 0 ||
        listen(ls, 4) != 0) {
        log_error(plfNetwork, "serverbox_emu(%s): TCP %u bind/listen failed: %d",
                  p->log_name, p->db_port, WSAGetLastError());
        closesocket(ls);
        g_db_state = 2;
        return;
    }
    g_db_listen = ls;
    th = CreateThread(NULL, 0, db_accept_thread, (LPVOID)(uintptr_t)ls, 0, NULL);
    if (th == NULL) {
        log_error(plfNetwork, "serverbox_emu(%s): TCP %u thread failed: %lu",
                  p->log_name, p->db_port, (unsigned long)GetLastError());
        closesocket(ls);
        g_db_listen = INVALID_SOCKET;
        g_db_state = 2;
        return;
    }
    CloseHandle(th);
    log_info(plfNetwork, "serverbox_emu(%s): DB TCP %u active on 0.0.0.0",
             p->log_name, p->db_port);
}

static DWORD WINAPI stub_conn_thread(LPVOID param)
{
    SOCKET c = (SOCKET)(uintptr_t)param;
    const idas_sbox_profile_t *p = g_profile;
    unsigned char buf[512];

    for (;;) {
        int r = recv(c, (char *)buf, sizeof(buf), 0);
        if (r <= 0) break;
        if (p != NULL) {
            char hex[3 * 32 + 1] = {0};
            int n = r < 32 ? r : 32;
            for (int i = 0; i < n; ++i)
                snprintf(hex + i * 3, 4, "%02x ", buf[i]);
            log_debug(plfNetwork, "serverbox_emu(%s) stub %u: %d bytes [%s]",
                      p->log_name, p->stub_port, r, hex);
        }
    }
    closesocket(c);
    return 0;
}

static DWORD WINAPI stub_accept_thread(LPVOID param)
{
    SOCKET listen_sock = (SOCKET)(uintptr_t)param;
    const idas_sbox_profile_t *p = g_profile;

    for (;;) {
        SOCKET c = accept(listen_sock, NULL, NULL);
        if (c == INVALID_SOCKET) break;
        log_info(plfNetwork, "serverbox_emu(%s): stub %u connection accepted",
                 p->log_name, p->stub_port);
        HANDLE th = CreateThread(NULL, 0, stub_conn_thread, (LPVOID)(uintptr_t)c, 0, NULL);
        if (th != NULL) CloseHandle(th);
    }
    return 0;
}

static void stub_start(const idas_sbox_profile_t *p)
{
    static volatile LONG state = 0;
    SOCKET ls;
    SOCKADDR_IN sa;
    HANDLE th;
    BOOL reuse = TRUE;

    if (p->stub_port == 0) return;
    if (InterlockedCompareExchange(&state, 1, 0) != 0) return;

    ls = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (ls == INVALID_SOCKET) {
        log_error(plfNetwork, "serverbox_emu(%s): stub %u socket failed: %d",
                  p->log_name, p->stub_port, WSAGetLastError());
        return;
    }
    setsockopt(ls, SOL_SOCKET, SO_REUSEADDR, (const char *)&reuse, sizeof(reuse));
    memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    sa.sin_port = htons(p->stub_port);
    if (bind(ls, (SOCKADDR *)&sa, sizeof(sa)) != 0 || listen(ls, 4) != 0) {
        log_error(plfNetwork, "serverbox_emu(%s): stub %u bind/listen failed: %d",
                  p->log_name, p->stub_port, WSAGetLastError());
        closesocket(ls);
        return;
    }
    th = CreateThread(NULL, 0, stub_accept_thread, (LPVOID)(uintptr_t)ls, 0, NULL);
    if (th == NULL) {
        closesocket(ls);
        return;
    }
    CloseHandle(th);
    log_info(plfNetwork, "serverbox_emu(%s): stub TCP %u listening on 127.0.0.1",
             p->log_name, p->stub_port);
}

void idas_sbox_udp_start(const idas_sbox_profile_t *p)
{
    if (p == NULL || g_client_mode) return;
    ensure_winsock();
    locks_init();
    watch_start(p);
    if (g_watch_state != 2 && g_udp_sock != INVALID_SOCKET) {
        db_start(p);
        alive_start(p);
        keepalive_start(p);
        stub_start(p);
    }
}


void idas_sbox_observe_recvfrom(const idas_sbox_profile_t *p, const char *buf,
                                int len, const SOCKADDR *from, int result)
{
    uint32_t ip, old_ip;

    if (p == NULL || p->watch == NULL) return;
    if (buf == NULL || from == NULL || result < 4) return;
    if (from->sa_family != AF_INET) return;
    if (memcmp(buf, p->watch->rep_magic, 4) != 0) return;

    if (p->server_seat_filter != 0) {
        if (result <= p->watch->off_seat) return;
        if ((uint8_t)buf[p->watch->off_seat] != p->server_seat_filter) return;
    }

    ip = ((const SOCKADDR_IN *)from)->sin_addr.s_addr;
    if (ip == 0 || ip == htonl(INADDR_LOOPBACK)) return;
    old_ip = (uint32_t)InterlockedCompareExchange(&g_server_ip, 0, 0);
    if (old_ip != ip) {
        InterlockedExchange(&g_server_ip, (LONG)ip);
        log_info(plfNetwork, "serverbox_emu(%s): learned ServerBox IP %s",
                 p->log_name, ipv4_str(ntohl(ip)));
    }
    (void)len;
}

static bool is_broadcast_dest(uint32_t addr_host)
{
    uint32_t mask;
    if (addr_host == 0xFFFFFFFFu) return true;
    mask = (uint32_t)ntohl(getNetHostMask());
    if (mask != 0 && mask != 0xFFFFFFFFu && (addr_host & ~mask) == (~mask))
        return true;
    return false;
}

static bool is_server_udp_dest(uint32_t addr_host)
{
    uint32_t host = (uint32_t)ntohl(getNetHostAddr());
    uint32_t server = idas_sbox_server_ip_host();

    if (addr_host == host || addr_host == server ||
        addr_host == idas_sbox_sbox_addr_host())
        return true;
    if ((addr_host >> 24) == 127) return true;
    if (is_broadcast_dest(addr_host)) return true;
    return false;
}

static bool is_peer_kind(const idas_sbox_profile_t *p, const unsigned char *buf, int len)
{
    uint32_t kind;
    int i;

    if (buf == NULL || len < (int)(p->watch->off_cmd + 4)) return false;
    kind = get_u32(buf + p->watch->off_cmd);
    for (i = 0; i < p->peer_kind_count; ++i) {
        if (kind == p->peer_kinds[i]) return true;
    }
    return false;
}

bool idas_sbox_redirect_sendto(const idas_sbox_profile_t *p, uint32_t addr_host,
                               uint16_t port_host, const unsigned char *buf,
                               int len, uint32_t *new_addr_host,
                               uint16_t *new_port_host)
{
    if (p == NULL || new_addr_host == NULL || new_port_host == NULL)
        return false;
    if (port_host != p->game_port) return false;
    if (!is_server_udp_dest(addr_host)) return false;
    if (is_peer_kind(p, buf, len))
        return false;

    idas_sbox_udp_start(p); 

    if (g_client_mode && !is_broadcast_dest(addr_host)) {
        *new_addr_host = addr_host;
    } else {
        *new_addr_host = idas_sbox_sbox_addr_host();
    }
    *new_port_host = p->watch_port;
    return true;
}

bool idas_sbox_connect(const idas_sbox_profile_t *p, uint32_t addr_host,
                       uint16_t port_host, SOCKADDR_IN *out)
{
    uint32_t target_ip;
    int host;

    if (p == NULL || out == NULL) return false;
    if ((addr_host >> 24) == 127) {
        if (port_host != p->db_port) return false;
    } else if (port_host != p->db_port && !p->db_redirect_any_port) {
        return false;
    }
    if (!is_server_udp_dest(addr_host)) return false;

    idas_sbox_udp_start(p); 

    if (g_client_mode) {
        target_ip = htonl(idas_sbox_sbox_addr_host());
    } else {
        host = getNetHostAddr();
        if (host == 0) return false;
        target_ip = (uint32_t)host; /* network byte order */
    }
    memset(out, 0, sizeof(*out));
    out->sin_family = AF_INET;
    out->sin_addr.s_addr = target_ip;
    out->sin_port = htons(p->db_port);
    log_info(plfNetwork, "serverbox_emu(%s): TCP %u -> %u redirect to local DB",
             p->log_name, port_host, p->db_port);
    return true;
}
