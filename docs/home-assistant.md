# Home Assistant

How the display appears in Home Assistant, why it is done this way, and what
was tested. It may cost nothing from the five requirements in
[the index](index.md).

## Answer

The display speaks the server side of the **ESPHome native API**. Home
Assistant's own ESPHome integration finds it on the network, you
confirm once, and it appears as one device with up to ten entities and one
action. Nothing is installed or configured inside Home Assistant, there is no
broker in between, and the display holds no credential of any kind.

The code is `lib/ha_device`, `lib/ha_esphome` and `lib/ha_mdns`, wired to the
board in `src/target/ha_board.h`. It works on the display with Home Assistant
2026.12.2, and was checked on a PC against the real client library, the real
mDNS library and a real Home Assistant 2026.12.3.

One thing is delivered on the Home Assistant side only: **showing a text
message**. The entity and the action exist and are proven against a simulated
display, but no module draws text messages yet
([Where the other modules stand](#where-the-other-modules-stand)). Until one
does, the firmware says so and Home Assistant is not shown the message
controls at all.

## The rules it had to meet

- "Native" means the display is a device with entities, through an
  integration Home Assistant already has. The mechanism was left open.
- No machine users: the display gets no Home Assistant user and no long-lived
  token.
- The same code over Ethernet and WiFi.
- Portable code under the rules in [Architecture](architecture.md): no heap,
  no Arduino or STM32 headers, time passed in, input in any chunking.

## The five options

Every statement about Home Assistant is from its source or documentation at
the versions listed under [Sources](#sources), read on 2026-12-23. File and
line are given where a decision rests on it.

| | MQTT discovery | **ESPHome native API** | WLED look-alike | Custom integration | REST entities |
|---|---|---|---|---|---|
| Code or config inside Home Assistant | A broker login in the Mosquitto app's configuration | **None** | None | Python in `custom_components` | YAML in `configuration.yaml` |
| Home Assistant user or token | None if the login is a local broker login; the app's documented default is a Home Assistant user | **None** | None | None | None |
| Secret stored on the display | Broker user and password | **None at first**; a key that Home Assistant sets by itself (added 2026-12-23) | None | Up to the integration | None |
| Who opens the connection | The display, to the broker | **Home Assistant, to the display** | Home Assistant, to the display | Up to the integration | Home Assistant, by polling |
| Discovery | Entities appear when the display publishes them | **Zeroconf: Home Assistant offers the device** | Zeroconf | Whatever the integration implements | None |
| A device with entities | Yes | **Yes** | Yes, but the fixed WLED set | Yes | No device at all |
| Covers the entity list | All but one: no entity carries a message with colour and duration | **Yes** | No | Yes | No |
| What you do in Home Assistant | Settings > Apps > Mosquitto broker > Configuration: add a login, restart the app. Then put broker address, user and password on the display. The device then appears by itself. | **Settings > Devices & services > the Discovered card > Add > Submit** | The same three clicks, then never press its firmware update | Install the integration (HACS or copy the files), restart Home Assistant, add it | Write YAML for every entity, restart or reload |
| Ethernet now, WiFi later, unchanged | Yes: one outbound TCP connection | **Yes, if the WiFi link can take an inbound TCP connection** (and multicast, for discovery) | As ESPHome | Depends on the protocol chosen | As ESPHome, without the multicast |
| Update risk | Low. A documented contract for third parties. | **Low to medium. Open protocol, no written promise to third-party servers.** | High. Pretends to be other firmware. | High. It has to be maintained against every release. | Low |
| Work on the microcontroller | MQTT client, JSON in both directions, reconnect logic, a store for the credentials | **Small binary protocol; 10.7 KB flash, 4.9 KB RAM, measured** | HTTP server, JSON, WebSocket | Free choice | HTTP server, JSON |

### 1. MQTT discovery through the existing broker

How it works: the display connects to the broker and publishes a retained
JSON description of its entities under `homeassistant/device/<id>/config`.
Discovery is on by default and the prefix is `homeassistant`
(`mqtt.markdown` lines 261 and 618; `mqtt/const.py` line 286). Light, select,
text, notify, sensor, binary sensor and button are all supported
(`mqtt/const.py` lines 459 to 492), and device discovery requires an `origin`
block (`mqtt.markdown` line 671).

What decides against it here:

- **The broker wants a login, and the easy one breaks that rule.** The
  Mosquitto app "does not support anonymous logins; all connections must use
  a username/password" (`mosquitto/DOCS.md` line 93). Its documented way to
  get one is "Create a new user for MQTT via your Home Assistant's frontend
  Settings > People > Users" (line 18): a Home Assistant user for a machine,
  which the rule forbids. The alternative is a local login under `logins:`
  in the app's configuration (lines 49 to 57). That is allowed by the rule,
  but it is configuration inside the Home Assistant host, and app options are
  read when the app starts, so adding one means restarting the broker that
  Zigbee2MQTT and others talk through. (The restart is
  Supervisor behaviour as generally known; not re-verified here.)
- **A secret has to live on the display.** Broker address, user and password
  must be provisioned onto a board whose runtime configuration does not exist
  yet (`lib/netdmd_core/include/netdmd/config.h`: "Runtime configuration (SD
  card, flash) comes later"). The password would cross the LAN in clear on
  port 1883 unless the board also carried a TLS stack.
- **The display has to open a connection.** `io.h` has no interface for that.
  One could be added, but the board platform would need an outbound TCP
  client, reconnect handling and a way to find the broker.
- **A message with colour and duration has no entity.** The MQTT notify
  entity publishes the message text and nothing else (`mqtt/notify.py` lines
  89 to 93: `async_send_message(message, title)` sends
  `command_template(message)`). Colour and duration would need extra helper
  entities or `mqtt.publish` calls with hand-written JSON.

What is good about it: it is the one path Home Assistant documents for
devices it does not know (`mqtt.markdown`, "MQTT Discovery" and "Support by
third-party tools"), and anything else on the network could read the same
topics.

### 2. The ESPHome native API (chosen)

How it works: the display listens on TCP 6053. A message is a zero byte, the
length, the message type, then a Protocol Buffers message (`api.proto` lines
89 to 95). Home Assistant connects, says hello, asks what the device is and
which entities it has, subscribes to their states and sends commands. The
device announces itself as `_esphomelib._tcp.local.`, which is what the
integration browses for (`esphome/manifest.json` line 26).

What decides for it:

- **Nothing inside Home Assistant.** The integration is built in, of
  "platinum" quality, local push (`esphome/manifest.json` lines 17 and 20).
- **No credential to handle.** Home Assistant makes up the encryption key and
  hands it over ([Encryption](#encryption)). A device that offers none is
  simply used without it: `esphome/manager.py` line 1186, "device does not
  support encryption - nothing to do". Password login was removed from the
  protocol in ESPHome 2026.1.0 (`api.proto` lines 9 and 158 to 160), so there
  is no password to deal with either. The config flow goes straight from
  "device has no password" to creating the entry (`esphome/config_flow.py`
  lines 317 to 324).
- **The display is the server.** It fits `StreamSinkFactory` in `io.h` as it
  is, and the protocol sinks' rules as they are.
- **It carries the whole entity list**, including an action with typed
  arguments for "text, colour, duration": a device-defined action becomes
  `esphome.<device>_<action>` in Home Assistant (`esphome/manager.py` lines
  1708 to 1785).
- **Home Assistant does not need the device to be ESPHome firmware.** It keys
  the device on the MAC address it reports (`esphome/config_flow.py` lines
  342 to 363, `esphome/manager.py` lines 705 to 719) and takes manufacturer,
  model and version from what the device says (`manager.py` lines 1405 to
  1443). The only version check, a "firmware outdated" repair, applies to
  Bluetooth proxies alone (`manager.py` lines 206 to 216). The protocol file
  itself allows for other implementers: "If the user isn't using ESPHome,
  this will also not be set" (`api.proto` line 297).
- **There is precedent from the same organisation.** The Open Home
  Foundation's `linux-voice-assistant` is a Python program, not ESPHome
  firmware, that presents itself to Home Assistant exactly this way: "LVA is
  an ESPHome device for it" (its `README.md`). It reports a fixed, old
  protocol revision, 1.10 (`linux_voice_assistant/api_server.py` lines 132 to
  133), and names its own project and version
  (`linux_voice_assistant/satellite.py` lines 824 to 829). netdmd does the
  same.

What speaks against it is under [Open risks](#open-risks).

### 3. Answering as a WLED device

How it works: Home Assistant's WLED integration discovers
`_wled._tcp.local.`, reads the device's JSON API over HTTP and listens on its
WebSocket (`wled/manifest.json`; `wled.markdown` lines 172 to 174).

Rejected:

- The entities are WLED's, not ours: lights and segments, preset and palette
  selects, effect numbers, WLED's own sensors and switches
  (`wled.markdown`, "Supported functionality"). There is no text, no message,
  no "active source", no pinball sensor.
- The integration checks the firmware version and refuses anything below
  WLED 0.14.0 (`wled.markdown` line 25; `wled/config_flow.py` line 71), so
  the display would have to claim a WLED version and track that floor.
- It would get a firmware **update entity that offers real WLED releases**
  for a board that is not a WLED (`wled.markdown` lines 159 to 163;
  `wled/update.py` line 59).
- An HTTP server, JSON and a WebSocket are the heaviest stack of the five for
  the microcontroller.

### 4. A custom integration

Full freedom over entities and protocol, and no user or token. Rejected on the
first criterion: it is custom Python inside Home Assistant, installed by hand
or through HACS, which Home Assistant flags at every start ("We found a custom
integration %s which has not been tested by Home Assistant",
`homeassistant/loader.py` lines 206 to 210) and which somebody would have to
keep working across monthly releases. It buys nothing option 2 does not
already give.

### 5. Plain REST entities

Rejected because it does not produce a device. The RESTful integration has no
config flow (`rest/manifest.json` has no `config_flow` key) and is set up in
`configuration.yaml` (`sensor.rest.markdown` line 13, `switch.rest.markdown`
line 13). Its entities can have a `unique_id` but nothing in `rest/*.py`
touches the device registry, so they would be loose entities, polled, with no
discovery and no availability beyond a failed poll.

## Recommendation

**Option 2, the ESPHome native API**, with zeroconf discovery. Unencrypted
at first; encrypted since 2026-12-23.

It is the only option that needs nothing inside Home Assistant beyond adding
the device in the UI, and the only one where you handle no secret and
the display opens no connection. MQTT discovery is the runner-up and the fallback.

What would change this:

- Home Assistant or ESPHome stating that servers other than ESPHome firmware
  are unwelcome, or the integration starting to require something only
  ESPHome firmware can give (a signed identity, a minimum ESPHome version for
  every device, mandatory encryption with no way to provision a key). Then:
  MQTT discovery with a local broker login. `ha::Device` is
  protocol-neutral on purpose, so only `lib/ha_esphome` would be replaced.
- The WiFi path turning out unable to accept a TCP connection or join a
  multicast group through the ESP-12. Then the display has to dial out, which
  is MQTT's shape.
- Wanting other things than Home Assistant (Node-RED, a script) to
  read or control the display. MQTT serves many clients; this serves the
  ESPHome integration and the `aioesphomeapi` library.

## Entities

Device name `netdmd`, so the entity ids below. Names and object ids are fixed
in `lib/ha_esphome/src/server.cpp`; changing one makes Home Assistant create
a new entity and orphan the old one.

| Entity | Type | What it does |
|---|---|---|
| `light.netdmd_display` | light, brightness only | On, off, brightness 1 to 255. Off blanks idle and stream content only: a live pinball source is always shown (see below). |
| `select.netdmd_idle_screen` | select | The idle screen. Options come from the firmware at run time. Listed only if there is at least one. |
| `text.netdmd_message` | text, up to 120 characters | Setting it shows the text in the default colour (255, 96, 0, the idle clock's) for the default duration. Its state is the last message shown. Listed only if the firmware can show messages. |
| `sensor.netdmd_source` | text sensor | `idle`, `stream`, `pinball`, or `none` when nothing is live and the display is black. |
| `binary_sensor.netdmd_pinball_active` | binary sensor, class `running` | On while a pinball host owns the display. |
| `sensor.netdmd_frame_rate` | sensor, fps, diagnostic | Frames shown per second, averaged over 10 s. |
| `sensor.netdmd_uptime` | sensor, s, class `duration`, diagnostic | Seconds since start, sent once a minute. |
| `sensor.netdmd_ip_address` | text sensor, diagnostic | The display's IPv4 address. |
| `sensor.netdmd_firmware_version` | text sensor, diagnostic | `netdmd::version()`. |
| `button.netdmd_restart` | button, class `restart`, config | Restarts the firmware. |

One action, for automations, listed under the same condition as the message
entity:

```yaml
action: esphome.netdmd_show_message
data:
  text: "Laundry done"
  red: 0
  green: 255
  blue: 64
  seconds: 20     # 0: the renderer decides (one scroll pass)
```

All five fields are required: Home Assistant 2026.12.3 marks every argument
of a device-defined action as required (`esphome/manager.py` line 1748).
Colour values are clamped to 0 to 255. An empty text clears the message.

Changes from the proposed list, with reasons:

- **The message is a text entity plus an action**, not one thing. A text
  entity gives a ready-made input box on a dashboard but has no place for
  colour or duration; the action has typed fields for both.
- **`source` has a fourth value, `none`.** The compositor can show black
  when nothing is live; reporting `idle` then would be wrong.
- **The device page shows the firmware version as well** ("0.1.0-frame
  (ESPHome 2026.12.2)"). The sensor is kept because an automation or a
  dashboard cannot read the device page. The part in brackets is the release
  of the protocol the firmware speaks, not software on the board.
- **No update entity.** Home Assistant creates one only for a device that
  the ESPHome Device Builder app holds a configuration for
  (`esphome/update.py` lines 77 to 85). It holds none for netdmd, and none
  must ever be created under that name.
- **Slow sensors are slow on purpose.** Home Assistant's recorder
  database grows with every change. Uptime goes out once a minute;
  frame rate only when it moved by one frame per second or more, or reached
  zero. Nothing is sent while nothing changes.

**Pinball is never hidden.** Turning the light off is a wish about idle and
stream content. `ha::Device` says so in its contract and the board's
implementation honours it: when a pinball host starts sending, the
panel lights whatever Home Assistant last asked for. The light entity keeps
showing what was asked for (off), and `binary_sensor.netdmd_pinball_active`
shows why the panel is lit.

## Setting it up in Home Assistant

Once, after the firmware with this module is on the board and the board is on
the network:

1. Open **Settings > Devices & services**. A card "Discovered: netdmd
   (ESPHome)" is there within a minute or so of the display starting.
2. Press **Add**. Home Assistant asks "Do you want to add the device `netdmd`
   to Home Assistant?". Press **Submit**.
3. Choose an area. Done: the device page shows the ten entities.

If no card appears (mDNS does not cross VLANs, and Home Assistant has a
second NIC on the IoT network): **Add integration > ESPHome**, host
`netdmd.local` or the display's IP address, port `6053`, **Submit**.

It asks for no password and no encryption key: it sets one by itself, see
[Encryption](#encryption). Leave "Allow the device to
perform Home Assistant actions" off: the display never calls Home Assistant.

Rules for later:

- Never create a configuration named `netdmd` in the ESPHome Device Builder
  app. Home Assistant would then offer to "update" the display with ESPHome
  firmware built from it.
- Replacing the board changes the MAC address. Home Assistant then raises a
  "Device conflict" repair for the entry and offers to migrate it
  (`esphome/manager.py` lines 722 to 745).

Steps 1 to 3 were exercised through Home Assistant's API, which is what the
frontend calls: discovery, the `discovery_confirm` step, an empty submit, the
created entry. The wording of the frontend's buttons was not looked at.

## What was built

| Path | What |
|---|---|
| `lib/ha_device` | `netdmd/ha/device.h`: `Device`, the one interface to the rest of the firmware; `Identity`, `Status`, `Message`. Header only. |
| `lib/ha_esphome` | `EsphomeServer`, a `StreamSinkFactory`: the API server. `pb.h`: the Protocol Buffers wire format, written from the encoding guide. |
| `lib/ha_mdns` | `MdnsResponder`, a `DatagramSink`: answers for `netdmd.local` and `_esphomelib._tcp.local`, and for one more host name if asked to. Written from RFC 6762 and RFC 6763. |
| `test/test_ha_pb`, `test/test_ha_esphome`, `test/test_ha_mdns` | 73 unit tests. |
| `tools/ha/run.sh` | The proof against the real peers, one command. |
| `tools/ha/host.cpp` | The module on real sockets with a simulated display: the harness's test peer and the reference for the glue below. |
| `tools/ha/board_build.sh` | Compiles the libraries for the board and prints their size. Uploads nothing. |

Cost on the board, measured with `tools/ha/board_build.sh` on 2026-12-23
(arm-none-eabi-gcc 12.3.1, same platform, board and flags as
`[env:nucleo_f439zi]`, against an empty sketch): **22,056 bytes of flash and
5,484 bytes of RAM**, all static, with the encryption compiled in (10,700 and
4,868 before it). No heap, no `printf`.

The protocol was implemented from `aioesphomeapi` (MIT): `api.proto` for
message numbers and fields, `_frame_helper/plain_text.py` for framing.
ESPHome's own `api.proto` is MIT as well; its C++ is GPLv3 (ESPHome
`LICENSE`: "The C++/runtime codebase ... are published under the GPLv3
license. The python codebase and all other parts of this codebase are
published under the MIT license"). None of that C++ was copied. While the
encryption was being written its source files were downloaded, a few lines were
seen in search output, and the files were deleted without being opened; the
code follows the Noise specification, the RFCs and the MIT-licensed client.

Choices inside the protocol:

- **Reported protocol revision: 1.14.** From 1.15 on a client asks for a
  separate capabilities message (`aioesphomeapi/client.py` lines 601 to 610).
  The server answers that request too, so either path works; both were run
  against the real client. The client library still carries code paths for
  devices as old as revision 1.1 (`aioesphomeapi/model.py`,
  `aioesphomeapi/client.py`, every `APIVersion(1, n)` comparison), which is
  the evidence that reporting a fixed revision is safe.
- **"ESPHome version" field: `2026.12.2`**, the release whose protocol file
  was implemented. Clients use that field to judge a device's protocol age.
  The firmware's own version is sent as the project version, and Home
  Assistant shows both.
- **Unknown messages are ignored**, which is the protocol's rule ("a device
  ignores messages it does not know", `api.proto` lines 458 to 460). Messages
  longer than the receive buffer are skipped the same way.
- **A client that expects encryption where it is not enabled is told so** (the
  board enables it). It gets three
  bytes in plaintext framing and the client library reports "the device is
  using plaintext protocol" (`_frame_helper/noise.py` lines 159 to 166)
  instead of timing out.

## Encryption

The connection uses ESPHome's own encrypted transport,
`Noise_NNpsk0_25519_ChaChaPoly_SHA256`: both sides prove that they have the
same 32-byte key, and every session gets fresh keys of its own.

**Nobody types a key.** Observed with a stock Home Assistant 2026.12.3 and
2026.12.2 (`tools/ha/run.sh`, stage 4):

1. The display has no key at first. It takes unencrypted clients, and says in
   its description that it would take a key.
2. When it is added, Home Assistant makes up a key and sends it over a second,
   encrypted connection that uses the well-known all-zero key. That keeps the
   real key from being read off the network.
3. The display stores the key in flash. From that moment new connections need
   it. One second later the old ones are asked to leave.
4. Home Assistant is turned away once, finds the key it stored, and comes back
   with it. It asks you nothing.
5. Removing the display from Home Assistant clears the key on both sides.

**What it protects.** With a key set, only a client that has it can read the
display's state, set the brightness, switch it off or restart it. Messages
cannot be read, altered, repeated or left out unnoticed.

**What it does not:**

- The picture ports (DDP, DMDStream, ZeDMD). Only the network can limit those.
- The time before the first key. Whoever gets there first can set one; the
  button below undoes that. An attacker who can already redirect traffic
  between the two could stand in the middle of step 2.
- Someone with the board in hand. The key can be read from flash over the
  ST-Link.

**When Home Assistant has lost the key** (a new installation, say): hold the
blue USER button on the Nucleo for ten seconds. The console says `ha: USER
held for 10 s: encryption key forgotten`, and the display can be added like a
new one. The button has not been pressed for real yet; what it calls is unit
tested.

How it is built:

| Part | Where | Notes |
|---|---|---|
| Handshake, message sealing, SHA-256, HMAC | `lib/ha_esphome`, `noise.h` | From the Noise specification (revision 34), RFC 8439, RFC 5869 and FIPS 180-4. Checked byte for byte against the Python `noiseprotocol` package, which Home Assistant's client uses. |
| X25519, ChaCha20, Poly1305 | `lib/monocypher` | Monocypher 4.0.2, unmodified |
| Who gets in, the key messages | `lib/ha_esphome`, `server.h` | `enableEncryption()`; without the call the server behaves as before |
| The key in flash | `lib/ha_esphome`, `key_log.h` | A log of records in one sector. A power cut during a change leaves the old key or the new one: tested at every byte. Old keys are overwritten with zeros. |
| Sector, random numbers | `src/target/keys.h` | Sector 12 at `0x08100000`, the start of the second flash bank. The chip's hardware generator; if it reports an error the connection is refused. |
| Discovery | `lib/ha_mdns` | `api_encryption_supported` without a key, `api_encryption` with one |

Decisions:

- **A key is never taken over an unencrypted connection.** Home Assistant
  releases that only know that way cannot add the display with encryption.
  2026.12.2 and 2026.12.3 know the newer one.
- **A wrong key is found out before any curve arithmetic**, so a stranger
  costs the main loop a few hashes and not 30 ms.
- **A message longer than the buffer ends an encrypted session**, where an
  unencrypted one skips it: its tag could not be checked.
- ESPHome's C++ is GPL and was not used. The client's side
  (`aioesphomeapi/_frame_helper/noise.py`, MIT) and Home Assistant's
  `esphome/manager.py` lines 1032 to 1260 are what this was written against.

Measured on the board, 2026-12-23 (aioesphomeapi 46.35.1 from the
workstation, a 30 frames per second picture running):

| What | Result |
|---|---|
| Arithmetic of one handshake | 30.0 ms, once per connection |
| Connecting with the key | 33 to 35 ms, ten times |
| Longest pass of the main loop | 33.8 ms, the handshake included |
| Panel | 0 overruns, 0 DMA errors |
| Key after a restart | Still there; client back in 4 s |
| Key after flashing the firmware again | Still there; unencrypted clients still refused |
| Memory | 720 bytes more RAM, about 1.2 KB of stack during the handshake |

So a pinball frame that arrives while Home Assistant connects can be shown up
to 30 ms late. Home Assistant connects once and stays.

## What the board and the simulator must provide

`tools/ha/host.cpp` does all of this with POSIX sockets in about 440 lines
and is the thing to read next to this list.

**1. An implementation of `ha::Device`** (`lib/ha_device`). Ten methods:

| Method | Wire it to |
|---|---|
| `status(out, now_ms)` | `on` and `brightness` as last set; `idle_screen` from the idle renderer; `source` and `blank` from `Compositor::shown()` and `showingBlack()`; `frames_shown`, a counter incremented whenever `Compositor::poll()` returns true; `ip`, the interface's IPv4 address. Called several times a second: must only copy values. |
| `idleScreenCount()`, `idleScreenName(i)` | The screens to choose between: at most 16, names of at most 32 ASCII characters that never change. 0 if there is no choice; the select entity is then not listed. |
| `canShowMessages()` | True once something can draw a text message. While false, the message entity and the action are not listed and `showMessage` is never called. |
| `setPower(on)`, `setBrightness(level)` | `Panel::setBrightness`. Power off must not hide a live Pinball source. |
| `setIdleScreen(i)` | The idle renderer. |
| `showMessage(message)` | Whatever draws messages: UTF-8 text of at most 480 bytes (not terminated, valid only during the call), a colour, a duration in seconds with 0 meaning "one pass". Return false to refuse. |
| `restart()` | A system reset, a moment later: let the main loop run for about 100 ms first so the TCP stack can send what is queued. |

Plus one `ha::Identity`, static, filled in before the network comes up:
`name` (`config::kHostname`), `friendly_name`, the interface's real `mac`,
`version` (`netdmd::version()`).

**2. A TCP listener on port 6053** (`EsphomeServer::kPort`):

- For each connection call `accept(writer, now_ms)`. Null means all four
  slots are taken: close the connection.
- Hand received bytes to `feed()`. When it returns false, send what the
  writer already accepted, close, then call `closed()`.
- `ByteWriter::write` takes a message whole or not at all, and **must accept
  up to 663 bytes when its buffer is empty** (`EsphomeServer::kTxBytes`, a
  7-byte header and a 16-byte tag). Returning false when full is fine: the server keeps the message and
  retries from `poll()`.
- Set `TCP_NODELAY`: the messages are small and Home Assistant waits for
  each answer.

**3. `EsphomeServer::poll(now_ms)` from the main loop**, every few
milliseconds. It reads the status, sends changes, retries refused output and
pings silent clients. It does no work when nothing changed.

The module is not reentrant. `accept`, `feed`, `closed`, `datagram` and both
`poll` calls have to come from the main loop, not from the network stack's
interrupt.

**4. For discovery, a UDP socket on port 5353 that is a member of the group
224.0.0.251:**

- Hand every datagram received there to `MdnsResponder::datagram()`, with a
  writer that sends to 224.0.0.251 port 5353.
- Call `MdnsResponder::poll(now_ms, writer, client_connected)` from the main
  loop with the same writer. It announces the service when the address arrives
  or changes. While no client is connected it signs off and comes back two
  seconds later, first after 5, 15, 35 and 75 seconds, then every minute, 12
  times in all. Home Assistant needs that after a change of address: it does
  not take a new one while it believes it is connected (`esphome/config_flow.py`,
  `_async_validate_mac_abort_configured`), and its mDNS library reports only
  records that are new or changed (python-zeroconf, `_services/browser.py`;
  both read 2026-12-23).
- Receive buffer: a full Ethernet frame (1472 bytes of UDP payload) if it can
  be spared. A shorter buffer still works: a query cut short is answered as
  far as it was read.
- Give the DHCP client the same host name, so that `netdmd.local` and the
  router's name for the lease agree.

Discovery is optional. Without the UDP socket everything else works, and you
add the display by address.

The responder can answer a second host name with the same address:
`MdnsResponder::Service::alias`, off by default. It is there for pinball.
[ZeDMD protocol notes](zedmd.md) records that both pinball hosts look for the
display as `zedmd-wifi.local` when no address is configured and that netdmd
does not answer that name. Setting `alias = "zedmd-wifi"` makes it answer, so
the address line in the pinball ini files can be left out. The board turns it
on (`src/target/main.cpp`). It was checked against python-zeroconf, not
against a pinball host.

On point 2: stage 2 of `tools/ha/run.sh` includes a session with a 600-byte
send buffer, in which the host refused writes and the entity list and all
states still arrived complete. 600 is below the 646-byte rule only because
no message in that session was longer. The rule covers the worst case, the
device description with every string at full length, which the unit tests
exercise.

One thing `io.h` cannot express: a
sink can ask for its connection to be closed only by returning false from
`feed()`, so a server cannot close a connection from a timer. When a client
goes silent (no reply to a ping for 90 s) the server stops sending to it and
frees nothing; the slot comes back when the transport calls `closed()`. With
LwIP that happens when its retransmissions of the unanswered ping give up. A
`close()` on `ByteWriter`, or a "wants close" query on `StreamSink`, would
make it prompt.

## Where the other modules stand

- **Idle screens.** The board offers two: "Clock 12-hour" and "Clock 24-hour"
  (`src/target/ha_board.h`). The choice lasts until the next start.
- **Messages.** Nothing draws a text message yet: `lib/idle` has a canvas and
  fonts but no message screen. `canShowMessages()` returns false, so the
  message entity and the action do not appear in Home Assistant. They work up
  to the `Device` interface and appear by themselves, on the next connection,
  after a firmware that can draw messages.

## Verification

Run on 2026-12-23 under WSL2 (Ubuntu 22.04, g++ 11.4.0, PlatformIO Core
6.1.19), before the module was wired into the firmware. Nothing touched a Home
Assistant in use.

```bash
pio test -e native        # 307 tests on main that day, 73 of them this module's
pio run -e nucleo_f439zi  # the firmware still builds (it did not link this module yet);
                          # sim and hub75_bringup were built as well
tools/ha/run.sh           # the real peers, four stages; non-zero exit on any failure
tools/ha/board_build.sh   # the libraries compile and link for the board
```

`tools/ha/run.sh` fetches its Python packages with `uv` when it runs; nothing
is vendored. Stages 2 to 4 run in a network namespace that has a loopback
interface and nothing else (`unshare`, no root needed): stages 3 and 4 send
multicast and start a Home Assistant, and this way no packet can leave the
machine and the real Home Assistant cannot see the test device. The first
run of stage 4 installs Home Assistant into `~/.cache/netdmd-ha` (about 1 GB,
several minutes); `tools/ha/run.sh --quick` leaves stage 4 out.

| Stage | Peer | Result |
|---|---|---|
| 1 | The unit tests rebuilt with AddressSanitizer and UBSan, warnings as errors | 13 + 42 + 20 + 19 tests, clean |
| 2 | `aioesphomeapi` 46.30.0, the version Home Assistant 2026.12.3 pins, over TCP | 236 checks pass |
| 3 | `python-zeroconf` 0.154.1 (Home Assistant pins 0.154.0), over UDP multicast | 24 checks pass |
| 4 | Home Assistant 2026.12.3 from PyPI, stock, throwaway configuration; also 2026.12.2 | 77 checks pass |

Stage 2 covers: hello and login as Home Assistant sends them; the device
description; all ten entities and the action, decoded by the real library;
every command reaching the simulated display, and its state coming back;
changes that start at the display; a second client connecting while the first
stays; a small send buffer; a fifth client refused and the slot reused; an
encrypted client told the device is plaintext; and a display that cannot show
messages and has no idle screens, where only the eight entities that work are
listed; and encryption: the first key, wrong keys, a power cut, a changed key
and a cleared one. The main session runs twice, with the device reporting
protocol revision 1.14 and 1.21.

Stage 4 is the one that answers "does Home Assistant adopt it": Home Assistant
discovers the device by zeroconf without being told; the flow needs no input;
one device is created with the right name, manufacturer, model, version and
MAC; the ten entities exist with the right types, categories and first
states; `light.turn_on`, `light.turn_off`, `select.select_option`,
`text.set_value`, `button.press` and `esphome.netdmd_test_show_message` reach
the display; pinball starting shows up; the device process is killed and
restarted and Home Assistant marks the entities unavailable and reconnects by
itself; there is no repair issue, no pending flow and no error in the log.
All of that runs encrypted, with a key Home Assistant set by itself, and
removing the device clears the key.

Also run: stages 1 to 3 with `AIOESPHOMEAPI_VERSION=46.35.1` (the newest
release that day): all pass.

Not part of these checks:

- What the extra work in the main loop does to frame timing. It should be
  nothing measurable (a status read four times a second, a few hundred bytes
  on change), but that is an expectation, not a measurement.
- The frontend's own screens. On 2026-12-23 a Home Assistant 2026.12.2 in use
  discovered the real display by itself, and it was added from there.

**Before updating the real Home Assistant**, try the new version here first:

```bash
HA_VERSION=2027.1.0 tools/ha/run.sh
```

## Open risks

- **Nothing draws a message yet.** See
  [Where the other modules stand](#where-the-other-modules-stand). The Home
  Assistant half is done; the display half is a message screen that somebody
  has to build, most naturally in `lib/idle`.
- **No written promise to third-party servers.** ESPHome's documentation
  names the users of the protocol as "the ESPHome tool, Home Assistant and
  ioBroker" (`api.mdx` lines 9 to 10) and counts control over the protocol as
  an advantage: "it's really easy for us to roll out stability improvements"
  (lines 1060 to 1061). Home Assistant's page describes the integration in
  terms of ESPHome devices. The protocol file is public and MIT, old devices
  are kept working, and the Open Home Foundation ships a non-ESPHome server
  of its own, but nobody has promised that this stays so. Mitigation: the
  harness, run before each Home Assistant update; and the fallback above.
- **Encryption covers Home Assistant's port only.** The picture ports take
  frames from anyone who can reach them: DDP, DMDStream and the pinball
  protocol have no encryption to switch on. See [Encryption](#encryption).
- **mDNS across VLANs.** The Home Assistant baseline notes that mDNS does not
  cross to client subnets behind the second NIC. If the display sits on a
  network Home Assistant cannot hear, add it by address.
- **The responder does not defend its name.** It never probes for or
  resolves a conflict (RFC 6762, section 8). Two devices called `netdmd` on
  one network would both answer. Give the second one another name (`lib/netdmd_core`, `config.h`).
- **Connections are bounded at four.** Home Assistant uses one, and two
  while adding the device. A leaked half-open connection holds a slot until
  the TCP stack times it out (see the `io.h` note above).
- **The ESPHome Device Builder app was not looked at.** Whether it lists the
  display, and what it offers to do with it, is unknown. The rule above
  (never create a configuration for it) holds either way.

Available and not used: Home Assistant will tell a device the time and the
time zone on request (`GetTimeRequest`, `api.proto` lines 1159 to 1203). The
idle clock could take its time from there if the board has no other source.

## Sources

Read on 2026-12-23. Line numbers refer to these versions.

| What | Version |
|---|---|
| Home Assistant core, `homeassistant/components/{esphome,mqtt,wled,rest}` and `loader.py` | tag `2026.12.3`, commit `88cf139` |
| Home Assistant documentation, `source/_integrations/*.markdown` (<https://www.home-assistant.io/integrations/esphome/>, `/mqtt/`, `/wled/`, `/rest/`) | branch `current`, commit `52f2a2c` (2026-12-22) |
| Mosquitto broker app, `mosquitto/DOCS.md` in `home-assistant/addons` | version 7.1.3, commit `5944f00` |
| `esphome/aioesphomeapi`: `aioesphomeapi/api.proto`, `client.py`, `connection.py`, `model.py`, `_frame_helper/` | tag `v46.35.1`, commit `ea5a3cb`; MIT |
| ESPHome documentation, `src/content/docs/components/api.mdx` (<https://esphome.io/components/api/>) | branch `current`, commit `809f59f` (2026-12-21) |
| ESPHome `LICENSE` | tag `2026.12.2`, commit `95e8e79` |
| `OHF-Voice/linux-voice-assistant` | branch `main`, commit `eed86e1` (2026-12-21) |
| Protocol Buffers encoding | <https://protobuf.dev/programming-guides/encoding/> |
| mDNS and DNS-SD | RFC 1035, RFC 6762, RFC 6763 |
