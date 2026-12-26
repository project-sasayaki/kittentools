#pragma once

#include <stdbool.h>
#include <stdint.h>

#include <winsock2.h>

struct _IDAS_InitialData;

void idasServerBoxEmuInit(const struct _IDAS_InitialData *init);

bool idasServerBoxEmuEnabled(void);

void idasServerBoxEmuObserveRecvfrom(const char *buf, int len,
                                     const struct sockaddr *from, int result);

bool idasServerBoxEmuUdpRedirect(uint32_t addr_host, uint16_t port_host,
                                 const unsigned char *buf, int len,
                                 uint32_t *new_addr_host, uint16_t *new_port_host);

bool idasServerBoxEmuConnect(uint32_t addr_host, uint16_t port_host,
                             SOCKADDR_IN *out);
