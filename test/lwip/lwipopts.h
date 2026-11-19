#ifndef WEBSERVER_TEST_LWIP_LWIPOPTS_
#define WEBSERVER_TEST_LWIP_LWIPOPTS_

// lwIP for the lwip backend's host test: NO_SYS, IPv4, TCP, the loopback
// netif (127.0.0.1) and a small send buffer, so that responses go out in
// several parts. LWIP_ALTCP comes from the build (0 and 1 are tested).

#define NO_SYS 1
#define SYS_LIGHTWEIGHT_PROT 0
#define LWIP_NETCONN 0
#define LWIP_SOCKET 0
#define LWIP_IPV4 1
#define LWIP_IPV6 0
#define LWIP_TCP 1
#define LWIP_UDP 0
#define LWIP_ARP 0
#define LWIP_ICMP 0
#define LWIP_DHCP 0
#define LWIP_HAVE_LOOPIF 1
#define LWIP_NETIF_LOOPBACK 1
#define LWIP_LOOPBACK_MAX_PBUFS 64

#define MEM_ALIGNMENT 8
#define MEM_SIZE (64 * 1024)
#define MEMP_NUM_PBUF 64
#define MEMP_NUM_TCP_PCB 12
#define MEMP_NUM_TCP_PCB_LISTEN 2
#define MEMP_NUM_TCP_SEG 64
#define PBUF_POOL_SIZE 64

#define TCP_MSS 536
#define TCP_SND_BUF (2 * TCP_MSS)
#define TCP_SND_QUEUELEN 16
#define TCP_WND (4 * TCP_MSS)
#define LWIP_TCP_KEEPALIVE 0

#define LWIP_STATS 0
#define LWIP_DEBUG 0

#endif  // WEBSERVER_TEST_LWIP_LWIPOPTS_
