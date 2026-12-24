// LwIP options for the netdmd firmware.
//
// STM32Ethernet's lwipopts.h includes a file of this name instead of its
// defaults when one is on the include path. Every value here is explained in
// docs/platform.md, "LwIP memory".
//
// How the stack is run decides most of this file: LwIP has no operating
// system under it (NO_SYS) and is called only from the main loop, never from
// an interrupt. A received frame is copied out of the MAC's ring, handed to
// the sink and freed before the next one is looked at, so LwIP itself holds
// almost nothing.
#ifndef NETDMD_STM32LWIPOPTS_H
#define NETDMD_STM32LWIPOPTS_H

// ---- How it runs -----------------------------------------------------------
#define NO_SYS 1
#define SYS_LIGHTWEIGHT_PROT 0  // nothing calls LwIP from an interrupt
#define LWIP_NETCONN 0
#define LWIP_SOCKET 0
#define LWIP_NOASSERT 1
// LWIP_DEBUG stays undefined: its output path is printf, which allocates.

// ---- Memory ----------------------------------------------------------------
#define MEM_ALIGNMENT 4
// LwIP's own heap, a static array, not the C heap. Holds what netdmd sends:
// DHCP, DNS, SNTP, acknowledgements and the replies sinks write, until the
// peer acknowledges them.
#define MEM_SIZE (8 * 1024)
// Buffers for received frames. One frame is in LwIP at a time (see above), so
// this is not the burst buffer: that is ETH_RXBUFNB in hal_conf_custom.h.
// Four is the least LwIP's own check accepts for the TCP window below.
#define PBUF_POOL_SIZE 4
// A whole Ethernet frame in one buffer, the size of the MAC's own buffers, so
// a datagram reaches its sink without being copied together first.
#define PBUF_POOL_BUFSIZE 1524
#define MEMP_NUM_PBUF 8
// DHCP, DNS, SNTP and up to four listening ports (sockets.h).
#define MEMP_NUM_UDP_PCB 8
// Open connections and listening ports: kMaxTcpConnections and
// kMaxTcpListeners in sockets.h. A connection LwIP is still closing counts
// here too; LwIP reuses the oldest of those when it runs out.
#define MEMP_NUM_TCP_PCB 24
#define MEMP_NUM_TCP_PCB_LISTEN 6
// Queued pieces of outgoing TCP data, over all connections. At least
// TCP_SND_QUEUELEN (below).
#define MEMP_NUM_TCP_SEG 40

// ---- IP --------------------------------------------------------------------
#define LWIP_ARP 1
#define LWIP_ICMP 1  // answers ping
#define LWIP_RAW 0
// Multicast group membership, for listenUdpGroup() (mDNS). The all-hosts
// group and one for mDNS, on each of the two interfaces, two spare.
#define LWIP_IGMP 1
#define MEMP_NUM_IGMP_GROUP 6
// A fragmented datagram is dropped. Every sender netdmd knows keeps to one
// Ethernet frame (DDP: 1440 data bytes). Reassembly would hold up to ten pool
// buffers per datagram and need a 12 KB buffer to hand it over in one piece.
#define IP_REASSEMBLY 0
#define IP_FRAG 0

// ---- DHCP, DNS -------------------------------------------------------------
#define LWIP_DHCP 1
// Bind as soon as the server acknowledges. The address-conflict probe adds
// several seconds to every start and every cable re-plug.
#define LWIP_DHCP_DOES_ACD_CHECK 0
#define LWIP_AUTOIP 0
// Time servers the DHCP server offers (option 42) go to dhcp_set_ntp_servers()
// in sntp.cpp.
#define LWIP_DHCP_GET_NTP_SRV 1
#define LWIP_DHCP_MAX_NTP_SERVERS 2
#define LWIP_NETIF_HOSTNAME 1
#define LWIP_DNS 1
#define DNS_TABLE_SIZE 2
#define DNS_MAX_NAME_LENGTH 64

// ---- UDP -------------------------------------------------------------------
#define LWIP_UDP 1

// ---- TCP -------------------------------------------------------------------
#define LWIP_TCP 1
#define TCP_MSS (1500 - 40)
// Four segments. The window bounds how many segments one sender can have on
// the wire at once, and so how much of the MAC's ring one connection can
// fill. On a LAN it is no limit on throughput: the loop takes a segment and
// reopens the window within a millisecond or two.
#define TCP_WND (4 * TCP_MSS)
// The most a sink can have queued on a connection, in bytes and in pieces.
// Replies go out at once (no Nagle delay), and then LwIP keeps every write()
// as a piece of its own until the peer acknowledges it. 32 pieces let a sink
// answer in many small writes; the LwIP default for this buffer would be 8.
#define TCP_SND_BUF (4 * TCP_MSS)
#define TCP_SND_QUEUELEN 32
// A segment that arrives ahead of a missing one is dropped and sent again.
// With a four-segment window that costs at most three segments, and nothing
// received ever waits in the pool.
#define TCP_QUEUE_OOSEQ 0
#define TCP_LISTEN_BACKLOG 0
// Per-connection keep-alive, set in sockets.cpp: a peer that vanished without
// closing is noticed and its sink gets closed().
#define LWIP_TCP_KEEPALIVE 1
#define LWIP_RANDOMIZE_INITIAL_LOCAL_PORTS 1

// ---- Interface -------------------------------------------------------------
// The driver reconfigures the MAC from this callback when the link changes.
#define LWIP_NETIF_LINK_CALLBACK 1
#define LWIP_NETIF_STATUS_CALLBACK 0

// ---- Checksums ---------------------------------------------------------------
// On the wire the MAC computes and checks them; a packet over WiFi passes no
// MAC, so LwIP has to. Compiled in, and switched per interface: EspWifi turns
// them off for the wired one (docs/wifi.md, "What the platform has to
// provide").
#define CHECKSUM_GEN_IP 1
#define CHECKSUM_GEN_UDP 1
#define CHECKSUM_GEN_TCP 1
#define CHECKSUM_GEN_ICMP 1
#define CHECKSUM_CHECK_IP 1
#define CHECKSUM_CHECK_UDP 1
#define CHECKSUM_CHECK_TCP 1
#define LWIP_CHECKSUM_CTRL_PER_NETIF 1

// ---- Statistics: high-water marks and drop counts for the console ----------
#define LWIP_STATS 1
#define LWIP_STATS_DISPLAY 0
#define MEM_STATS 1
#define MEMP_STATS 1
#define IP_STATS 1
#define UDP_STATS 1
#define TCP_STATS 1
#define LINK_STATS 0
#define ETHARP_STATS 0
#define IPFRAG_STATS 0
#define ICMP_STATS 0
#define SYS_STATS 0

// ---- Read by STM32Ethernet's driver (utility/ethernetif.cpp) ---------------
// The Nucleo's PHY is wired RMII. ETH_INPUT_USE_IT stays undefined: the MAC
// is polled from the main loop and its interrupt is never enabled.
#define ETHERNET_RMII_MODE_CONFIGURATION 1

#endif  // NETDMD_STM32LWIPOPTS_H
