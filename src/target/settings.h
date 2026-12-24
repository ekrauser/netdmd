// What differs from one display to the next. To change something, do not edit
// this file: copy the lines you want into settings_local.h beside it, which
// git ignores.
#pragma once

#include "netdmd/idle/local_time.h"

#if __has_include("settings_local.h")
#include "settings_local.h"
#endif

// The time server asked first: a host name or an address, or nullptr for
// none. Servers that the router offers (DHCP option 42) are asked after it.
#ifndef NETDMD_TIME_SERVER
#define NETDMD_TIME_SERVER "time.cloudflare.com"
#endif

// The clock's time zone: one of netdmd::idle::zones (lib/idle, local_time.h),
// or minutes east of UTC and a daylight-saving rule, for example
//   (netdmd::idle::Zone{60, netdmd::idle::DstRule::None})
#ifndef NETDMD_TIME_ZONE
#define NETDMD_TIME_ZONE netdmd::idle::zones::kUtc
#endif

// true: 21:41. false: 9:41 PM. Home Assistant can change it until the next
// start.
#ifndef NETDMD_CLOCK_24H
#define NETDMD_CLOCK_24H true
#endif
