<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# Self-healing

PlayPlay OS keeps something on air when a source dies, and keeps the
network outputs alive when the console itself stops. There are three
layers, each covering what the one above it can't.

## 1. Filler on dead air (inside the console)

The healer (`console/heal.hpp`) sits between the switcher's program and the
outputs and looks at every program picture (a sparse sample, a few hundred
pixels, so it costs nothing on the air path). It watches for:

| Trouble | Default | What it means |
|---|---|---|
| No signal | 2 s | the source on program has stopped sending pictures (the router is showing its slate) |
| Black | 8 s | 98% or more of the picture is black |
| Frozen | off | the picture hasn't changed at all (stills are often meant, so this is off unless set) |

When one lasts past its limit, the filler slate goes to air in program's
place: the station's picture, the logo and a line of text ("We'll be right
back" unless changed). An error alert goes up in the tray, the multiviewer's
program window says FILLER ON AIR, and the taskbar shows it too.

Filler comes off by itself when program has been clean for `recover_s`
seconds (3 by default). It also comes off at once when the operator cuts to
BARS, BLACK or COLOUR, because those are put on air on purpose and are
never healed.

The operator, the API, `pp` and automations drive it with actions:

| Action | Risk | What it does |
|---|---|---|
| `heal.status` | read | filler on or off, what is being watched, the settings, the standby engine |
| `heal.filler {on}` | on air | put filler up by hand, or take it down |
| `heal.set {on, nosignal_s, black_s, freeze_s, recover_s, text}` | on air | change the settings; saved in `console.conf` |

Both changing actions are on-air actions, so the assistant asks first and
unattended automations can't run them.

## 2. The standby engine (`playplay-standby`)

A second, small program that runs beside the console. The two share a page
in `/run/playplay-air/air` (the air link, `core/airlink.hpp`):

- the console beats once a frame and writes its program format and how many
  UDP outputs it has on air;
- the standby engine beats ten times a second.

When the console's heartbeat has been gone for 1.5 s, the standby engine
draws the same filler slate in the console's format, encodes it, and sends
it to every UDP output the console has switched on (from its `io.conf`).
Receivers downstream keep getting a valid stream instead of nothing.

When the console beats steadily again for half a second, the standby engine
stops. The console holds its own outputs while the standby engine says it is
sending, so the two never send to the same place at once; the gap at the
hand-back is a frame or two.

It covers UDP outputs only. Recordings to files pause while the console is
down, and NDI and casting come back with the console.

If the console never starts (at boot, or when it has been stopped), the
standby engine sends filler after the same 1.5 s. To take the outputs off
air on purpose, switch them off in the I/O window first, or stop
`playplay-standby.service` as well.

## 3. The system watchdog

`playplay-console.service` is a notify service with `WatchdogSec=10`: the
frame clock tells systemd it is alive twice a second. A console that hangs
(as opposed to crashing) is ended after 10 seconds and started again
(`Restart=always`). The standby engine has the same, with 5 seconds. While
the console is being restarted, layer 2 keeps the outputs on air.

## What isn't covered yet

- A second machine taking over (the multi-machine plan waits for the real
  hardware runs).
- SDI outputs: the standby engine needs the hardware broker to share a
  DeckLink or DekTec card with the console.
- Filler from a clip or a playlist: the slate is a still for now.
