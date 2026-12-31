# Star Edit

Star Edit is PlayPlay OS's non-linear editor: a timeline for cutting news,
promos and spots, with titles and lower thirds drawn by the editor itself and
a model harness to ask for ideas, scripts and cut suggestions. It is a clean
rebuild of the Windows Star Edit design, not a port of its code.

It is in two parts:

- `edit/`: the library. Projects, every timeline edit, undo and redo, the
  `.starproj` file, a small JSON reader and writer, ZIP files, an HTTP/HTTPS
  client and the model harness. No screen and no media decoding needed.
- The **Star Edit** window on the operator desktop, and the
  `playplay-staredit` command for the shell and scripts.

## The project

A project has a picture format, a media list, six tracks, markers and an in
and out point. Times are whole microseconds; the format's frame rate (for
example 30000/1001) turns them into frames and timecode.

| Track | Takes |
| --- | --- |
| V1, V2 | video and pictures (V2 is over V1) |
| CG | titles, lower thirds, colour cards and captions, over the video |
| Voice, Music, FX | sound |

Each clip has its place on the timeline, the part of its source it shows,
speed, fades, opacity and volume keyframes, and how it comes in over the clip
before it (cut, dissolve, dip, wipe or a stinger). A clip never overlaps
another on the same track: an edit that would is refused and nothing changes.

## Edits

| Edit | What it does |
| --- | --- |
| Add (overwrite or insert) | Puts media or a card on a track; insert pushes later clips along |
| Move | To another time or track |
| Trim start / end | Moves one edge; ripple closes or opens the gap after it |
| Roll | Moves the cut between two clips, one grows as the other shrinks |
| Slip | Shows an earlier or later part of the source in the same place |
| Split | Cuts one clip in two at the playhead |
| Cut all | Cuts every unlocked track at the playhead |
| Delete / ripple delete | Takes a clip out, leaving a gap or closing it |
| Speed | 25% to 400% |
| Transitions, fades, keyframes | Dissolve, dip, wipe, stinger; fade in and out; opacity and volume |
| Markers, in and out | Mark places to come back to and the part to export |
| Undo / redo | Every edit is one step, up to 1000 back |

Locked tracks refuse every edit. Snapping pulls a moved clip to the nearest
clip edge, marker or the playhead.

## The window

Open it from the launcher (MAKE, Star Edit) or with
`playplay-console --open edit --edit news.starproj`.

- **Media**: type a path and press Add / open. A `.starproj` (or a bare
  `project.json`) opens as the project; anything else is added to the media
  list. To timeline puts the picked media at the playhead (Enter does too).
- **Preview**: what the viewer sees at the playhead. Titles, lower thirds,
  colour cards and captions are drawn; video and pictures show their name and
  source timecode until the media reader is in (see below).
- **Clip**: the picked clip's times and speed, with buttons for its
  transition, speed and fades.
- **Ask the model**: type a question and press Ask. The project and the
  playhead go with it. The answer shows under the box when it comes; the
  desktop keeps running while it waits. Nothing is sent until Ask is pressed.
- **Timeline**: click the ruler or a track to move the playhead, click a clip
  to pick it, drag it to move it (up or down to change track), M and L on a
  track mute or lock it.

Keys while Star Edit is in front:

| Key | Does |
| --- | --- |
| Space | Play or stop |
| J / K / L | Back (faster each press) / stop / forward (faster each press) |
| Left / Right | One frame (Shift: one second) |
| Up / Down | Previous / next cut |
| Home / End | Start / end |
| S | Split the picked clip (or the clip on the picked track) at the playhead |
| C | Cut all tracks at the playhead |
| Q / W | Trim the picked clip's start / end to the playhead (ripple) |
| , / . | Nudge the picked clip a frame (Shift: ten) |
| Delete | Delete the picked clip (Shift+Delete or Backspace: ripple delete) |
| T / Shift+T | Title / lower third at the playhead |
| M | Marker at the playhead (again to remove it) |
| I / O | In / out |
| N | Snapping on or off |
| = / - | Zoom in / out |
| Ctrl+Z, Ctrl+Y (or Ctrl+Shift+Z), Ctrl+S | Undo, redo, save |

A project with no file yet saves to `~/StarEdit/<title>.starproj`.

## Captions

Pick a clip in the media bin and press **Captions** (or right-click it and
pick **Make captions (Whisper)**). Whisper, built into the disk's FFmpeg,
listens on the box, writes a .srt to the Renders folder, and the captions go
onto a **Captions** track, lined up with where that clip sits on the
timeline (from the playhead when it isn't on the timeline yet). Each one is a
caption card, drawn in the preview and burned in when the timeline renders.
Adding them is one undo step.

It needs a Whisper model: Settings, Speech and rendering, downloads one
(`models.get` does the same). `edit.captions` makes captions for a clip and
`edit.import_captions` puts any .srt on the Captions track.

## Studio clips

Clips rendered by PlayPlay Studio (`anim/studio.py render --edit`, see
[animation](animation.md#studio-projects-animstudiopy)) remember the studio
file, shot and version they came from, in the clip's `scene` key. Pick one
and the Clip panel shows its shot and version and a row of scene buttons:
Day, Night, Warmer, Cooler, Punchy, Push in, Pull out, Sparks, Rain, Clear
FX, Undo and Redo. A press saves the project, changes the shot in the studio
file (a new version in its history), re-renders that shot on its own thread
and opens the project again: every clip of that shot shows the new picture
with its trims kept, and a marker notes the re-render. Undo and Redo step the
studio's history and re-render whatever changed (unchanged shots come from
the render cache).

The same from the shell:

```sh
playplay-staredit scene cut.starproj 4                    # its shot, version and the changes on offer
playplay-staredit scene cut.starproj 4 regrade warmer
playplay-staredit scene cut.starproj 4 undo
```

The engine is found in `$PLAYPLAY_ANIM` (default
`/usr/share/playplay/anim`) and run with `$PLAYPLAY_PYTHON` (default
`python3`, which needs moderngl and numpy).

## Scene looks, sound and review notes

The scene renderer ([scene](scene.md)) works on any clip in the bin, through
actions that `pp`, the HTTP API and the Assistant call:

- `scene.look`: a mood grade (twelve moods), the automatic grade, or a flat
  sprite, NES or clean look; `scene.audio`: width, a room's reverb at a
  distance, a Haas delay, a phaser; `scene.render`: a scene shot list to a
  file. Each writes a new file to the Renders folder on its own thread (the
  clip is never changed) and the tray says when it is done (`scene.jobs`).
- `review.open` starts the review timeline on the Renders folder: scrub a
  render frame by frame and pin notes on timing, content, context, look or
  sound to exact frames. `review.import` puts a render's open notes on the
  timeline as markers (`[note timing] cut two frames earlier`), at the
  offset where the render starts; `edit.status` lists the markers.

```
pp scene look media=interview mood=awe
pp scene audio media=interview room=hall distance=6 widen=1.3
pp review open
pp review import notes="~/Media/Renders/News open.mp4" offset_us=12000000
```

## The .starproj file

A ZIP holding `project.json` (and room for a poster picture and media later).
`project.json` has `app: "playplay-star-edit"`, `version: 1`, the title, the
`video` format (`width`, `height`, `fps` as "30000/1001", `sampleRate`), the
`media` list, `tracks` with their `clips`, `markers`, `in`, `out` and
`nextId`. Keys this version doesn't know are kept and written back as they
were, so a newer Star Edit's project survives a round trip. A project with a
higher version, a clip whose media isn't listed, overlapping clips or repeated
clip ids is refused with the reason. Saving writes a new file next to the old
one and swaps it in, so a failed save never leaves half a project.

## The model harness

Three routes, each a ladder of steps tried in order until one answers:

| Route | For | Steps |
| --- | --- | --- |
| haiku | quick jobs: cleanup, tags, descriptions | OpenRouter, the Anthropic API, the Gemini command, a local model |
| sonnet | the Ask box, scripts, storyboards, pictures | the same, with the larger models |
| plan | planning | the sonnet ladder, unless the keys file names another |

A step is skipped when it has no key (and the Gemini step when the question
has pictures). Any failure hands over to the next step: no credit (402), too
many requests (429), a bad or missing key (401, 403), a server error (5xx), a
timeout or an empty answer. Every step that was tried is written to the log,
with keys scrubbed out; errors shown on screen are scrubbed the same way.

Newer Anthropic models get adaptive thinking with an effort level; older ones
get a thinking budget. No request carries a temperature.

### Keys

Keys come from the environment first (`OPENROUTER_API_KEY`,
`ANTHROPIC_API_KEY`, `GEMINI_API_KEY`), then from the keys file,
`~/.config/playplay/ai-keys`. The keys file is ignored unless only its owner
can read it. Set a key without it showing on the screen or in the shell
history:

```sh
playplay-staredit set-key openrouter     # paste the key, then Enter
playplay-staredit models                 # which steps are ready
```

The keys file can also change a route, one `ROUTE_<name>=` line each, for
example `ROUTE_plan=anthropic:<model>,openrouter:<model>,local:qwen3:8b`.
`PP_OPENROUTER_BASE`, `PP_ANTHROPIC_BASE`, `PP_LOCAL_AI_BASE` and
`PP_GEMINI_CLI` point the steps somewhere else (the local step expects an
OpenAI-style server such as Ollama on `127.0.0.1:11434`).

HTTPS always checks the server's certificate. The self-test never makes a
paid call: the harness tests run against a stand-in network.

## playplay-staredit

```sh
playplay-staredit new news.starproj --title "Evening news" --format 1080p29.97
playplay-staredit add-media news.starproj /media/open.mp4 --seconds 20   # prints m1
playplay-staredit place news.starproj m1 V1 0
playplay-staredit card news.starproj lower-third 3 5 "Jane Doe" "Reporter"
playplay-staredit split news.starproj 1 8
playplay-staredit marker news.starproj 12 "tighten here"
playplay-staredit info news.starproj
playplay-staredit ask news.starproj "Suggest a 30 second cut-down"
```

`move`, `delete [--ripple]` and `razor` work the same way. Each command saves
the project. `scene` changes a Studio clip (see "Studio clips").

## Not yet built

These are the next Star Edit steps, in order:

1. **Media reader and real lengths**: decoding video, sound and pictures for
   the preview and for true clip lengths (libavformat, added to the build and
   the disk). Until then, media comes in at ten seconds and can be trimmed.
2. **Render and export**: built: the timeline renders through ffmpeg with
   presets for the web, proxies, ProRes and MPEG-2 for air, in a render queue
   (see [rendering](render.md)). Next: MPEG-2 through the patched x262 and
   the transport stream muxer PlayPlay OS already has.
3. **Captions**: built. See "Captions" above.
4. **Voices** for script-to-voice: the local Kokoro voice is built (Spot Lab
   speaks with it); OpenAI-style and ElevenLabs voices are next.
5. **Beat, scene and silence detection**, and script to timeline.
6. **Picture generation** through ComfyUI workflows on a render machine.
7. **The command registry**: partly built. Opening, placing media and cards,
   in and out, the edit buttons and rendering are actions (`edit.*`,
   `render.*`) for `pp`, the HTTP API and the Assistant. Next: every trim,
   move and key.
8. **Opening Windows Star Edit projects** (the same ZIP and `project.json`
   idea, mapped key by key).
