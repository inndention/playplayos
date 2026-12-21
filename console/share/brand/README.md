# PlayPlay OS Titanium artwork

The look supplied for PlayPlay OS: accent orange `#FF7300` on the near-black
background `#090B0E`. These are pictures only; the console draws everything
else itself.

| File | Size | Where it shows |
| --- | --- | --- |
| `logo.png` | 1380 × 200 | Taskbar start button, top of the launcher, the browser remote desktop's bar |
| `desktop.png` | 1672 × 941 | Desktop wallpaper, scaled to fill the area above the taskbar |
| `login.png` | 1920 × 1080 | Boot splash (copied into the Plymouth theme) and the browser sign-in page |
| `icon-monitor.png` | 256 × 256 | Multiviewer |
| `icon-edit.png` | 256 × 256 | Star Edit |
| `icon-automation.png` | 256 × 256 | Automations |
| `icon-encode.png` | 256 × 256 | Inputs and outputs |
| `icon-audio.png` | 256 × 256 | Kept for the audio mixer window, which is not built yet |

Apps without an icon here keep their coloured letter square.

Installed to `/usr/share/playplay/console/brand`. The console looks for the
folder in `$PLAYPLAY_BRAND_DIR` first (`none` turns the artwork off), then the
installed folder, then this source folder, so builds and tests use it too.
Without it the console falls back to its plain drawn look.

Not in the pack yet: `Boot.png` (the boot screen uses `login.png` until it
comes), the SVG versions and the OS icon. After changing `login.png`, run
`python3 tools/make_boot_theme.py` to refresh the boot splash.
