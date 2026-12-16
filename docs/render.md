# Rendering

The console renders two kinds of job, one at a time, on a thread of its own
so nothing on air waits for it:

- **A Star Edit timeline**: every track, laid over black from V1 up, with
  speed changes, opacity, fades, dissolves and dips, title cards and lower
  thirds, and the sound of every clip mixed with its volume keys and fades.
  When an in and an out are marked, only that part is rendered.
- **One file**: converted with a preset (for air, a proxy, a master), and
  optionally run through a **VapourSynth** script first.

The work is done by `ffmpeg` (and `vspipe` for VapourSynth). They are found
on the PATH when a job starts, so the console builds and runs without them;
a job without them fails and says which one is missing. The PlayPlay OS disk
ships `ffmpeg`. VapourSynth is optional: install it (and a source plugin,
`bestsource`, `lsmash` or `ffms2`) to use scripts.

## Presets

| Name | Makes |
| --- | --- |
| `h264` | H.264 MP4 (CRF 20, AAC 192k), for the web and phones |
| `h264-proxy` | H.264 MP4 at 540 lines, small and quick |
| `mpeg2-air` | MPEG-2 transport stream for air: interlaced coding, 15 Mb/s, AC-3 384k |
| `prores` | ProRes 422 HQ with 24-bit PCM, for finishing elsewhere |
| `wav` | The sound alone, 24-bit WAV |

`render.presets` lists them with what each holds.

## Where the files go

Renders go to the media folder's `Renders` folder (the console setting
`render_folder` moves it). A render writes to a hidden `.rendering-...` file
and takes its real name only when ffmpeg finishes well, so a half-made file
never looks finished. It never takes the name of a file that is already
there: a second "News open" becomes "News open (2)". A failed or stopped
render's hidden file is removed; nothing else is ever deleted.

Each job's ffmpeg messages go to a log in the state folder's `render-logs`.
A failed job's note is the last line of its log.

## Doing it

- **Star Edit**: the **Render** button renders the timeline as `h264`;
  **Render for air** as `mpeg2-air`. The status line shows the newest job.
- **The Assistant and `pp`**: ask for it in plain words, or call the actions.
  The chat shows a live **Render jobs** card with progress and a **Stop
  render** button.

```
pp edit card text="Evening News" sub="Tonight at six" style=title at_us=0 length_us=5000000
pp render timeline preset=mpeg2-air name="Evening promo"
pp render file path=/home/op/Media/interview.mxf preset=h264-proxy
pp render file path=/home/op/Media/old-sd.mpg preset=prores script=upscale-1080
pp render jobs
pp render cancel id=3
```

| Action | Does |
| --- | --- |
| `render.presets` | The presets |
| `render.timeline` | Queue Star Edit's timeline as it is now (`preset`, `name`) |
| `render.file` | Queue one file (`path`, `preset`, `script`) |
| `render.jobs` | Queued, running and finished jobs with progress |
| `render.cancel` | Stop a queued or running job |
| `render.clear` | Take finished jobs off the list (their files stay) |
| `render.scripts` | The VapourSynth scripts there are, and whether VapourSynth is installed |

When a render ends the console raises an alert in the tray and the events
`render.done` or `render.failed`, which automations can act on (for example,
`on render.done` ingest the file or send it to a node).

Building a timeline for a render needs no mouse: `edit.open` adds a file,
`edit.place` puts a piece of media on a track at a time, `edit.card` adds a
title or lower third, `edit.in_out` marks the part to render.

## VapourSynth scripts

A script gets the file as the variable `src` (`vspipe -a src=FILE`). The
picture comes from the script; the sound comes from the file as it is. The
console uses scripts only from its own folders, **by name**, never a path in
an action call: scripts are Python, so an assistant or an API caller can't
run code it wrote. The folders, first match wins:

1. the state folder's `vapoursynth` folder,
2. `~/PlayPlay/VapourSynth`,
3. the scripts PlayPlay OS ships (`/usr/share/playplay/vapoursynth`).

Shipped scripts:

| Name | Does |
| --- | --- |
| `upscale-1080` | SD or 720p to 1920x1080 with Spline36, keeping the shape (pillarboxed) |
| `deinterlace-bob` | Interlaced to progressive at double rate, with no extra plugins |
| `template` | The file as it is: copy it to start your own |

## What renders differently from the timeline

The render says so in the job's warnings:

- Opacity that changes during a clip renders at its middle value.
- Wipes and stingers render as cuts for now.
- Title cards are drawn by the console with the system font; a card the
  console can't draw is left out.

## Next

- MPEG-2 for air through the patched x262 (captions and AFD carried), and
  the ATSC transport stream muxer, in place of ffmpeg's encoder.
- Renders on another node of the mesh.
- GPU encoders (VA-API, NVENC) where the box has them.
