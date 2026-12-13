// SPDX-License-Identifier: GPL-3.0-or-later
// PanoTune Clean-Room Bare-Metal TCP/IPv4, DHCP/APIPA, ARP, ICMP, DNS, mDNS Stack

#ifndef NET_STACK_H
#define NET_STACK_H

#include <stdint.h>

#define NET_MAX_TCP_SOCKS   10u
#define NET_TCP_RX_SIZE     32768u
#define NET_TCP_TX_SIZE     16384u
#define NET_RING_ARENA_BASE 0x40300000u
#define NET_MAX_LISTENERS   4u
#define NET_MAX_UDP_BINDS   8u

typedef enum {
    TCP_CLOSED = 0,
    TCP_LISTEN,
    TCP_SYN_WAIT_ARP,
    TCP_SYN_SENT,
    TCP_SYN_RCVD,
    TCP_ESTABLISHED,
    TCP_FIN_WAIT_1,
    TCP_FIN_WAIT_2,
    TCP_CLOSE_WAIT,
    TCP_LAST_ACK,
    TCP_TIME_WAIT
} tcp_state_t;

typedef void (*net_tcp_accept_cb_t)(int sock_id, void *ctx);
typedef void (*net_udp_rx_cb_t)(uint32_t src_ip, uint16_t src_port,
                                const uint8_t *data, uint32_t len, void *ctx);

#ifdef NET_HOST_TEST
typedef int (*net_host_tx_cb_t)(const uint8_t *frame, uint32_t len, void *ctx);
void net_test_set_hooks(net_host_tx_cb_t tx_cb, void *tx_ctx);
void net_test_set_time_us(uint32_t now_us);
void net_test_inject_rx(const uint8_t *frame, uint32_t len);
#endif

static inline uint32_t net_ip4(uint8_t a, uint8_t b, uint8_t c, uint8_t d)
{
    return ((uint32_t)a << 24) | ((uint32_t)b << 16) | ((uint32_t)c << 8) | (uint32_t)d;
}

void     net_init(const uint8_t mac[6], uint32_t ip, uint32_t mask, uint32_t gw, uint32_t dns);
void     net_poll(void);
void     net_poll_rx(void);
uint32_t net_now_ms(void);

int      net_is_ready(void);
uint32_t net_get_ip(void);
uint32_t net_get_mask(void);
uint32_t net_get_gw(void);
uint32_t net_get_dns(void);
void     net_get_mac(uint8_t out[6]);
uint32_t net_rx_count(void);
uint32_t net_tx_count(void);

// UDP & DNS API
int      net_udp_bind(uint16_t port, net_udp_rx_cb_t cb, void *ctx);
void     net_udp_unbind(uint16_t port);
int      net_udp_send(uint32_t dst_ip, uint16_t src_port, uint16_t dst_port,
                      const uint8_t *data, uint32_t len);
int      net_parse_ipv4(const char *s, uint32_t *ip_out);
int      net_dns_resolve(const char *host, uint32_t *ip_out, uint32_t timeout_ms);
int      net_dns_start(const char *host, uint32_t *ip_immediate);
int      net_dns_poll(uint32_t *ip_out);
void     net_dns_cancel(void);
void     net_mdns_set_identity(const char *hostname, const char *instance_name);
void     net_mdns_register_svc(const char *svc_type, uint16_t port, const char *txt);

// RFC 793 TCP Socket API
int         net_tcp_listen(uint16_t port, net_tcp_accept_cb_t accept_cb, void *ctx);
void        net_tcp_unlisten(uint16_t port);
int         net_tcp_connect(uint32_t dst_ip, uint16_t dst_port);
int         net_tcp_send(int sock_id, const void *data, uint32_t len);
int         net_tcp_recv(int sock_id, void *out, uint32_t max_len);
int         net_tcp_peek(int sock_id, void *out, uint32_t max_len);
uint32_t    net_tcp_avail(int sock_id);
uint32_t    net_tcp_tx_free(int sock_id);
tcp_state_t net_tcp_state(int sock_id);
void        net_tcp_close(int sock_id);
void        net_tcp_abort(int sock_id);
uint32_t    net_tcp_peer_ip(int sock_id);
uint16_t    net_tcp_peer_port(int sock_id);

#endif
