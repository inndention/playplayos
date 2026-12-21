# The media cache

Every file the schedule airs in the next 24 hours should be on the box's own
disk before its air time, so a slow share or a mesh node going away doesn't
take the station off the air. The media cache sees to that.

## What it does

Once a minute, and whenever the schedule changes, the console plans the
schedule two weeks out from this Monday (the same picks the grid shows) and
hands the cache every asset that airs in the next 24 hours, soonest first.
For each one:

| Where the master file is | What happens |
|---|---|
| a local disk | it plays where it is |
| a network share (NFS, SMB, a FUSE mount) or a folder in `copy_from` | it's copied into the cache |
| another mesh node, `mesh://NODE/path` | it's pulled from that node with the mesh token |
| nowhere the library knows | it's listed as having no file |

Copies go through a `.part` file and only take their real name once they are
whole, so a half copy never plays. A copy whose master changes (size or
time) is copied again, and the old copy keeps playing until the new one is
whole. The copier runs at background priority on the shared CPUs and can be
held to a speed cap.

When the cache is over its size limit or the disk is short of room, it
removes its own copies that nothing in the next 24 hours needs, the least
recently aired first. It only ever removes copies listed in its own
manifest: never a master file, and never anything else in the folder.

## Alerts

A file that airs within 30 minutes and isn't ready (still copying, waiting,
failed, or its master isn't where the library says) raises an alert in the
tray, once per file and kind of problem. Assets the library names no file
for are listed but not alerted, since nothing plays them from a file.

## Where things are

- The cache folder: `<state folder>/media-cache` (`/var/lib/playplay/media-cache`
  on a station); `DesktopConfig::media_cache` changes it, `off` turns it off.
  Without a state folder (tests, snapshots) there is no cache.
- The library's file for each asset: a `file` line after its `asset` line in
  the schedule file (see `sched.hpp`). Ingest in the Files window records it.
- System health shows the summary ("12 ready, 2 copying, 1 missing").
- `cache.status` (or `pp cache status`) lists every file with its state.

The demo schedule (no schedule file) never airs, so the cache leaves it alone.
