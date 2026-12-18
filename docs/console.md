# The operator console

`playplay-console` runs the switcher on the house clock and draws the
operator desktop straight onto the machine's screen (DRM/KMS). There is no
window system underneath: the desktop, its windows and the pointer are drawn
by the console itself each frame.

## The desktop

- **Taskbar** along the bottom: the PLAY PLAY button opens the launcher, then
  one button per open window (click to bring it up, click again to minimise),
  then program and preview tally, lower third and crawl lights, the self-test
  light and the clock.
- **Launcher**: a small menu above the PLAY PLAY button. Type to search, use
  the arrow keys and Enter, or click. F1 or the Windows key opens and closes
  it, and Esc closes it.
- **Look**: the Titanium artwork, orange `#FF7300` on `#090B0E`: the logo on
  the start button and launcher, the desktop picture as wallpaper, and icons
  for the Multiviewer, Star Edit, Automations and Inputs and outputs. See
  [the artwork notes](../console/share/brand/README.md).
- **Windows**: each tool has one window that can be moved by its title bar,
  resized from its bottom-right corner, minimised, maximised (or double-click
  the title bar) and closed. Alt+F4 closes the window in front.

The tools:

| Tool | What it does |
| --- | --- |
| Inputs and outputs | Plug-and-play cameras, control surfaces and bindings, UDP and file outputs (see [inputs and outputs](io.md)) |
| On Air | The channel: what is on air, Take / Skip / Hold, the rundown, the library and the as-run log (see [On Air](onair.md)) |
| Multiviewer | Preview, program and every source |
| Switcher | Preview and program rows, CUT / AUTO / WIPE, lower third and crawl |
| Graphics | Edit the lower third and crawl text, show or hide them |
| CG editor | Make animated graphics (lower thirds, bugs, banners, clocks) and take them to air on the CG channel (see [CG editor](cg.md)) |
| Browser inputs | Change the page the browser source shows, reload it, put it on preview |
| Web page | Look at any web page; "Use as browser input" sends it to the browser source |
| System health | Self-test, timing, late frames, load, memory, kernel |
| Cast to screens | Smart TVs and Chromecasts on the network; Cast or Stop each one (see [casting](casting.md)) |
| Week grid | The hourly grid: paint recipes onto hours of the week (see [scheduling](scheduling.md)) |
| Hour log | What the picked hour will play, with time left and warnings |
| Recipes | Edit the hour recipes: turns and parts |
| Star Edit | Cut video: media list, preview, timeline, titles, a model to ask, and Render / Render for air (see [Star Edit](star-edit.md) and [rendering](render.md)) |
| Spot Lab | Make an ad, promo or PSA from a short brief (see [the spot generator](spot-generator.md)) |
| Files | Files on this box and on the mesh: sort, filter, copy, send to a node, ingest into the schedule (see [Files](files.md)) |
| Assistant | Ask in plain words; what it does comes back as live cards with buttons (schedule, week, preview, graphic, transfers, render). The same chat runs in a terminal with `pp` (see [pp](cli.md)) |

The console starts with the multiviewer, switcher and graphics open.

The same desktop can be used from a browser on the station's network, with a
password: see [remote desktop](remote-desktop.md).

## Right-click menus

The right mouse button opens a menu for whatever is under the pointer. It
works with a mouse on the box, in the browser remote desktop and in the
PlayPlay windows on the Plasma desktop.

- **A file in Files:** open, open in Star Edit, make captions with Whisper,
  render with a preset, add to the library as a program, promo or ad, send to
  another PlayPlay box, or move to the trash. Files never get deleted outright.
- **A clip on the Star Edit timeline:** split at the playhead, fade in or out,
  dissolve, add a marker, delete, or delete and close the gap. Ctrl+Z undoes it.
- **A clip in the Star Edit media bin:** add it to the timeline at the playhead.
- **A source in the Switcher:** put it on preview, or take it to air as a cut.
- **A window or its taskbar button:** minimize or close.
- **The empty desktop:** open any tool, the Plasma desktop or Settings.

Up and Down move through the menu, Enter picks, and Esc or a click outside
closes it.

## Keys

When no text box has the keyboard: 1-6 preview a source, Space or Enter cuts,
A dissolves, W wipes, L toggles the lower third and C toggles the crawl. In a
text box, Enter sends it, Tab moves between the lower-third boxes, Ctrl+U
clears it and Esc leaves it. While Star Edit is the window in front, its own
editing keys apply instead (see [Star Edit](star-edit.md)).

## Pictures without a screen

`playplay-console --snapshot out.png` draws the desktop to a PNG, for checks
and documentation. `--open`, `--close`, `--launcher`, `--search`, `--click`
and `--pointer` set the scene; `--multiviewer-only` draws the bare
multiviewer. `--demo-screens` adds two made-up screens so the Cast window has
rows to show.
