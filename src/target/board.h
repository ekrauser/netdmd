// Board services: console, LEDs, buttons, watchdog, reset cause, fault
// record. See docs/platform.md.
#pragma once

#include <cstddef>
#include <cstdint>

namespace netdmd {
namespace platform {

// ---- Console ---------------------------------------------------------------
// Serial at 115200 on the ST-Link virtual COM port (USART3, PD8 and PD9).

void consoleBegin();
// One line, printf-style, prefixed with the uptime. Integers and strings
// only: floating point formatting would pull in the heap.
//
// During setup() a line waits for room in the transmit buffer. Once
// consoleRunMode() has been called a line that does not fit is dropped and
// counted, so the console can never stall the main loop.
void logLine(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
void consoleRunMode();
// The last byte that arrived on the console since the last call, or -1.
int consoleKey();

// The part of the stack's room that has never been used, in bytes. The stack
// shares the end of the main RAM with nothing but a small C heap.
std::size_t stackNeverUsed();

// ---- Reset cause and fault record ------------------------------------------

enum class ResetCause : std::uint8_t {
  PowerOn,
  ResetPin,   // the black button, or the ST-Link
  Watchdog,   // the main loop stopped for longer than the watchdog allows
  Fault,      // a processor fault: see BootRecord
  Software,   // a software reset that left no fault record
  Other,
};

struct BootRecord {
  ResetCause cause = ResetCause::Other;
  bool has_fault = false;
  std::uint32_t fault_pc = 0;    // where the processor was
  std::uint32_t fault_lr = 0;    // and where it had come from
  std::uint32_t fault_cfsr = 0;  // the fault status register
};

// Reads why the board started, takes the fault record left by the previous
// run, sets up LEDs and buttons, and seeds rand() (LwIP uses it for DHCP and
// DNS identifiers and for local ports). Call first in setup().
void boardBegin();
const BootRecord& bootRecord();
const char* resetCauseText(ResetCause cause);

// ---- Watchdog --------------------------------------------------------------
// The independent watchdog, on its own 32 kHz oscillator: it resets the board
// when the main loop stops, whatever the system clock is doing.

void watchdogBegin();     // start-up timeout: long enough for the Ethernet driver's waits
void watchdogRunMode();   // the short timeout for the main loop
void watchdogReload();

// ---- LEDs ------------------------------------------------------------------
// green PB0: link. On with an address, blinking while waiting for one, off
//            without a link.
// blue PB7:  a short flash for each frame handed to the panel.
// red PB14:  fault. Latched until the next power cycle or clean reset.

void ledsService(std::uint32_t now_ms, bool link_up, bool has_address);
void ledFrameShown(std::uint32_t now_ms);
// Lights the red LED and logs the reason. For start-up failures and for
// reporting an abnormal reset.
void raiseFault(const char* reason);
bool faultRaised();

// ---- Buttons ---------------------------------------------------------------
// MENU PD3 raises the brightness, OPTION PD4 lowers it. Returns true when the
// level changed; brightnessLevel() is then the value for Panel::setBrightness.

bool buttonsService(std::uint32_t now_ms);
// USER PC13, the blue button on the Nucleo. True once when it has been held
// down for ten seconds: forget the Home Assistant key.
bool forgetKeyAsked(std::uint32_t now_ms);
std::uint8_t brightnessLevel();
// Something other than the buttons set the brightness (Home Assistant, a
// pinball host). The buttons step on from this level. The caller applies it
// to the panel.
void setBrightnessLevel(std::uint8_t level);

}  // namespace platform
}  // namespace netdmd
