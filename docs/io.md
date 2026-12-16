# Inputs and outputs

The **Inputs and outputs** window (launcher group INPUTS, letter I) is where
cameras, capture sticks, control surfaces and outgoing streams are set up.
Everything in it is also an action in the command layer (see
[automation.md](automation.md)), so a script or the assistant can do the same.

## Cameras: plug and play

The console has camera inputs (`--cameras N`, 0 to 8, 2 by default). Each one
is set to **auto**, a named device, or **none**.

- The hub scans `/sys/class/video4linux` and keeps only capture nodes. A USB
  camera or HDMI capture stick shows up as soon as the kernel makes its
  `/dev/videoN`, with no restart.
- An auto camera takes the first free device. When a device goes away, its
  camera input shows its last picture, an alert goes to the tray, and the
  camera picks the device up again when it comes back.
- Supported formats: YUYV, UYVY, NV12, YU12 and, when the image has
  libavcodec, MJPEG. Pictures are scaled with letterboxing into the
  programme size.
- A device is named by its stable USB path, so a camera keeps its place when
  it is moved to another port of the same hub.

## Devices and control surfaces

The Devices tab lists keyboards, mice, jog/shuttle controllers, keypads,
gamepads, MIDI ports and Stream Decks found in `/proc/bus/input/devices`,
`/dev/snd` and `/dev/hidraw*`, plus sound cards.

**Claim** a device to keep it for bindings only: the console grabs it, so its
keys no longer type or move the pointer. The last keyboard can't be
claimed, so typing always works.

### Bindings

A binding runs an action when a trigger fires. Use **Learn**, press the button
or move the control, then type the action and its arguments and press
**Bind**. Trigger strings:

| Trigger | What fires it |
|---|---|
| `key:DEVICE:CODE` | a key or button press |
| `abs:DEVICE:CODE:+` / `-` | a hat (d-pad) pushed one way |
| `rel:DEVICE:CODE:+` / `-` | a jog wheel or dial turned one step |
| `midi:DEVICE:note:CH:N` | MIDI note on (channel from 1) |
| `midi:DEVICE:cc:CH:N` | MIDI controller |
| `deck:DEVICE:N` | Stream Deck key N |

An argument whose whole value is `"$value"` gets the trigger's value (a
fader's position, 0 to 127), and the binding then runs on every move. Without
`$value`, a controller fires once each time it crosses the middle going up.

Bound actions run as surface calls, at their own risk level. The `io.*`
actions can't be bound, except `io.camera_assign` and `io.output_set`, and no
Remove-risk action can be bound.

## Outputs

An output sends the programme out. Built now:

- **udp**: MPEG-TS over UDP to `host:port` (unicast or multicast).
- **file**: a recording in the Recordings folder of the media library.

SRT, RTMP and NDI outputs are listed but refused until they are built. NDI
comes with the NDI support, which loads the NDI runtime installed on the box
and ships nothing of it.

## Saved settings

Camera choices, claims, bindings and outputs are kept in `io.conf` in the
console's state folder and loaded at start.

## Actions

| Action | Risk | Arguments |
|---|---|---|
| `io.devices`, `io.cameras`, `io.bindings`, `io.outputs` | Read | none |
| `io.rescan` | Change | none |
| `io.camera_assign` | OnAir | `camera` (from 1), `device` (`auto`, `none` or an id) |
| `io.claim` | Change | `device`, `on` |
| `io.learn` | Change | `on` |
| `io.bind` | OnAir | `trigger`, `action`, `args` (object), `label` |
| `io.unbind` | Change | `trigger` |
| `io.press` | OnAir | `trigger`, `value` |
| `io.output_add` | OnAir | `name`, `kind`, `target`, `kbps`, `on` |
| `io.output_set` | OnAir | `name`, `on` |
| `io.output_remove` | Remove | `name` |
