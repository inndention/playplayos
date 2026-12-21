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

## Network cameras and PTZ

The **Network** tab finds cameras and senders on the local network and keeps
a list of network cameras. A network camera is an input like a USB camera,
but it's never taken by **auto**: it goes on a camera input only when someone
picks it.

- **Search** sends one ONVIF WS-Discovery probe (UDP 3702 on
  239.255.255.250) and mDNS questions for NDI (`_ndi._tcp`) and RTSP
  (`_rtsp._tcp`) senders on 224.0.0.251, then listens for two seconds. It
  runs once a minute in the background too. A source that doesn't answer
  three searches in a row drops off the list.
- **Use** on an ONVIF result fills in the form with its address. Add a user
  name and password and **Add camera**: the console asks the camera for its
  first stream and its PTZ service (WS-Security digest, so the password never
  crosses the network in the clear). Plain `http://` ONVIF addresses only for
  now.
- A camera can also be added by its stream address alone: `rtsp://`,
  `rtsps://`, `srt://`, `rtmp(s)://`, `udp://`, `rtp://`, `http(s)://` or a
  file path.
  Addresses with a user name or password in them are refused; type those in
  the form's fields instead.
- Streams are read through `ffmpeg` (in the image), started without a shell,
  scaled with letterboxing to the programme size. The last line ffmpeg
  printed shows in the camera's state, with any password taken out.
- NDI senders show in the results whether or not the NDI runtime is
  installed. With it installed, **Use** fills in `ndi://` and the source's
  name, and the source becomes a camera input (see NDI below).

Passwords are typed only in the window's password field. They're kept in
`net.secret` (owner-only, mode 0600) in the console's state folder, never in
`netcams.conf`, never logged, and no action returns them.

### PTZ

The Cameras tab has a PTZ pad for the camera input picked with its **camera**
button: pan, tilt, zoom in and out (each press moves for 0.4 s), **home**,
and presets 1 to 6. Press **save**, then a preset number, to store the
current position there.

| PTZ kind | How it's driven |
|---|---|
| `onvif` | ONVIF PTZ service: ContinuousMove, Stop, GotoPreset, SetPreset, GotoHomePosition |
| `visca-ip` | VISCA over IP (Sony framing), UDP 52381 by default |
| `visca-udp` | raw VISCA over UDP, port 1259 by default |
| `visca-tcp` | raw VISCA over TCP, port 5678 by default |
| USB | UVC pan, tilt and zoom controls, found by themselves; presets are kept in memory |

A PTZ command that fails raises an alert in the tray and drops the
connection, so the next press starts afresh.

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
  (The aircheck records program all the time on its own; see
  `aircheck.md`.)

- **ndi**: the programme as an NDI source, uncompressed UYVY at the
  programme size and rate. The target is the NDI name (empty: "PlayPlay" and
  the output's name); the runtime puts the machine's name in front. Needs the
  NDI runtime (see below).
- **display**: a monitor plugged into the console's computer, beside the
  console's own screen, as a clean feed or a confidence monitor. The target
  is the screen's connector name as the kernel gives it (`HDMI-A-2`, `DP-1`;
  empty: the first spare screen), and the Outputs tab lists the spare screens
  when the kind is display. The screen runs in its own preferred mode and the
  picture is fitted to it with its shape kept. While the Plasma desktop has
  the screens it waits, and shows again when the console takes them back.
  One output per screen; each screen needs a display controller of its own
  on the card.
- **virtual**: a virtual camera that every other program on the box (a
  browser, OBS, a video call) lists as a webcam. The target is the camera's
  name, `PlayPlay Out 1` to `PlayPlay Out 4` (empty: the first free one). The
  picture goes out at the source's own size unless the output is stretched
  (see "Stretching and frame rate"). See "Virtual cameras and the
  virtual microphone" below.

SRT and RTMP outputs are listed but refused until they are built.

### What each output carries

Every output carries **program** unless it's routed to something else:
**preview**, any switcher input (`input:1` is the first, as the switcher
numbers them), or a saved [multiviewer layout](multiview.md) (`multiview:1`). Use the output's **From** button on the Outputs tab to step
through the sources, or the **Routing** tab: a row for each output, a column
for each source, and the lit cell is what that output carries. A running
output restarts on its new source; nothing else on air changes.

Streams and recordings of the same source share one encoder, and up to six
sources can be encoded at once. NDI, display and virtual outputs copy their
source directly, so they don't count toward that. A routed input has to be the programme's size;
the switcher's inputs always are.

### Stretching and frame rate

NDI, display and virtual outputs can each be stretched to a size of their
own and sent at a frame rate of their own, without touching the programme or
any other output. Streams and recordings always go out at the programme's
size and rate.

- **Size**: `WIDTHxHEIGHT`, an even width from 16 to 7680 and a height from
  16 to 4320. Empty keeps the source's size. The picture fills the size
  exactly (no borders), so pick a size with the same shape to keep it.
- **Stretch filter**, quickest first: `nearest` (blocky, for pixel art or a
  test), `bilinear` (soft), `bicubic` (Catmull-Rom, the default, sharp with
  little ringing) and `lanczos` (three lobes, the sharpest; a little ringing
  on hard edges). When a picture shrinks, the filter widens with it, so fine
  detail averages out instead of shimmering.
- **Rate**: `23.976`, `24`, `25`, `29.97`, `30`, `50`, `59.94`, `60`, `120`,
  or any `n/d` from 1 to 240 frames a second. Empty keeps the source's rate.
- **Retime**: `blend` (the default) makes each new frame by mixing the two
  source frames on either side of it by time, so motion stays smooth with no
  judder, a frame late; `repeat` drops or repeats whole frames, with no
  delay.

The **Shape** button on each picture output's row steps through ready-made
shapes (as it comes; 1920x1080 bicubic or Lanczos; 1280x720; 3840x2160
Lanczos; 1080 at 59.94 or 50 blended; 720 at 30 repeated). The
`io.output_shape` action, the `pp` command line and the assistant can set any
size, filter, rate and retime. A running output restarts on its new shape.

Motion-compensated frame interpolation (new frames drawn from estimated
motion, not blended) is for renders: Edit's render settings have it as a
frame-rate conversion choice, since it costs far more than a live output can
spend per frame.

## Sound

The **Sound** tab lists the box's sound cards. Any card that plays can carry
**Program** sound, and a second one can carry a **Monitor** mix (the same
sound, on its own card, for a studio speaker or headphones). The playout's
own sound (the clip on air) goes to the program card too; while
microphones are mixed in, a card named like `hw:1,0` is shared through
ALSA's `dmix:1,0` so both can play at once.

Cards that record (microphones, line inputs, a USB mixer) can be added as
inputs. Each one is heard:

- **always**,
- **with a camera**: only while that switcher input is on program, so a
  presenter's microphone opens when their camera is taken, or
- **muted**.

Each input has a gain from -60 to +20 dB and a level meter; the program
meter sits at the top. Sound runs at 48 kHz, 16-bit stereo, in 10 ms
blocks. A card that won't open says why on its row and is tried again.
With no inputs added the mixer leaves the cards alone, and only the
playout plays.

Up to 16 inputs can be added. `PLAYPLAY_PLAYOUT_AUDIO` (`alsa:DEVICE`,
`pulse` or `off`) still overrides where the playout's sound goes.

## Virtual cameras and the virtual microphone

The image loads two kernel modules at boot (`/etc/modules-load.d/playplay-virtual.conf`):

- **v4l2loopback** makes eight virtual cameras. `PlayPlay Out 1` to `4`
  (`/dev/video40` to `43`) carry what the console sends with a **virtual**
  output: program, preview or any switcher input, routed like any output.
  Other programs see them as webcams. The console never lists these four as
  camera inputs, so it can't take its own output back in.
  `PlayPlay Window 1` to `4` (`/dev/video44` to `47`) go the other way: they
  carry desktop windows into the console (below).
- **snd-aloop** makes a loopback sound card called `PlayPlay`. Sound played
  into `hw:PlayPlay,0,N` comes out of `hw:PlayPlay,1,N`. On the Sound tab:
  - **Apps hear program** sends the program mix (the microphones and line
    inputs as they follow the picture) to `hw:PlayPlay,0,0`, so other
    programs record it from `hw:PlayPlay,1,0` as a microphone.
  - **Add sound from apps** adds `hw:PlayPlay,1,1` as an input: whatever a
    program plays into `hw:PlayPlay,0,1` is then mixed in like any input,
    following a camera if you like.

  The playout's own clip sound still goes to the program card only.

On the Plasma desktop, PipeWire sees the same devices, so the desktop's sound
settings can point any program's sound at the loopback card.

### Desktop windows as camera inputs

On the Plasma desktop, **Share a Window with PlayPlay** (in the app menu, or
`playplay-window-share add` in a terminal; `--screen` for a whole screen)
opens the desktop's screen-sharing dialog. The window picked there goes to the
next free `PlayPlay Window` camera, at 1920x1080 and 30 frames a second with
its shape kept, and the console lists that camera on the Cameras tab like a
USB one, so it can be a switcher input.

Shares are kept: the dialog hands back a token, kept in
`~/.config/playplay/window-shares.json` (the desktop user's alone), and the
desktop starts each share again when it starts, without asking, unless the
window is gone. A share whose window closes asks again. `playplay-window-share
list` shows them and `remove N` stops one. It needs `gst-launch-1.0` with the
PipeWire plugin and Python's GObject bindings, which the image has.

### To any device on the network

Any switcher input, a shared window included, can go out as NDI: add an
**ndi** output and route it to that input on the Routing tab. Every NDI
receiver on the network then sees it by its NDI name.

## NDI

PlayPlay OS ships no part of NDI. When the NDI runtime for Linux is
installed on the box (from NDI Tools or the NDI SDK), the console loads it at
start and:

- NDI sources become camera inputs: add one on the Network tab with the
  address `ndi://` followed by its full name, e.g.
  `ndi://STUDIO-PC (Program)`. A PTZ camera that speaks VISCA can have its
  VISCA address typed in too.
- the programme can go out as an NDI source (an **ndi** output).
- searches also ask the runtime's own finder, which sees senders in other
  groups or behind a discovery server.

The runtime is looked for in this order: the file named in
`$PLAYPLAY_NDI_LIB`; `libndi.so.6` and `libndi.so.5` in
`$NDI_RUNTIME_DIR_V6` and `$NDI_RUNTIME_DIR_V5`; then `libndi.so.6`,
`libndi.so.5` and `libndi.so` wherever the system's loader looks. `io.network`
reports whether it was found, its version, or why not.

Without the runtime, NDI senders still show in searches (they announce
themselves over mDNS), and the window says the runtime is needed to use them.

## Saved settings

Camera choices, claims, bindings and outputs are kept in `io.conf` in the
console's state folder and loaded at start; the Sound tab's choices are kept
in `audio.conf` beside it. Network cameras are kept in
`netcams.conf`, and their passwords in `net.secret`.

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
| `io.output_add` | OnAir | `name`, `kind`, `target`, `kbps`, `on`, `source` |
| `io.output_set` | OnAir | `name`, `on` |
| `io.output_remove` | Remove | `name` |
| `io.output_shape` | OnAir | `name`, `size` (`WxH`, empty: as it comes), `stretch` (`nearest`, `bilinear`, `bicubic`, `lanczos`), `rate` (empty: as it comes), `retime` (`blend` or `repeat`) |
| `io.screens` | Read | none (spare screens for display outputs) |
| `io.virtual_cameras` | Read | none (free virtual cameras for virtual outputs) |
| `io.sources` | Read | none (program, preview and each switcher input, with names) |
| `io.route` | OnAir | `output`, `source` (`program`, `preview`, `input:N` or `multiview:N`) |
| `io.audio` | Read | none (program and monitor cards, inputs with levels, the box's sound cards) |
| `io.audio_out` | OnAir | `role` (`program`, `monitor` or `virtual`), `device` (a card like `hw:1,0`, `default` or `off`) |
| `io.audio_in` | OnAir | `device`, `follow` (`always`, `off` or `input:N`), `gain_db` (adds the input, or changes it) |
| `io.audio_remove` | OnAir | `device` |
| `io.network` | Read | none (found sources, the camera list and NDI status; passwords never) |
| `io.discover` | Change | none |
| `io.netcam_add` | Change | `name`, `url`, `onvif`, `user`, `ptz`, `ptz_host`, `ptz_port` |
| `io.netcam_remove` | Remove | `id` |
| `io.ptz` | OnAir | `camera`, `pan`, `tilt`, `zoom` (each -1 to 1), `ms` |
| `io.ptz_preset` | OnAir | `camera`, `preset` (1 to 100), `save` |
| `io.ptz_home` | OnAir | `camera` |
