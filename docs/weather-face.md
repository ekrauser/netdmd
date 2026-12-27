# Weather face

An optional program for Home Assistant that turns the display into a weather
clock and shows alerts. It draws every picture itself and sends it over the
network as [DDP](protocols.md). The firmware needs no change for it, and
works without it.

![Every weather in two themes, the cloud colours, and two alerts](img/weather-face.png)

It runs as an app in [AppDaemon](https://appdaemon.readthedocs.io), which is
an add-on for Home Assistant. It needs nothing but Python's standard library.

- **When it stops, nothing breaks.** The display goes back to its own clock
  after a few seconds without pictures.
- **Pinball goes first.** A game outranks this stream on the display
  ([Architecture](architecture.md)). Nothing has to be stopped before playing.

## Install

1. Install the AppDaemon add-on in Home Assistant and start it.
2. Copy the folder `appdaemon/netdmd_face/` into AppDaemon's app folder. Its
   log names that folder at every start (`Using ... as app_dir`). A path there
   that begins with `/config/` is `/addon_configs/a0d7b954_appdaemon/` in
   Home Assistant's file editors.
3. Copy `appdaemon/netdmd_face.example.yaml` to `netdmd_face.yaml`, fill in
   your weather entity and the display's address, and put it into the same
   folder.
4. Restart the add-on. Its log then has a line `netdmd_face: up: display ...,
   state FACE`.

The folder has to keep its name, and its `__init__.py`: AppDaemon loads all
apps into one Python process, and the folder being a package is what keeps its
file names apart from those of other apps.

## Settings

| Setting | Default | What it does |
|---|---|---|
| `entity_weather` | none, needed | A weather entity: condition and temperature |
| `entity_ip` | | The display's address sensor. A change is followed at once, for example from the cable to WiFi |
| `display_ip` | | A fixed address, used while `entity_ip` has no value |
| `ddp_port` | 4048 | |
| `theme` | `synthwave` | `cyberpunk`, `synthwave` or `terminal` |
| `entity_theme` | | A dropdown with those three names, instead of `theme` |
| `entity_condition` | | A dropdown that picks the picture: `Sun`, `Moon`, `Sun + Cloud`, `Cloudy`, `Rain`, `Storm`, `Snow`, `Fog`, `Wind`, `Moon + Cloud`. Any other option follows the weather |
| `entity_clouds` | | A dropdown for the clouds' colour: `Natural`, `Sunset`, `Ocean`, `Candy`, `Gold`, `Violet`, `Emerald`, `Fire`. Any other option is the theme's own |
| `entity_face` | on | Off: no weather face. Alerts still play |
| `entity_mute` | off | On: alerts are dropped, except those with `force` |
| `entity_enable` | on | Off: nothing is sent at all, and waiting alerts are thrown away |
| `entity_sun` | `sun.sun` | Day or night, and the text's colours |
| `message_event` | `netdmd_message` | The event that brings an alert |
| `fps_face`, `fps_message` | 20, 30 | Pictures a second |

A switch or dropdown that is set but unavailable counts as off, or as the
default.

## Alerts

Fire the event from an automation or a script:

```yaml
action:
  - event: netdmd_message
    event_data:
      text: "WASHER DONE"
      color: [255, 0, 255]
      duration: 10
```

| Field | |
|---|---|
| `text` | Needed. Accents are taken off, and characters outside ASCII left out |
| `color` | `[r, g, b]` or `"#rrggbb"`. White when missing |
| `duration` | Seconds. The text always finishes its pass across the display, and runs as many whole passes as this needs |
| `force` | `true` plays it although alerts are muted |
| `anim` | An icon by name: `alarm`, `leak`, `doorbell`, `laundry`, `mail`, `door`, `infra`, `ok`, `warn`, `crit`, `info`. `none` for no icon |

Without `anim` the text picks the icon, by the rules in `icons.py`. Up to ten
alerts wait in line. One that waits goes before the face, and plays even when
the weather is missing or the face is turned off.

This is separate from the firmware's own message
([Home Assistant](home-assistant.md)), which needs no AppDaemon but has no
icons.

## How it works

| File in `appdaemon/netdmd_face/` | |
|---|---|
| `app.py` | Reads Home Assistant, decides between silence, face and message, keeps the pace |
| `picture.py` | Draws the face and the alerts. Pure functions: the same moment gives the same picture |
| `clouds.py` | The clouds, and their colours |
| `art.py` | Sun, moon, fog and wind, and the themes |
| `colours.py` | Text colours from temperature, condition and time of day. `synthwave` colours the temperature by its value alone |
| `icons.py`, `icon_*.py` | The alert icons and the rules that pick one |
| `fonts.py` | The firmware's own fonts, written by `appdaemon/tools/convert_fonts.py` |
| `ddp.py` | Splits a picture into packets |

- **No gamma here.** The display applies its own.
- **On any error the app goes silent** and looks again after 30 seconds. It
  never sends a picture to repair something.
- **The stream never reads Home Assistant.** On AppDaemon's event loop
  `get_state` returns a Task and not a value, so every switch would read as
  off. The callbacks keep a snapshot, and the stream uses that.
- **A new cloud colour** is five steps from shadow to highlight in `PALETTES`
  in `clouds.py`, and an option with the same name in the dropdown.
- The first picture after a change of weather or colour takes longer: the
  clouds are drawn once and then only moved.

## Tests

```bash
python3 appdaemon/test_netdmd_face.py     # about 15 seconds
python3 appdaemon/tools/preview.py        # draws docs/img/weather-face.png again
```

Run on 2026-12-24, on a PC:

- All 23 tests pass, with Python 3.12 and 3.13.
- In a real AppDaemon 4.5.13 with made-up weather, next to another app that
  has files of the same names (`ddp.py`, `fonts.py`): both load and run. The
  face came at 20 pictures a second, a message at 30, and a change of the cloud
  colour was taken over while running. Drawing took 3.2 ms a picture.

On the real display since 2026-12-24, over WiFi, in the AppDaemon add-on:
drawing takes 5.1 ms a picture there, and the display reports 19 pictures a
second.

Not tested: a weather entity in °C outside the tests.
