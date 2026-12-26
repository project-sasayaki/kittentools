/*
 * Per-game ServerBox emulation profiles.
 */

#include <string.h>

#include "idasServerBoxCore.h"

/* ------------------------------------------------------------------------- */
/* ID5 (SBQZ)                                                                */

static const idas_sbox_watch_layout_t sbqz_watch_layout = {
    .msg_len       = 0x400,
    .req_magic     = "IDBR",
    .rep_magic     = "IDSR",
    .off_cmd       = 4,    
    .off_time      = 0x0c, 
    .off_flags     = 0x20, 
    .off_frame_ip  = 0x24, 
    .off_seat      = 0x2a, 
    .off_marker    = 0x2b, 
    .off_slot      = 0x2c, 
};

static const idas_sbox_db_entry_t sbqz_db_table[] = {
    /* ten best listing: empty table */
    { .cmd = 0x10, .req_len = 0x10c, .rep_len = 0x4e4, .rep_cmd = 0x11 },
    /* car best listing: empty table */
    { .cmd = 0x12, .req_len = 0x104, .rep_len = 0x654, .rep_cmd = 0x13 },
    /* ranking store: acknowledged but not inserted (no rank, no record file) */
    { .cmd = 0x63, .req_len = 0x038, .rep_len = 0x00c, .rep_cmd = 0x0f,
      .rep_d1 = 0xb, .rep_d2 = 0xa },
    /* echo request */
    { .cmd = 0x64, .req_len = 0x7f8, .rep_len = 0x7f8, .rep_cmd = 0x64 },
};

/* Peer-direction kinds (0x09/0x0c/0x0d): addressed to the paired machine's
 * game socket; never routed through the hub. */
static const uint8_t sbqz_peer_kinds[] = { 0x09, 0x0c, 0x0d };

static const idas_sbox_profile_t sbqz_profile = {
    .game_id = "SBQZ",
    .log_name = "ID5",

    .watch_port = 13347, /* game's port + 1 */
    .game_port = 13346,  /* the game's own cStoreServerMonitor bind */
    .db_port = 11876,    /* IniDB local DB */
    .alive_port = 11877, /* alive 0x20 echo */
    .stub_port = 40004,  /* loopback TCP the game dials at second-round start */

    .watch = &sbqz_watch_layout,
    .kind_auth = 0x0e,
    .kind_reply = 0x0f,
    .kind_pair = 0x04,
    .kind_hb = 0x10,
    .peer_kinds = sbqz_peer_kinds,
    .peer_kind_count = (int)(sizeof(sbqz_peer_kinds) / sizeof(sbqz_peer_kinds[0])),
    .forward_hb = true,     /* ID5: ALIVE frame is relayed to the partner too */
    .seat_max = 8,          /* seats 1&2 / 3&4 / 5&6 / 7&8 pair up */
    .client_max = 16,
    .client_timeout_ms = 20000,
    .keepalive_ms = 1000,

    .alive_exact_len = 0x20,

    .db_table = sbqz_db_table,
    .db_count = (int)(sizeof(sbqz_db_table) / sizeof(sbqz_db_table[0])),
};

/* ------------------------------------------------------------------------- */
/* ID4 (SBML)                                                                */

static const idas_sbox_watch_layout_t sbml_watch_layout = {
    .msg_len       = 0x400,
    .req_magic     = "IDBQ",
    .rep_magic     = "IDBQ",
    .off_cmd       = 4,
    .off_time      = 0x0c,
    .off_flags     = 0x20,
    .off_frame_ip  = 0x24,
    .off_seat      = 0x2a,
    .off_marker    = 0x2b,
    .off_slot      = 0x2c,
};

static const idas_sbox_db_entry_t sbml_db_table[] = {
    /* get_ranking (0x10): empty table */
    { .cmd = 0x10, .req_len = 0x0c4, .rep_len = 0x4e4, .rep_cmd = 0x11 },
    /* get_car_best (0x12): empty table */
    { .cmd = 0x12, .req_len = 0x0c4, .rep_len = 0x550, .rep_cmd = 0x13 },
    /* update_local_record (99): acknowledged but not ranked */
    { .cmd = 0x63, .req_len = 0x038, .rep_len = 0x00c, .rep_cmd = 0x0f,
      .rep_d1 = 0xb, .rep_d2 = 0xa },
    /* update_all_TA (100): empty table echo */
    { .cmd = 0x64, .req_len = 0x6f4, .rep_len = 0x6f4, .rep_cmd = 0x64 },
};


static const uint8_t sbml_peer_kinds[] = { 0x09, 0x0c, 0x0d };

static const idas_sbox_profile_t sbml_profile = {
    .game_id = "SBML",
    .log_name = "ID4",

    .watch_port = 13347, /* game's 13346 + 1 */
    .game_port = 13346,  /* game cStoreServerMonitor bind */
    .db_port = 10876,    /* LOGIN_PORT */
    .alive_port = 10877, /* (LOGIN_PORT + 1) */
    .stub_port = 0, 

    .watch = &sbml_watch_layout,
    .kind_auth = 0x0e,
    .kind_reply = 0x0f,
    .kind_pair = 0x04,
    .kind_hb = 0x10,
    .peer_kinds = sbml_peer_kinds,
    .peer_kind_count = (int)(sizeof(sbml_peer_kinds) / sizeof(sbml_peer_kinds[0])),
    .register_standalone = true,
    .forward_hb = false,
    .server_seat_filter = 0xff,
    .seat_max = 8,
    .client_max = 16,
    .client_timeout_ms = 20000,
    .keepalive_ms = 1000,

    .alive_exact_len = 0x20,

    .db_table = sbml_db_table,
    .db_count = (int)(sizeof(sbml_db_table) / sizeof(sbml_db_table[0])),
    .db_redirect_any_port = true, /* local DB port follows USERDB_SERVER_PORT_TCP */
};

/* ------------------------------------------------------------------------- */

const idas_sbox_profile_t *idas_sbox_profile_lookup(const char *game_id)
{
    if (game_id == NULL) return NULL;
    if (strncmp(game_id, "SBQZ", 4) == 0) return &sbqz_profile;
    if (strncmp(game_id, "SBML", 4) == 0) return &sbml_profile;
    return NULL;
}
