# Backup, restore and flashing

Read this before touching the board. The first installation of netdmd goes
over USB and is on this page. Later versions go in over the network:
[Updates over the network](updates.md).

The board is programmed through the Nucleo's **ST-Link USB port**: the
micro-USB at the end away from the Ethernet jack. The commands below are for
ST's `ST-LINK_CLI.exe` (ST-LINK Utility v3.6.0, Windows), which is what was
used. STM32CubeProgrammer, `st-flash` and OpenOCD can do the same reads and
writes; they were not tried here.

## 1. Back up PIN2DMD

**Do not skip this.** The dump holds the PIN2DMD firmware, your settings and
your board's activation. PIN2DMD's published firmware file alone does not
bring the last two back.

The board must not be read-protected (`ST-LINK_CLI.exe -c SWD HOTPLUG -rOB`
shows RDP level 0). Read the whole flash twice:

```
ST-LINK_CLI.exe -c SWD HOTPLUG -Dump 0x08000000 0x200000 C:\pin2dmd-backup\flash-read1.bin
ST-LINK_CLI.exe -c SWD HOTPLUG -Dump 0x08000000 0x200000 C:\pin2dmd-backup\flash-read2.bin
```

- The two files must be byte for byte the same, 2,097,152 bytes each
  (`certutil -hashfile FILE SHA256`).
- Keep them in two places, with your PIN2DMD key file. A lost key is not
  issued again.
- They are private: they contain PIN2DMD's firmware and your licence. Never
  publish them, and never put them in git (`.gitignore` here covers the usual
  names).

To keep what is on the ESP-12 as well, see step 4 of the
[WiFi bench checklist](wifi.md#bench-checklist).

**After a debugger connects, the PIN2DMD firmware restarts and stays dark**
until the board has been fully power-cycled: 5 V off, both USB cables out.

**If the ST-Link stops answering** ("USB Communication Error", "read version
failed"), re-plugging its USB cable may not help, because it is fed from the
board's 5 V too. What helped: 5 V off, both USB cables out, ten seconds, 5 V
on, ST-Link cable in.

## 2. Install netdmd

```
tools/netdmd_update.py build
ST-LINK_CLI.exe -c SWD UR -P C:\path\to\netdmd-VERSION.usb.bin 0x08000000 -V -Rst
```

`build` runs on Linux or in WSL and writes the file into `out/`; from WSL,
`wslpath -w` gives its Windows path. It needs a signing key first:
[Updates over the network](updates.md#the-signing-key).

The WiFi module needs nothing: the board programs it at the next start. That
**overwrites what is on the ESP-12**.

The bench firmwares (`hub75_bringup`, `esp_bridge`) go to the same address,
from `.pio/build/<environment>/firmware.bin`, and replace the bootloader:
program the `.usb.bin` again afterwards.

What lies where in the flash is in
[Updates over the network](updates.md#flash). Programming over the ST-Link
erases only the sectors the file covers, so the Home Assistant key stays.
Restoring the PIN2DMD dump, or a mass erase, removes it.

## 3. Go back to PIN2DMD

**Not tried yet.**

```
ST-LINK_CLI.exe -c SWD UR -P C:\pin2dmd-backup\flash-read1.bin 0x08000000 -V
```

Then power-cycle. It worked if the PIN2DMD splash appears and no "not
activated" message follows after three minutes. If the activation did not
survive: PIN2DMD's own firmware file, and your key file through its
`pin2dmd.exe`.
