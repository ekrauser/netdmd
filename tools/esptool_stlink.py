"""esptool through the ST-Link's COM port, on Windows.

pyserial applies all port settings again whenever a timeout changes, and
esptool changes timeouts in the middle of an answer. The ST-Link restarts its
serial port on every such call and loses or repeats bytes. This passes a
setting on only if it differs from the last one, then runs esptool.

    python esptool_stlink.py --chip esp8266 --port COMx --baud 115200 ^
        --before no_reset --after no_reset flash_id

docs/wifi.md, "Bench checklist".
"""
import ctypes
import sys

from serial import serialwin32

_set_comm_state = serialwin32.win32.SetCommState
_last = {}


def _set_if_changed(handle, dcb):
    now = ctypes.string_at(dcb, ctypes.sizeof(serialwin32.win32.DCB))
    if _last.get(handle) == now:
        return 1
    result = _set_comm_state(handle, dcb)
    if result:
        _last[handle] = now
    return result


serialwin32.win32.SetCommState = _set_if_changed

if __name__ == "__main__":
    import esptool

    sys.exit(esptool._main())
