// TinyUSB's settings (lib/tinyusb). It looks for this file by name.
// docs/usb.md.
#ifndef NETDMD_TUSB_CONFIG_H
#define NETDMD_TUSB_CONFIG_H

#define CFG_TUSB_MCU OPT_MCU_STM32F4
#define CFG_TUSB_OS OPT_OS_NONE
#define CFG_TUSB_DEBUG 0

#define CFG_TUD_ENABLED 1
#define CFG_TUD_MAX_SPEED OPT_MODE_FULL_SPEED
#define CFG_TUD_ENDPOINT0_SIZE 64

// One function: a network adapter. The chip's full-speed USB has no DMA, so
// the buffers can be anywhere. 2048 is the smallest block the standard
// allows; one holds a full Ethernet frame. Two each way: one is on the wire
// while the other is filled or read.
#define CFG_TUD_NCM 1
#define CFG_TUD_NCM_OUT_NTB_MAX_SIZE 2048
#define CFG_TUD_NCM_IN_NTB_MAX_SIZE 2048
#define CFG_TUD_NCM_OUT_NTB_N 2
#define CFG_TUD_NCM_IN_NTB_N 2

#endif  // NETDMD_TUSB_CONFIG_H
