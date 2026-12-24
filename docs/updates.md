# Updates over the network

New firmware for the display goes in over the network, by cable or WiFi. The
board's firmware and the WiFi module's are **one update**: one file, one
version, one command. If the new version does not work, both chips go back to
the one before. The programming port is needed for the first installation and
for rescue.

[Tests on the display](#tests-on-the-display) has what was tried on the real
one.

## Installing an update

On Linux or in WSL, in the repo, with [a signing key](#the-signing-key):

```bash
tools/netdmd_update.py build
tools/netdmd_update.py push <address of the display>
```

`build` takes about half a minute and writes two files into `out/`, named
after the version (`0.2.0+g` and the commit; `.dirty` if something was not
committed). `push` sends the newest one, or the file named after the address.

`push` then waits until the display has kept the new version, and says so.
With the WiFi module's firmware unchanged that is about half a minute after
the restart; with a new one, a minute. While the module is being programmed
a display on WiFi cannot be reached.

```bash
tools/netdmd_update.py status <address of the display>
```

prints the version, the slot, whether the version is confirmed, whether the
WiFi module matches, and whether the last update went back. A second line has
the clock in use and since when, and on WiFi the signal, the rate of the link
to the module, the clock's measured error, and the frames damaged on the link
and dropped by the module.

An update is refused while a pinball host is sending, while a new version is
still on trial, and while the module is being programmed. If a game starts
during an update, the restart waits until it ends.

## The signing key

The display accepts only files signed with one key (Ed25519), and that key is
yours: make it once, before the first build.

```bash
tools/netdmd_update.py keygen
```

Anyone on the network can connect to the update port; without the key nothing
they send is even erased for.

- Private half: `~/.config/netdmd/update-signing.pem`, readable by you only
  (`NETDMD_UPDATE_KEY` names another place). **Keep a copy** somewhere safe.
- Public half: `src/target/update_key.h`, compiled into the firmware. Git
  ignores it, and without it the firmware does not build. In a new clone,
  `keygen` writes it again from the private half.
- Lost: `keygen` makes a new pair, and the display is programmed over USB once
  to learn it. Nothing else is lost.
- An older file with a good signature is accepted, on purpose: that is how
  to go back to an older version by hand. It also means that somebody who has
  such a file can install it.

## First installation and rescue, over USB

The `.usb.bin` file is the bootloader and slot A, for `0x08000000`:

```
ST-LINK_CLI.exe -c SWD UR -P <Windows path of netdmd-VERSION.usb.bin> 0x08000000 -V -Rst
```

It leaves the Home Assistant key and slot B alone and clears the boot log, so
the display starts slot A. The WiFi module needs nothing: the board checks it
at the next start and programs it.

`.pio/build/nucleo_f439zi/firmware.bin` alone does not start: it is linked for
its place inside a slot. The bench firmwares (`hub75_bringup`, `esp_bridge`)
are still written to `0x08000000`, over the bootloader; program the `.usb.bin`
afterwards.

## How it works

### Flash

| Address | Size | Holds |
|---|---|---|
| `0x08000000` | 16 KB | Bootloader (`src/boot`, 1.7 KB). Never updated over the network |
| `0x08004000` | 16 KB | Boot log |
| `0x08008000` | 32 KB | Free |
| `0x08010000` | 960 KB | **Slot A** |
| `0x08100000` | 16 KB | Home Assistant key ([Home Assistant](home-assistant.md)) |
| `0x08104000` | 48 KB | Free |
| `0x08110000` | 960 KB | **Slot B** |

A slot is a 512-byte header, the board's firmware, and the WiFi module's
firmware behind it (`lib/slots`, `layout.h`). A version fills half of one.
The two slots lie in the chip's two flash banks: it runs from one while the
other is erased and written, and the picture goes on.

The chip has no way to run the same code from two addresses without swapping
its banks, which would move the bootloader and the key as well. So the
firmware is linked twice (`nucleo_f439zi`, `nucleo_f439zi_b`), and an update
file holds both; the tool sends the one for the free slot.

### Sending

TCP port 3240, `lib/update`. The conversation is at the top of `update.h`.

1. The sender sends the header. The board checks the hardware, the slot, the
   sizes and the signature, and only then erases the free slot.
2. The sender sends the rest; it is written as it arrives.
3. The board reads the slot back and compares it with the BLAKE2b digest in
   the signed header, then checks the CRC the bootloader will use.
4. The header is written last. Until then the slot cannot start, so an update
   that is cut off at any point leaves nothing behind.
5. The new slot goes on record as on trial, and the board restarts.

### Trial

The boot log (`lib/slots`, `boot_log.h`) holds one record for each update:
the slot, three attempts, the outcome, and whether the WiFi module matches.
Every word is written once, so power may fail at any moment.

The bootloader checks the slot's CRC, marks an attempt, starts the watchdog
and starts the slot. The new version then has to prove itself:

- The board starts the WiFi module, with the radio off if the cable is in,
  and asks for its build number. If that is not the build this version
  carries, or the module does not answer, the board programs it
  ([WiFi](wifi.md#in-place-programming)) and asks again.
- The version is **confirmed** when it has run for 20 seconds, has been on the
  network for 10, and the module matches. A board without a module passes.
- It is **rejected** when the module is there and cannot be programmed, or
  after five minutes without a confirmation.
- If it crashes or hangs, the watchdog restarts it. After three attempts the
  bootloader goes back.

Going back starts the old slot, which finds no note that the module matches
and brings it back to its own build in the same way. The red LED is on after
that, and `status` says so.

## Tests on the display

2026-12-23, by WiFi, with the ST-Link attached for the
console only.

| What | Result |
|---|---|
| Update, module's firmware unchanged | Erase 6 s, 480 KB written in 6 to 7 s, confirmed about 25 s after the restart |
| Update, module's firmware changed | The board programmed the module in 33 s; confirmed after 55 s |
| Picture during the upload | Goes on: 20 frames a second in, no panel overrun |
| Changed version, changed signature, wrong slot, noise | Refused before anything was erased |
| One changed byte in the body | Refused after reading back; the slot stays without a header |
| Upload cut off | Nothing happens; the next update works |
| Board reset with half of an update written | Starts the old version |
| Board reset while it was programming the module | The next start programs it again; confirmed |
| A version that crashes at start | Three attempts, then the old version, by itself |
| A version that hangs after updating the module | Three attempts, then the old version, which put its own firmware back into the module |
| Memory | 64 KB of core-coupled RAM used of 65.5; 5.9 KB of stack never used |

**The data cache.** The first version of this corrupted memory while it wrote.
One update ended with "the boot log could not be written", and stress builds
that wrote to free sectors crashed in the panel's interrupt or found variables
overwritten. Cause: erratum 2.2.12 of this chip (ST ES0206, "Data cache might
be corrupted during Flash read-while-write operation"). While one bank is
written, a fetch from the other can leave wrong data in the cache, and what
the code then reads wrong are its own constants, register addresses among
them. The cure is ST's: the data cache is off from before a write or an erase
until after it, and is reset before it goes on again
(`lib/slots/src/stm32/flash.cpp`). In the first run after an update, a stress
build without it failed four times out of four, and with it none out of four,
on both slots. In runs after another kind of restart it did not fail even
without the cure; why is not known. So: **nothing may write to the flash
except through `slots::flashProgram` and `flashErase`**, the HAL's functions
included. The Home Assistant key goes through them too since then.

Not tested: pulling the power during an update (the resets above were made
with the reset pin, and the unit tests cut the power after every single write
of the boot log), an update by cable, and an update during a pinball session.
