#pragma once

#include <winsock2.h>
#include <windows.h>
#include <stdint.h>
#include <stdbool.h>

typedef struct {
    int msg_len;            
    const char *req_magic;
    const char *rep_magic;
    int off_cmd;
    int off_time;
    int off_flags;
    int off_frame_ip; 
    int off_seat;
    int off_marker;
    int off_slot;
} idas_sbox_watch_layout_t;

typedef struct {
    uint16_t cmd;
    uint16_t req_len;
    uint16_t rep_len;
    uint16_t rep_cmd;
    uint16_t rep_arg;
    uint32_t rep_d1;
    uint32_t rep_d2;
} idas_sbox_db_entry_t;

typedef struct {
    const char *game_id;
    const char *log_name;

    uint16_t watch_port;
    uint16_t game_port;
    uint16_t db_port;
    uint16_t alive_port;
    uint16_t stub_port;

    const idas_sbox_watch_layout_t *watch;
    uint8_t kind_auth;
    uint8_t kind_reply; 
    uint8_t kind_pair;
    uint8_t kind_hb;
    const uint8_t *peer_kinds;
    int peer_kind_count;
    bool register_standalone;
    bool forward_hb;
    uint8_t server_seat_filter;
    int seat_max;
    int client_max;
    DWORD client_timeout_ms;
    DWORD keepalive_ms;

    int alive_exact_len;

    const idas_sbox_db_entry_t *db_table;
    int db_count;
    bool db_redirect_any_port;
} idas_sbox_profile_t;

const idas_sbox_profile_t *idas_sbox_profile_lookup(const char *game_id);


void idas_sbox_select_profile(const idas_sbox_profile_t *p, bool is_client,
                              uint32_t sbox_addr_host);
bool idas_sbox_is_client(void);
uint32_t idas_sbox_sbox_addr_host(void);
uint32_t idas_sbox_server_ip_host(void);
void idas_sbox_udp_start(const idas_sbox_profile_t *p);
void idas_sbox_observe_recvfrom(const idas_sbox_profile_t *p, const char *buf,
                                int len, const SOCKADDR *from, int result);
bool idas_sbox_redirect_sendto(const idas_sbox_profile_t *p, uint32_t addr_host,
                               uint16_t port_host, const unsigned char *buf,
                               int len, uint32_t *new_addr_host,
                               uint16_t *new_port_host);
bool idas_sbox_connect(const idas_sbox_profile_t *p, uint32_t addr_host,
                       uint16_t port_host, SOCKADDR_IN *out);
