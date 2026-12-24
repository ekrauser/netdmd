// Panel driver bring-up firmware: test pictures for the bench.
//
// Runs on 5 V alone (clock.cpp). Cycles the test pictures by itself until a
// button or key takes over.
//
//   MENU   (PD3)   next picture, and stop cycling
//   OPTION (PD4)   next brightness
//   USER   (PC13)  next colour order
//
// The same and more from the serial port (115200, the ST-Link's virtual COM
// port): press ? for the list. docs/hub75.md has the bench checklist.
#include <Arduino.h>

#include "clock.h"
#include "hub75/colour_order.h"
#include "hub75/patterns.h"
#include "hub75/tunables.h"
#include "hub75_stm32/hub75_panel.h"
#include "netdmd/frame.h"

namespace {

using netdmd::Hub75Panel;
namespace hub75 = netdmd::hub75;

Hub75Panel panel;
netdmd::Frame frame;  // 12 KB: static, never on the stack

constexpr std::uint8_t kLevels[] = {8, 24, 48, 96, 160, 255};
constexpr int kLevelCount = sizeof(kLevels) / sizeof(kLevels[0]);
constexpr std::uint32_t kDebounceMs = 30;
constexpr std::uint32_t kStatusMs = 2000;

// The shield's buttons connect the pin to 3.3 V and have a 100K resistor to
// ground (PIN2DMD_Nucleo144.sch, nets MENU_BTN and OPTION_BTN); the Nucleo's
// USER button is wired the same way. Pressed reads high.
struct Button {
  std::uint32_t pin;
  bool down;
  bool raw;
  std::uint32_t since_ms;
};
Button menu = {PD3, false, false, 0};
Button option = {PD4, false, false, 0};
Button user = {USER_BTN, false, false, 0};

bool panel_ok = false;
bool auto_cycle = true;
bool dirty = true;
bool flip_x = hub75::tune::kFlipX;
bool flip_y = hub75::tune::kFlipY;
int pattern = static_cast<int>(hub75::Pattern::Order);
int step = 0;
int level = 0;
std::uint32_t step_at_ms = 0;
std::uint32_t status_at_ms = 0;
std::uint32_t frames_before = 0;

// True once per press.
bool pressed(Button& b, std::uint32_t now) {
  const bool raw = digitalRead(b.pin) == HIGH;
  if (raw != b.raw) {
    b.raw = raw;
    b.since_ms = now;
    return false;
  }
  if (now - b.since_ms < kDebounceMs || raw == b.down) return false;
  b.down = raw;
  return raw;
}

void printMilli(std::uint32_t milli) {
  Serial.print(milli / 1000);
  Serial.print('.');
  const std::uint32_t frac = milli % 1000;
  if (frac < 100) Serial.print('0');
  if (frac < 10) Serial.print('0');
  Serial.print(frac);
}

void printSettings() {
  const hub75::Clocks& c = panel.clocks();
  const hub75::ScanTiming& t = panel.timing();

  Serial.println();
  Serial.print("netdmd hub75 bring-up ");
  Serial.println(netdmd::version());

  Serial.print("clock:   ");
  Serial.print(bringup::clockSourceName());
  if (bringup::clockFault() != 0) {
    Serial.print("  ** PLL set-up failed, code ");
    Serial.print(bringup::clockFault());
    Serial.print(" **");
  }
  Serial.println();
  Serial.print("         HCLK ");
  Serial.print(c.hclk_hz);
  Serial.print(" Hz, TIM8 ");
  Serial.print(c.pixel_timer_hz);
  Serial.print(" Hz, TIM3 ");
  Serial.print(c.oe_timer_hz);
  Serial.println(" Hz");

  if (!panel_ok) {
    Serial.println("panel:   begin() FAILED, nothing is scanning");
    return;
  }

  Serial.print("panel:   128x32, ");
  Serial.print(t.bit_depth);
  Serial.print(" bits per channel, gamma ");
  Serial.print(hub75::tune::kGamma, 2);
  Serial.print(", buffers ");
  Serial.print(static_cast<std::uint32_t>(Hub75Panel::kFrameBufferBytes));
  Serial.println(" bytes");

  Serial.print("scan:    pixel clock ");
  Serial.print(t.pixel_clock_hz);
  Serial.print(" Hz, bit 0 on ");
  Serial.print(t.lsb_on_ns);
  Serial.print(" ns, row ");
  Serial.print(t.row_ns);
  Serial.print(" ns, frame ");
  Serial.print(t.frame_ns);
  Serial.println(" ns");

  Serial.print("refresh: ");
  printMilli(t.refresh_mhz);
  Serial.print(" Hz computed, LEDs on ");
  Serial.print(t.duty_permille);
  Serial.print("/1000 of a row at 255, ");
  Serial.print(t.slots_per_second);
  Serial.println(" interrupts/s");

  Serial.println("slots:   bit  ticks/byte  oe delay  oe on  slot ns");
  for (int b = 0; b < t.bit_depth; ++b) {
    Serial.print("         ");
    Serial.print(b);
    Serial.print("    ");
    Serial.print(t.byte_ticks[b]);
    Serial.print("          ");
    Serial.print(t.oe_delay[b]);
    Serial.print("        ");
    Serial.print(t.oe_on[b]);
    Serial.print("    ");
    Serial.println(t.slot_ns[b]);
  }
  Serial.println("keys:    n p picture   + - brightness   c colour order");
  Serial.println("         x y flip   a auto cycle   s settings   ? keys");
}

void printStatus(std::uint32_t now, std::uint32_t elapsed_ms) {
  const Hub75Panel::Stats s = panel.stats();
  const hub75::Pattern p = static_cast<hub75::Pattern>(pattern);
  Serial.print(now / 1000);
  Serial.print(" s  ");
  Serial.print(hub75::patternName(p));
  Serial.print(" step ");
  Serial.print(step % hub75::patternSteps(p));
  if (pattern <= static_cast<int>(hub75::Pattern::SolidWhite)) {
    Serial.print(" (level ");
    Serial.print(hub75::kSolidLevels[step % hub75::kSolidLevelCount]);
    Serial.print(')');
  }
  Serial.print("  brightness ");
  Serial.print(panel.brightness());
  Serial.print("  order ");
  Serial.print(hub75::colourOrderName(panel.colourOrder()));
  Serial.print(flip_x ? "  flip-x" : "");
  Serial.print(flip_y ? "  flip-y" : "");
  Serial.print(auto_cycle ? "  auto" : "  manual");
  Serial.print("  refresh ");
  printMilli(panel.timing().refresh_mhz);
  Serial.print(" Hz computed, ");
  if (elapsed_ms > 0) {
    // Frames counted by the scan interrupt over the time since the last line.
    const std::uint64_t milli = static_cast<std::uint64_t>(s.frames - frames_before) *
                                1000000ull / elapsed_ms;
    printMilli(static_cast<std::uint32_t>(milli));
  } else {
    Serial.print('?');
  }
  Serial.print(" Hz counted");
  if (s.oe_overruns != 0 || s.dma_errors != 0) {
    Serial.print("  ** oe_overruns ");
    Serial.print(s.oe_overruns);
    Serial.print(" dma_errors ");
    Serial.print(s.dma_errors);
    Serial.print(" **");
  }
  Serial.println();
  frames_before = s.frames;
}

void setPattern(int next, std::uint32_t now) {
  pattern = (next % hub75::kPatternCount + hub75::kPatternCount) %
            hub75::kPatternCount;
  step = 0;
  step_at_ms = now;
  dirty = true;
}

void setLevel(int next) {
  level = (next % kLevelCount + kLevelCount) % kLevelCount;
  panel.setBrightness(kLevels[level]);
}

void nextOrder() {
  panel.setColourOrder(hub75::nextColourOrder(panel.colourOrder()));
  dirty = true;
}

void handleKey(int key, std::uint32_t now) {
  switch (key) {
    case 'n': auto_cycle = false; setPattern(pattern + 1, now); break;
    case 'p': auto_cycle = false; setPattern(pattern - 1, now); break;
    case '+': setLevel(level + 1); break;
    case '-': setLevel(level - 1); break;
    case 'c': nextOrder(); break;
    case 'x': flip_x = !flip_x; panel.setFlip(flip_x, flip_y); dirty = true; break;
    case 'y': flip_y = !flip_y; panel.setFlip(flip_x, flip_y); dirty = true; break;
    case 'a': auto_cycle = !auto_cycle; step_at_ms = now; break;
    case 's':
    case '?': printSettings(); break;
    default: break;
  }
}

}  // namespace

void setup() {
  pinMode(LED_GREEN, OUTPUT);
  pinMode(LED_RED, OUTPUT);
  pinMode(menu.pin, INPUT_PULLDOWN);
  pinMode(option.pin, INPUT_PULLDOWN);
  pinMode(user.pin, INPUT);
  Serial.begin(115200);

  // Start dim. The supply's rating is not recorded and the panel has not
  // been driven by this code before.
  for (int i = 0; i < kLevelCount; ++i) {
    if (kLevels[i] <= hub75::tune::kBringupBrightness) level = i;
  }
  panel.setBrightness(kLevels[level]);
  panel_ok = panel.begin();
  digitalWrite(LED_RED, panel_ok && bringup::clockFault() == 0 ? LOW : HIGH);

  printSettings();
  step_at_ms = millis();
  status_at_ms = step_at_ms;
}

void loop() {
  const std::uint32_t now = millis();

  // Heartbeat: one blink a second while all is well, five when it is not.
  const std::uint32_t half = panel_ok ? 500 : 100;
  digitalWrite(LED_GREEN, (now / half) & 1u ? HIGH : LOW);

  if (pressed(menu, now)) {
    auto_cycle = false;
    setPattern(pattern + 1, now);
  }
  if (pressed(option, now)) setLevel(level + 1);
  if (pressed(user, now)) nextOrder();
  while (Serial.available() > 0) handleKey(Serial.read(), now);

  // Animate the picture; in the automatic cycle move on after one pass.
  const hub75::Pattern p = static_cast<hub75::Pattern>(pattern);
  if (now - step_at_ms >= hub75::patternStepMs(p)) {
    step_at_ms = now;
    ++step;
    if (auto_cycle && step >= hub75::patternSteps(p)) {
      setPattern(pattern + 1, now);
    } else if (hub75::patternSteps(p) > 1) {
      dirty = true;
    }
  }

  if (dirty && panel_ok) {
    hub75::drawPattern(frame, static_cast<hub75::Pattern>(pattern), step);
    panel.show(frame);
    dirty = false;
  }

  if (now - status_at_ms >= kStatusMs) {
    if (panel_ok) {
      printStatus(now, now - status_at_ms);
      const Hub75Panel::Stats s = panel.stats();
      if (s.oe_overruns != 0 || s.dma_errors != 0) digitalWrite(LED_RED, HIGH);
    } else {
      Serial.println("panel: begin() failed, nothing is scanning");
    }
    status_at_ms = now;
  }
}
