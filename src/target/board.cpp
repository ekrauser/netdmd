// Board services: console, LEDs, buttons, watchdog, reset cause, fault
// record. See docs/platform.md.
#include "board.h"

#include <Arduino.h>
#include <IWatchdog.h>

#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "buttons.h"
#include "ccm.h"

// The C library's end of heap, from the Arduino core.
extern "C" char* _sbrk(int incr);

namespace netdmd {
namespace platform {
namespace {

// ---- Pins ------------------------------------------------------------------
constexpr std::uint32_t kLedLink = LED_GREEN;   // PB0
constexpr std::uint32_t kLedFrame = LED_BLUE;   // PB7
constexpr std::uint32_t kLedFault = LED_RED;    // PB14
constexpr std::uint32_t kButtonMenu = PD3;
constexpr std::uint32_t kButtonOption = PD4;
constexpr std::uint32_t kButtonUser = PC13;
constexpr std::uint32_t kForgetKeyMs = 10000;
// The shield pulls each button's pin to ground through 100 K and the button
// connects it to 3.3 V: high when pressed (docs/hardware.md, "Shield
// wiring"). The internal pull-down is switched on as well; a pull-up would
// hold the pin high against the 100 K.
constexpr bool kButtonsActiveHigh = true;

// ---- Watchdog --------------------------------------------------------------
// Start-up: the Ethernet driver's initialisation waits up to 0.5 s for the
// MAC, 0.26 s for the PHY reset, 5 s for a link and 5 s for negotiation. The
// watchdog's oscillator is specified from 17 to 47 kHz, nominal 32, so a
// nominal 20 s is at least 13.6 s.
constexpr std::uint32_t kWatchdogStartUs = 20000000;
// Main loop: nominal 4 s, between 2.7 and 7.5 s on a real part.
constexpr std::uint32_t kWatchdogRunUs = 4000000;

// ---- Timing ----------------------------------------------------------------
constexpr std::uint32_t kLampTestMs = 120;
constexpr std::uint32_t kFrameFlashMs = 20;
constexpr std::uint32_t kLinkBlinkMs = 250;

// ---- Fault record ----------------------------------------------------------
// Kept at the start of the core-coupled RAM, which the start-up code never
// touches, so it survives the reset that follows a fault. Lost with power.
struct FaultRecord {
  std::uint32_t magic;
  std::uint32_t pc;
  std::uint32_t lr;
  std::uint32_t cfsr;
  std::uint32_t check;
};
static_assert(sizeof(FaultRecord) <= kCcmReservedBytes, "fault record must fit its reserve");
constexpr std::uint32_t kFaultMagic = 0x4E44464Cu;  // "NDFL"

FaultRecord* faultRecord() { return reinterpret_cast<FaultRecord*>(kCcmBase); }

// ---- State -----------------------------------------------------------------
BootRecord g_boot;
bool g_fault = false;
bool g_run_mode = false;
std::uint32_t g_dropped_lines = 0;
char g_line[224];

std::uint32_t g_frame_ms = 0;
bool g_frame_flash = false;
bool g_led_link = false;
bool g_led_frame = false;

Button g_menu;
Button g_option;
BrightnessSteps g_brightness;
bool g_button_hint_given = false;

void setLed(std::uint32_t pin, bool on) { digitalWrite(pin, on ? HIGH : LOW); }

bool buttonActive(std::uint32_t pin) {
  const bool high = digitalRead(pin) == HIGH;
  return kButtonsActiveHigh ? high : !high;
}

void writeLine(const char* text, std::size_t len) {
  Serial.write(reinterpret_cast<const std::uint8_t*>(text), len);
}

// A seed that differs from one start to the next: the hardware random number
// generator, mixed with the chip's unique ID in case the generator does not
// answer. The 48 MHz it needs comes from the PLL (clock.cpp).
std::uint32_t entropy() {
  const std::uint32_t* uid = reinterpret_cast<const std::uint32_t*>(UID_BASE);
  std::uint32_t seed = uid[0] ^ (uid[1] << 11) ^ (uid[2] >> 3) ^ SysTick->VAL;

  __HAL_RCC_RNG_CLK_ENABLE();
  RNG->CR |= RNG_CR_RNGEN;
  // The first value after enabling is not to be used (reference manual), so
  // take two and keep both mixed in.
  for (int taken = 0, spins = 0; taken < 2 && spins < 200000; ++spins) {
    if ((RNG->SR & RNG_SR_DRDY) != 0) {
      seed = (seed << 5 | seed >> 27) ^ RNG->DR;
      ++taken;
    }
  }
  RNG->CR &= ~RNG_CR_RNGEN;
  __HAL_RCC_RNG_CLK_DISABLE();
  return seed;
}

void readBootRecord() {
  FaultRecord* rec = faultRecord();
  if (rec->magic == kFaultMagic &&
      rec->check == (rec->magic ^ rec->pc ^ rec->lr ^ rec->cfsr)) {
    g_boot.has_fault = true;
    g_boot.fault_pc = rec->pc;
    g_boot.fault_lr = rec->lr;
    g_boot.fault_cfsr = rec->cfsr;
  }
  std::memset(rec, 0, sizeof(*rec));

  const std::uint32_t csr = RCC->CSR;
  RCC->CSR |= RCC_CSR_RMVF;  // clear the flags for the next start
  if (g_boot.has_fault && (csr & RCC_CSR_SFTRSTF) != 0) {
    g_boot.cause = ResetCause::Fault;
  } else if ((csr & (RCC_CSR_IWDGRSTF | RCC_CSR_WWDGRSTF)) != 0) {
    g_boot.cause = ResetCause::Watchdog;
  } else if ((csr & RCC_CSR_SFTRSTF) != 0) {
    g_boot.cause = ResetCause::Software;
  } else if ((csr & (RCC_CSR_PORRSTF | RCC_CSR_BORRSTF)) != 0) {
    g_boot.cause = ResetCause::PowerOn;
  } else if ((csr & RCC_CSR_PINRSTF) != 0) {
    g_boot.cause = ResetCause::ResetPin;
  } else {
    g_boot.cause = ResetCause::Other;
  }
}

}  // namespace

// ---- Console ---------------------------------------------------------------

void consoleBegin() { Serial.begin(115200); }

void consoleRunMode() { g_run_mode = true; }

void logLine(const char* fmt, ...) {
  const unsigned long ms = millis();
  int used = std::snprintf(g_line, sizeof(g_line), "[%6lu.%03lu] ", ms / 1000, ms % 1000);
  if (used < 0) used = 0;
  // Two bytes stay free for the line ending.
  const std::size_t room = sizeof(g_line) - static_cast<std::size_t>(used) - 2;
  va_list args;
  va_start(args, fmt);
  int body = std::vsnprintf(g_line + used, room, fmt, args);
  va_end(args);
  if (body < 0) body = 0;
  if (static_cast<std::size_t>(body) >= room) body = static_cast<int>(room) - 1;
  std::size_t len = static_cast<std::size_t>(used + body);
  g_line[len++] = '\r';
  g_line[len++] = '\n';

  if (g_run_mode) {
    // Never wait for the UART in the main loop.
    char note[48];
    std::size_t note_len = 0;
    if (g_dropped_lines != 0) {
      const int n = std::snprintf(note, sizeof(note), "(%lu console lines dropped)\r\n",
                                  static_cast<unsigned long>(g_dropped_lines));
      note_len = n > 0 ? static_cast<std::size_t>(n) : 0;
    }
    if (static_cast<std::size_t>(Serial.availableForWrite()) < len + note_len) {
      ++g_dropped_lines;
      return;
    }
    if (note_len != 0) {
      writeLine(note, note_len);
      g_dropped_lines = 0;
    }
  }
  writeLine(g_line, len);
}

int consoleKey() {
  int key = -1;
  while (Serial.available() > 0) key = Serial.read();
  return key;
}

// ---- Stack room --------------------------------------------------------------

namespace {

constexpr std::uint32_t kStackMark = 0xA5C3F00Du;

std::uint32_t* heapEnd() {
  const std::uintptr_t end = reinterpret_cast<std::uintptr_t>(_sbrk(0));
  return reinterpret_cast<std::uint32_t*>((end + 3u) & ~static_cast<std::uintptr_t>(3u));
}

// Fills the room between the C heap and the stack as it is now.
void markStack() {
  std::uint32_t* const top = reinterpret_cast<std::uint32_t*>((__get_MSP() - 128u) & ~3u);
  for (std::uint32_t* p = heapEnd(); p < top; ++p) *p = kStackMark;
}

}  // namespace

std::size_t stackNeverUsed() {
  const std::uint32_t* p = heapEnd();
  const std::uint32_t* const top = reinterpret_cast<const std::uint32_t*>(__get_MSP() & ~3u);
  std::size_t words = 0;
  while (p + words < top && p[words] == kStackMark) ++words;
  return words * 4;
}

// ---- Start-up --------------------------------------------------------------

void boardBegin() {
  markStack();
  readBootRecord();

  pinMode(kLedLink, OUTPUT);
  pinMode(kLedFrame, OUTPUT);
  pinMode(kLedFault, OUTPUT);
  pinMode(kButtonMenu, INPUT_PULLDOWN);
  pinMode(kButtonOption, INPUT_PULLDOWN);
  pinMode(kButtonUser, INPUT_PULLDOWN);

  // Lamp test: all three on for a moment, so a dead LED is seen at power-up.
  setLed(kLedLink, true);
  setLed(kLedFrame, true);
  setLed(kLedFault, true);
  delay(kLampTestMs);
  setLed(kLedLink, false);
  setLed(kLedFrame, false);
  setLed(kLedFault, false);

  std::srand(entropy());
}

const BootRecord& bootRecord() { return g_boot; }

const char* resetCauseText(ResetCause cause) {
  switch (cause) {
    case ResetCause::PowerOn:
      return "power-on";
    case ResetCause::ResetPin:
      return "reset pin";
    case ResetCause::Watchdog:
      return "WATCHDOG";
    case ResetCause::Fault:
      return "FAULT";
    case ResetCause::Software:
      return "software reset";
    case ResetCause::Other:
    default:
      return "unknown";
  }
}

// ---- Watchdog --------------------------------------------------------------

void watchdogBegin() { IWatchdog.begin(kWatchdogStartUs); }
void watchdogRunMode() { IWatchdog.set(kWatchdogRunUs); }
void watchdogReload() { IWatchdog.reload(); }

// ---- LEDs ------------------------------------------------------------------

void ledsService(std::uint32_t now_ms, bool link_up, bool has_address) {
  bool link_led = false;
  if (link_up) link_led = has_address || ((now_ms / kLinkBlinkMs) & 1u) != 0;
  if (link_led != g_led_link) {
    g_led_link = link_led;
    setLed(kLedLink, link_led);
  }

  if (g_frame_flash && static_cast<std::uint32_t>(now_ms - g_frame_ms) >= kFrameFlashMs) {
    g_frame_flash = false;
  }
  if (g_frame_flash != g_led_frame) {
    g_led_frame = g_frame_flash;
    setLed(kLedFrame, g_frame_flash);
  }
}

void ledFrameShown(std::uint32_t now_ms) {
  g_frame_ms = now_ms;
  g_frame_flash = true;
}

void raiseFault(const char* reason) {
  g_fault = true;
  setLed(kLedFault, true);
  logLine("FAULT: %s", reason);
}

bool faultRaised() { return g_fault; }

// ---- Buttons ---------------------------------------------------------------

bool buttonsService(std::uint32_t now_ms) {
  const bool up = g_menu.poll(buttonActive(kButtonMenu), now_ms);
  const bool down = g_option.poll(buttonActive(kButtonOption), now_ms);

  if (!g_button_hint_given && now_ms > 2000) {
    g_button_hint_given = true;
    if (g_menu.stuckAtStart()) {
      logLine("button MENU reads active at start-up: ignored until released");
    }
    if (g_option.stuckAtStart()) {
      logLine("button OPTION reads active at start-up: ignored until released");
    }
  }

  bool changed = false;
  if (up && !down) changed = g_brightness.up();
  if (down && !up) changed = g_brightness.down();
  if (up || down) {
    logLine("button %s: brightness %u of 255%s", up ? "MENU" : "OPTION",
            static_cast<unsigned>(g_brightness.level()), changed ? "" : " (at the limit)");
  }
  return changed;
}

bool forgetKeyAsked(std::uint32_t now_ms) {
  static HoldButton button(kForgetKeyMs);
  return button.poll(buttonActive(kButtonUser), now_ms);
}

std::uint8_t brightnessLevel() { return g_brightness.level(); }

void setBrightnessLevel(std::uint8_t level) { g_brightness.set(level); }

}  // namespace platform
}  // namespace netdmd

// ---- Processor faults ------------------------------------------------------
// A fault handler that only spins would freeze the panel on whatever row it
// was driving until the watchdog fires, seconds later. Instead: note where
// the fault happened and reset at once. The next start reports it.

extern "C" {

void netdmdFaultRecord(const std::uint32_t* frame) {
  using namespace netdmd::platform;

  std::uint32_t pc = 0;
  std::uint32_t lr = 0;
  // Read the stacked registers only if the stack pointer is somewhere in RAM.
  const std::uintptr_t at = reinterpret_cast<std::uintptr_t>(frame);
  const bool in_main = at >= 0x20000000u && at <= 0x20030000u - 32;
  const bool in_ccm = at >= kCcmBase && at <= kCcmBase + kCcmBytes - 32;
  if (in_main || in_ccm) {
    lr = frame[5];
    pc = frame[6];
  }
  FaultRecord* rec = faultRecord();
  rec->magic = kFaultMagic;
  rec->pc = pc;
  rec->lr = lr;
  rec->cfsr = SCB->CFSR;
  rec->check = rec->magic ^ rec->pc ^ rec->lr ^ rec->cfsr;
  NVIC_SystemReset();
  for (;;) {
  }
}

// The stack pointer in use when the fault hit goes to the function above,
// then the stack is moved to the top of RAM, in case the fault was the stack
// itself running out.
__attribute__((naked)) void HardFault_Handler(void) {
  __asm volatile(
      "tst lr, #4\n"
      "ite eq\n"
      "mrseq r0, msp\n"
      "mrsne r0, psp\n"
      "ldr r1, =_estack\n"
      "mov sp, r1\n"
      "b netdmdFaultRecord\n"
      ".ltorg\n");
}

}  // extern "C"
