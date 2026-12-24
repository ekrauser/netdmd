// The one interface between the Home Assistant code and the rest of netdmd.
//
// The Home Assistant server (lib/ha_esphome) and the discovery responder
// (lib/ha_mdns) see the display only through this header. The board
// implements Device once (src/target/ha_board.h) and wires it to the panel, the compositor and the idle
// renderer. Nothing here knows which protocol Home Assistant speaks.
//
// Rules for an implementation:
//   - Every call is made from the main loop, never from an interrupt.
//   - Every call returns at once. status() runs several times a second.
//   - Pinball is never hidden: setPower(false) blanks idle and stream content
//     only. A live Pinball source is shown whatever Home Assistant last asked
//     for (docs/pinball.md: pinball compatibility is a hard requirement).
#pragma once

#include <cstddef>
#include <cstdint>

#include "netdmd/frame_target.h"

namespace netdmd {
namespace ha {

struct Rgb {
  std::uint8_t r;
  std::uint8_t g;
  std::uint8_t b;
};

// What the device is. The server and the responder keep a reference to the
// struct and do not copy its strings, so both must outlive them: make it
// static. Fill it in before the network comes up (the MAC address is often
// only known then) and do not change it afterwards.
struct Identity {
  // Host name and Home Assistant device name: a to z, 0 to 9 and hyphen, at
  // most 31 characters. Home Assistant builds action names from it.
  const char* name = "netdmd";
  // The name people see. Entity names are appended to it.
  const char* friendly_name = "netdmd";
  // The MAC address of the network interface. Home Assistant uses it as the
  // unique id of the device, so it must be the real one and must not change.
  std::uint8_t mac[6] = {0, 0, 0, 0, 0, 0};
  // Firmware version, netdmd::version().
  const char* version = "";
  // Shown on the device page. Neither may contain a dot. The protocol cuts
  // the friendly name at 120 characters, the manufacturer at 20, the model
  // and the version at 127.
  const char* manufacturer = "netdmd";
  const char* model = "128x32 DMD";
};

// A snapshot of the device, filled in by Device::status().
struct Status {
  // What Home Assistant last asked for. Not whether LEDs are lit: see the
  // pinball rule above.
  bool on = true;
  // 1 to 255, the level used while on. Kept across off and on.
  std::uint8_t brightness = 255;
  // Index of the idle screen in use, below Device::idleScreenCount().
  std::uint8_t idle_screen = 0;
  // What the compositor shows: Compositor::shown() and showingBlack().
  Source source = Source::Idle;
  bool blank = false;
  // Frames handed to the panel since start-up. May wrap. The server works
  // out frames per second from it.
  std::uint32_t frames_shown = 0;
  // IPv4 address, all zero while there is none.
  std::uint8_t ip[4] = {0, 0, 0, 0};
};

// A text message to put on the display.
struct Message {
  // UTF-8, not terminated, valid only during the call. Never longer than
  // kMaxMessageBytes and never cut inside a character.
  const char* text = nullptr;
  std::size_t len = 0;
  Rgb colour = {255, 255, 255};
  // How long to show it. 0 means the renderer decides (one scroll pass).
  std::uint16_t seconds = 0;
};

// 120 characters of up to 4 bytes.
constexpr std::size_t kMaxMessageChars = 120;
constexpr std::size_t kMaxMessageBytes = kMaxMessageChars * 4;

class Device {
 public:
  virtual ~Device() = default;

  // Fill in the snapshot. Cheap and without side effects.
  virtual void status(Status& out, std::uint32_t now_ms) = 0;

  // The idle screens the user can choose between. Names are stable ASCII
  // strings of at most 32 characters that live as long as the device: Home
  // Assistant stores them in automations. At most kMaxIdleScreens. Zero
  // means there is nothing to choose, and Home Assistant is then shown no
  // idle screen entity at all.
  virtual std::uint8_t idleScreenCount() const = 0;
  virtual const char* idleScreenName(std::uint8_t index) const = 0;

  // Whether the firmware can put a text message on the display. If not,
  // Home Assistant is shown neither the message entity nor the show_message
  // action, and showMessage() is never called. Like the screen list, this
  // is read when a client connects.
  virtual bool canShowMessages() const = 0;

  virtual void setPower(bool on) = 0;
  // level is 1 to 255. Does not change on or off.
  virtual void setBrightness(std::uint8_t level) = 0;
  // Returns false if there is no such screen.
  virtual bool setIdleScreen(std::uint8_t index) = 0;
  // Returns false if the message cannot be shown now. An empty message
  // clears the one on display.
  virtual bool showMessage(const Message& message) = 0;
  // Restart the firmware. May return first so that the answer to Home
  // Assistant still goes out; must not block.
  virtual void restart() = 0;
};

constexpr std::uint8_t kMaxIdleScreens = 16;

}  // namespace ha
}  // namespace netdmd
