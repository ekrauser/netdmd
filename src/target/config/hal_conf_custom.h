// HAL configuration for the netdmd firmware environment.
//
// The Arduino STM32 core includes a file of this name instead of its default
// HAL configuration when one is on the include path (system/STM32F4xx/
// stm32f4xx_hal_conf.h). The default defines the Ethernet buffer counts
// without an #ifndef, so a -D flag cannot change them; this file takes the
// default whole and replaces only those two values.
//
// It is on the include path of [env:nucleo_f439zi] only. The bring-up
// firmware keeps the core's defaults.
#ifndef NETDMD_HAL_CONF_CUSTOM_H
#define NETDMD_HAL_CONF_CUSTOM_H

#include "stm32f4xx_hal_conf_default.h"

// Receive ring of the Ethernet MAC: frames wait here between two passes of
// the main loop. This is the burst buffer of the whole receive path, because
// LwIP runs in the loop and queues nothing itself. Sizing in docs/platform.md.
// Each buffer is ETH_RX_BUF_SIZE (1524) bytes of main RAM.
#undef ETH_RXBUFNB
#define ETH_RXBUFNB 16U

// Transmit ring. netdmd sends little: acknowledgements, handshake replies,
// DHCP, DNS, SNTP.
#undef ETH_TXBUFNB
#define ETH_TXBUFNB 4U

#endif  // NETDMD_HAL_CONF_CUSTOM_H
