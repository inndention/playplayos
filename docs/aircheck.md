<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# Aircheck

The aircheck is a rolling recording of everything that went to air. It
answers "what did we actually air at 6:42 last night?" for a complaint, a
sponsor or the program log, without anyone having pressed record.

## How it records

The console's program goes through the same H.264 encoder the network
outputs use (one encoder, shared), and the aircheck writes it as MPEG-TS in
pieces of about a minute:

    /var/lib/playplay/aircheck/aircheck-20261216T064200Z.ts

Each piece starts at a key picture with its PAT and PMT in front, so any
piece plays on its own in VLC, ffplay or TSDuck. Names are in UTC so a
daylight-saving change never makes two pieces with one name.

The folder sits in the console's state folder, not the media library, so
library sync and the mesh never copy it. The recorder runs at the Work
tier, below the air path, and has about 30 seconds of slack before it would
drop pictures.

## What it keeps

| Setting | Default | |
|---|---|---|
| `keep_h` | 24 | hours kept (1 to 2160, 90 days) |
| `max_gb` | 50 | the most disk the folder may use |
| `min_free_gb` | 2 | disk the aircheck always leaves free for everything else |
| `kbps` | 4000 | H.264 rate when no network output has set one |

Every 30 seconds it deletes pieces older than `keep_h`, then the oldest
pieces while the folder is over `max_gb` or the disk is short of
`min_free_gb`. It never deletes the piece it is writing, and it only ever
deletes its own pieces: regular files named exactly
`aircheck-YYYYMMDDTHHMMSSZ.ts` in its own folder. Anything else there, or a
link with that name, is left alone. When it has to delete early for size or
space, a warning goes up in the tray once.

If the disk refuses a write, an error alert goes up, System health shows
"failed" with the reason, and it starts a new piece at the next key
picture once it can write again.

## Saving a clip

`aircheck.save` joins the pieces that cover a stretch of time into one file
in Recordings, in the background; an alert says when it is ready:

    pp aircheck.save minutes=15
    pp aircheck.save from="2026-12-15 18:30" to="2026-12-15 19:00"
    pp aircheck.save from=18:30 to=19:00

A clock time alone means the last time the clock read it. A clip is 12
hours at most. Clips are made of whole pieces, so one can start and end up
to a piece (a minute) wide of the times asked for. Nothing in the aircheck
folder changes when a clip is saved.

## Actions

| Action | Risk | |
|---|---|---|
| `aircheck.status` | Read | recording or not, the stretch it holds, disk used and free, settings |
| `aircheck.save` | Change | a clip into Recordings |
| `aircheck.set` | Remove | on/off, `keep_h`, `max_gb`, `min_free_gb`, `kbps`; saved in console.conf |

`aircheck.set` counts as removing because keeping less deletes older
recordings, so the assistant needs the remove permission and unattended
automations can't run it.

## What it doesn't cover

- While the standby engine has the outputs (the console stopped), the
  console isn't recording, so the aircheck has a gap for that time.
- It records program video only for now, because the shared encoder
  doesn't carry audio yet.
- It is not an archive. To keep something, save a clip.
