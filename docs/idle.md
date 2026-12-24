# Idle content

What the display shows when nobody is sending: a clock, and two status
screens. It is the `Idle` source of the compositor, so it is on the panel
whenever no stream and no pinball host is live, and it comes back by itself
when one stops.

The code is `lib/idle`, portable C++17 in namespace `netdmd::idle`. Include
`netdmd/idle.h`. It uses no heap, reads no clock and touches no hardware: the
time and the network facts are handed to it.

Status, 2026-12-23: on the board and in the simulator, both with the animated
clock.

## Screens

Pictures are the renderer's own output, one dot per LED
([how to make them](#looking-at-the-screens-without-a-board)).

**Clock.** Hours and minutes in 22-row digits, a colon that blinks, and one
line with the weekday and date.

![Clock, 12-hour](img/idle-clock.png)

![Clock, 24-hour with the ISO date style](img/idle-clock-24h.png)

- Digits use rows 0 to 21, rows 22 and 23 stay dark, the date line uses rows
  24 to 31.
- The time and its AM/PM marker are centred together. In 12-hour mode the
  hour has no leading zero, so the group shifts by 10 pixels when the hour
  goes from one digit to two (at 10:00 and at 1:00).
- With `blink_colon` the colon is lit during even seconds and dark during odd
  ones. It keeps its room when dark: the digits do not move.

**Animated clock.** What the board shows: `animate_ms` 50, set in
`src/target/main.cpp`.

![Animated clock](img/idle-clock-animated.png)

![Digits rolling at the full hour](img/idle-clock-animated-roll.png)

- Digits run from amber through pink to violet, a glint crosses them every
  seven seconds, and a digit that changes rolls in from below in the first
  0.8 s of its minute. When the hour gains or loses a digit, in 12-hour mode,
  nothing rolls.
- The colon dims and brightens once a second. `blink_colon` false keeps it lit.
- Row 23 is the minute, filling from left to right.
- Behind it 48 stars twinkle, and one falls every nine seconds.
- Its colours are fixed, in `lib/idle/src/animated_clock.cpp`; `time_color`
  and `date_color` belong to the plain clock.
- Integer arithmetic only, so the board, the simulator and the tests draw the
  same picture.

**No time yet.** Shown while the `TimeSource` has no time. The second line is
how far the network got, since the network is where the time comes from: the
address, or `no address`, or `no link`.

![No time yet](img/idle-no-time.png)

**Network.** Hostname, firmware version, IPv4 address, link state. Shown for
the first 10 seconds after start and whenever the board asks for it.

![Network screen](img/idle-network.png)

A hostname too long for the room left of the version is cut, not drawn over
it. Without an address the second line reads `no address`; with the link down
the third reads `no link`.

### Which screen

`Renderer::render` picks one on every call, first match wins:

1. Network, for `boot_status_ms` after the first `render()`, and for the
   duration given to `showNetwork()`.
2. No time yet, while `TimeSource::utcSeconds` returns false.
3. Clock.

### When it redraws

`render()` draws the whole frame and returns true only when the picture
changed; otherwise it returns false and does not touch the frame.

| Screen | Redraws when |
|---|---|
| Animated clock | every `animate_ms`; once a second after `setHidden(true)`, while something else has the display |
| Clock, `blink_colon` on | the second changes (the colon toggles): once a second |
| Clock, `blink_colon` off | the minute changes |
| No time yet, Network | the network status changes |
| Any | the screen changes, the settings change, `invalidate()` is called |

A `setSettings` or `setNetwork` with values equal to the current ones causes
no redraw, so the board may call them on every pass of its loop.

## Using it

```cpp
#include "netdmd/compositor.h"
#include "netdmd/idle.h"

static netdmd::idle::SyncedClock wall_clock;
static netdmd::idle::Renderer idle(wall_clock);
static netdmd::Compositor compositor;
static netdmd::idle::Feed idle_feed(idle, compositor);  // holds a Frame: static
static netdmd::Frame shown;

void loop() {
  const std::uint32_t now = millis();

  // When a time sync answers:  wall_clock.set(utc_seconds, now);

  netdmd::idle::NetworkStatus net;       // hostname and version are filled in
  net.link_up = /* link state */;
  if (/* has an address */) net.setAddress(192, 168, 1, 57);
  idle.setNetwork(net);

  // On a button press:  idle.showNetwork(now);

  idle_feed.tick(now);                   // submits as Source::Idle on change
  if (compositor.poll(now, shown)) panel.show(shown);
}
```

`Feed::tick` is `Renderer::render` into a frame the feed owns, followed by
`FrameTarget::submit(Source::Idle, ...)` when it returned true. A caller that
has its own frame can call `render(now_ms, frame)` directly.

Keep calling `tick` while a stream or the pinball host owns the display. It
costs a comparison per call plus one redraw and one 12 KB copy a second, and
it means the frame the compositor falls back to is the current time, not the
time the stream started.

## What the board and the simulator provide

| What | How |
|---|---|
| The wall-clock time | A `TimeSource` (`netdmd/idle/time_source.h`): `bool utcSeconds(uint32_t now_ms, int64_t& utc_seconds)`. UTC seconds since 1970. Return false until the time is known. |
| The monotonic time | `now_ms` on every `render()` or `tick()` call, the same millisecond count the rest of the core takes. It may wrap. |
| The network facts | A `NetworkStatus`, passed to `Renderer::setNetwork`. |
| A reason to show the network screen | `Renderer::showNetwork(now_ms)` from a button or a command. Optional. |
| Storage | `Renderer` is 128 bytes and `SyncedClock` 24. `Feed` is 12 KB (it holds a `Frame`): static or a member of a long-lived object, never on the stack. |

`SyncedClock` is a ready `TimeSource` for the usual arrangement: call
`set(utc_seconds, at_ms)` whenever the time is learned (an NTP answer on the
board, `time()` in the simulator) and it counts on from there with `now_ms`.
It follows the 49.7-day wrap of the counter as long as it is asked at least
once every 24 days, which the renderer does on every call. A `now_ms` earlier
than one it has already seen holds the time instead of moving it. A board
with a real-time clock of its own can implement `TimeSource` directly and
ignore `now_ms`.

`NetworkStatus` fields:

| Field | Default | Meaning |
|---|---|---|
| `hostname` | `config::kHostname` (`netdmd`) | Up to 31 characters. `setHostname()` copies and cuts. |
| `version` | `netdmd::version()` | Up to 23 characters. `setVersion()` copies and cuts. |
| `link_up` | false | The Ethernet link is up. |
| `has_address`, `address[4]` | false, 0.0.0.0 | IPv4 address, first octet first. `setAddress(a, b, c, d)` sets both; `clearAddress()` clears both. |

The renderer does not switch to the network screen by itself when the address
changes. If that is wanted (a new DHCP lease, the link coming back), the board
calls `showNetwork()` at that moment.

## Settings

`netdmd::idle::Settings`, passed to the `Renderer` constructor or to
`setSettings()`. They are a plain struct in RAM: nothing stores them, and
loading them from an SD card or flash belongs to the runtime configuration
that `config.h` says comes later.

| Setting | Default | Meaning |
|---|---|---|
| `zone` | `zones::kCentral` | The time zone: a standard offset in minutes east of UTC and a daylight-saving rule. |
| `hour24` | false | false shows `3:41 PM`, true shows `15:41`. |
| `blink_colon` | true | The colon is lit during even seconds only. false keeps it lit and cuts redraws to one a minute. |
| `date_style` | `WeekdayMonthDay` | `WeekdayMonthDay`: `Wednesday, Dec 23`. `WeekdayDayMonth`: `Wednesday, 23 Dec`. `Iso`: `Wed 2026-12-23`. |
| `animate_ms` | 0 | 0 is the plain clock. Any other value is the animated clock and the milliseconds between its frames. |
| `boot_status_ms` | 10000 | How long the network screen stays up after start. 0 skips it. Read at the first `render()`. |
| `time_color` | 255, 96, 0 | Clock digits and colon. |
| `date_color` | 150, 150, 150 | Date line and AM/PM marker. |
| `title_color` | 255, 96, 0 | Hostname, and the words `No time yet`. |
| `text_color` | 150, 150, 150 | Address and firmware version. |
| `good_color` | 0, 190, 70 | `link up`. |
| `bad_color` | 230, 50, 20 | `no link`, `no address`. |

The background is always black. Colours are the RGB values written into the
`Frame`; gamma and brightness are the panel driver's.

On the board, the zone and 12 or 24 hours come from `src/target/settings.h`:
UTC and 24 hours, until you say otherwise in `src/target/settings_local.h`:

```cpp
#pragma once
#define NETDMD_TIME_ZONE netdmd::idle::zones::kEastern
#define NETDMD_CLOCK_24H false
```

Zone presets, in `netdmd::idle::zones`:

| Preset | Offset | Rule | IANA zone it matches |
|---|---|---|---|
| `kEastern` | -300 | US | America/New_York |
| `kCentral` | -360 | US | America/Chicago |
| `kMountain` | -420 | US | America/Denver |
| `kArizona` | -420 | none | America/Phoenix |
| `kPacific` | -480 | US | America/Los_Angeles |
| `kAlaska` | -540 | US | America/Anchorage |
| `kHawaii` | -600 | none | Pacific/Honolulu |
| `kUtc` | 0 | none | UTC |

Any other zone without daylight saving is `Zone{offset_minutes,
DstRule::None}`. Zones with another country's rule need a new `DstRule`.

## Local time

`toLocal(utc_seconds, zone)` in `netdmd/idle/local_time.h` gives year, month,
day, hour, minute, second, weekday, whether daylight-saving time is in force,
and the offset in force. There is no zone database on the board.

`DstRule::UnitedStates` is the rule in force since 2007: forward at 02:00
local standard time on the second Sunday in March, back at 02:00 local
daylight time on the first Sunday in November. On the spring day the clock
reads 1:59:59 and then 3:00:00; on the autumn day the hour from 1:00 runs
twice.

Limits:

- The 2007 rule is applied to every year. Dates before 2007 that fell under
  the older rule come out wrong. A clock does not show them.
- If the law changes, the rule here has to change with it: nothing updates it
  from outside.
- No leap seconds, as in Unix time.

The calendar arithmetic (days since 1970 to a date and back) counts years
from 1 March so the leap day falls last. It was written from the description
in Howard Hinnant's "chrono-Compatible Low-Level Date Algorithms"
(<https://howardhinnant.github.io/date_algorithms.html>), not copied.

Verified on 2026-12-23 by `test/test_idle_time`:

- Both changes in 2026 (8 March, 1 November: the earliest dates the rule can
  give) and 2027 (14 March, 7 November: the latest), to the second, with the
  expected values taken from the IANA database through Python's `zoneinfo`.
- The year end, 29 February 2028, the absent 29 February 2100, a time past
  the 32-bit limit in 2038, and a time before 1970.
- Every day from 1890 to 2110 against a calendar walked one day at a time.
- All seven presets against the host's zone database (glibc `localtime_r`),
  every 3599 seconds from 2007-01-01 to 2038-01-01: 1.9 million comparisons,
  no difference. The test skips itself on a host without a zone database.

## Drawing helpers

`Canvas` (`netdmd/idle/canvas.h`) draws on a `Frame`:

| Call | Draws |
|---|---|
| `pixel(x, y, c)` | One pixel |
| `hline`, `vline` | A line of a given length |
| `fillRect(x, y, w, h, c)` | A filled rectangle |
| `rect(x, y, w, h, c)` | A one-pixel outline |
| `text(x, y, s, font, c)` | Text from its top-left corner; returns the x after the last glyph |
| `textAligned(x, y, align, s, font, c)` | Text starting at, centred on, or ending at x |
| `clear(c)` | Fills the clip rectangle |
| `setClip(x, y, w, h)`, `resetClip()` | Limits all drawing to a rectangle |

Every call clips. Coordinates may be anything, the ends of the `int` range
included; what falls outside the clip rectangle or the frame is dropped. Text
writes only the lit pixels of a glyph, so the background shows through.
`textWidth(font, s)` gives a string's width without drawing it.

## Fonts

Both fonts are this project's own bitmaps, drawn for this display on
2026-12-23. No font was vendored, so there is no licence file. The source
files hold each glyph as binary literals, one row per line, which read as a
picture and can be edited by hand.

| Font | File | Glyphs | Cell |
|---|---|---|---|
| `kFontDigits` | `lib/idle/src/font_digits.cpp` | `0` to `9` and `:` | Digits 16 wide, 22 high, 4-pixel strokes; colon 4 wide; 4 pixels between glyphs |
| `kFontSmall` | `lib/idle/src/font_small.cpp` | ASCII 32 to 126, and a box for any other code | Proportional, 1 to 5 wide; capitals 7 high; one more row for descenders; digits all 5 wide; 1 pixel between glyphs |

On the 2.5 mm pitch panels a clock digit is 40 mm wide and 55 mm high with
10 mm strokes, and capitals in the date line are 17.5 mm high. By the sign
maker's rule of thumb of 25 mm of letter height for every 3 m of comfortable
reading distance, that puts the time at about 6.5 m and the date line at about
2 m. That is arithmetic, not a measurement: the fonts have been judged on the
rendered pictures above and not on the panel.

Text outside ASCII is not supported: each byte of a UTF-8 sequence draws the
box.

### Memory

Measured on 2026-12-23 from a build for the board (`ststm32` 20.1.0,
`arm-none-eabi-g++` 12.3.1, PlatformIO's default `-Os`), with
`arm-none-eabi-size` and `arm-none-eabi-nm`.

| | Flash, bytes | RAM, bytes |
|---|---|---|
| `kFontDigits`: bitmaps 484, widths 11, descriptor 16 | 511 | 0 |
| `kFontSmall`: bitmaps 768, widths 96, descriptor 16 | 880 | 0 |
| **Fonts together** | **1391** | **0** |
| All of `lib/idle`, fonts included | 6573 | 0 |
| A `Renderer` | | 128 |
| A `SyncedClock` | | 24 |
| A `Feed` (one `Frame`) | | 12296 |

The library has no static data in RAM. What it uses is the objects the board
declares.

## Looking at the screens without a board

The render test writes every screen as a PPM when asked:

```bash
mkdir -p out
NETDMD_IDLE_PPM_DIR=$PWD/out pio test -e native -f test_idle_render
```

This writes twelve 768x192 files to `out/` (`clock-12h.ppm`, `clock-24h.ppm`,
`no-time.ppm`, `network.ppm`, and variants), each LED drawn as a dot. `out/`
and `*.ppm` are ignored by git. The pictures on this page are those files
converted with ImageMagick:

```bash
convert out/clock-12h.ppm docs/img/idle-clock.png
convert out/clock-24h.ppm docs/img/idle-clock-24h.png
convert out/no-time.ppm   docs/img/idle-no-time.png
convert out/network.ppm   docs/img/idle-network.png
convert out/clock-animated.ppm      docs/img/idle-clock-animated.png
convert out/clock-animated-roll.ppm docs/img/idle-clock-animated-roll.png
```

Without the variable the test renders the same screens and writes nothing.

## Tests

`pio test -e native` runs them with the rest.

| Suite | Covers |
|---|---|
| `test/test_idle_draw` | Text metrics of both fonts. Every glyph's data against its declared width. Exact pixels of drawn text. Alignment. Rectangles and lines. Clipping at the left, right, top and bottom edges and the corners, far outside, and at the ends of the `int` range, with guard bytes either side of the frame. The clip rectangle. |
| `test/test_idle_time` | The calendar, the zones and the daylight-saving rule as listed under [Local time](#local-time). `SyncedClock`: not set, counting on, the counter's wrap, a timestamp from before the sync. |
| `test/test_idle_render` | The words on the clock in 12-hour and 24-hour mode and each date style; every date line fits in 128 pixels. Screen layout and colours. The network and "No time yet" screens against the same words drawn by hand. Which screen shows when, including across a wrap of `now_ms`. No redraw within an unchanged second; one redraw a second with the blinking colon and one a minute without. Redraw on each setting. The animated clock: the plain clock's digits are all lit in it, it covers every pixel, digits stay in their rows while they roll, and when it redraws, hidden or not. `Feed` into a mock target and into the real `Compositor`. |

On 2026-12-23: 70 tests in these three suites pass, and the same tests pass
built with `-fsanitize=address,undefined`.

On the board, 2026-12-23: with the animated clock redrawing once a second
behind a 20 frames a second stream, the longest pass of the main loop was
3.4 ms, about what it was before (3.6 ms), with no panel overruns and nothing
dropped.

## Compositor

`lib/compositor` belongs to this module for bug fixes. One was made on
2026-12-23:

- A Stream or Pinball source that timed out without a `release()` stayed
  marked as having a frame. Its age is an unsigned difference of millisecond
  counts, so 49.7 days later, when the counter came round to the time of its
  last frame, it counted as live again and took the display back with that
  old frame for one timeout. `Compositor::poll` now drops a source it finds
  past its timeout until the source submits again.
  `test_timed_out_source_stays_gone_across_wrap` in `test/test_compositor`
  fails without the fix.

Priority, timeouts and the meaning of `poll()`'s return value are unchanged.

## Open

- Decide what triggers the network screen on demand. The shield has MENU and
  OPTION buttons and the Nucleo a USER button (`hardware.md`).
