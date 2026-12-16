<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# The Plasma desktop, apps and Windows files

A PlayPlay box is a broadcast machine first. The operator console owns the
screen from boot and never stops: program, the outputs, the standby engine
and the aircheck keep running whatever the desktop does. Beside it, the
image carries a full KDE Plasma desktop for the work around air: GIMP, VLC,
the Dolphin file manager with Windows drives and shares, network settings
and a terminal.

## Opening and leaving the desktop

| From | Do this |
|---|---|
| The console | **Plasma desktop** at the bottom of the PLAY PLAY launcher, or the `screen.desktop` action |
| Plasma | **Ctrl+Alt+F1** goes back to the console and leaves Plasma open |
| Plasma | **Sign out** closes Plasma and goes back to the console |

How it works (`console/include/playplay/console/handover.hpp`):

1. The console stops being the screen's DRM master and closes its keyboard
   and mouse. A screen has one master, so Plasma can't start until then.
2. It touches `/run/playplay-air/desktop-open`. `playplay-desktop.path`
   (root) sees that and runs `desktop-show`, which starts
   `playplay-desktop.service` and switches to the second terminal.
3. The service starts a logind session for the user `studio` on tty2 and
   runs `startplasma-wayland`. KWin takes the screen through logind.
4. Whenever tty1 is the active terminal again, the console takes the screen
   back, sets its own mode and reopens its keyboard and mouse. If Plasma
   hasn't let go yet, it tries again four times a second.
5. If the desktop doesn't show within 25 seconds, the console takes the
   screen back and raises an alert.

The console runs unprivileged and reads nothing back from the desktop side;
the root helper reads nothing from the request file.

Plasma runs on the shared CPUs (`user.slice`, `system.slice`), never on the
air CPUs that `playplay-tune` sets aside. The user `studio` has no password,
since the console is the sign-in, so the lock screen, user switching and
new sessions are turned off (`/etc/xdg/kdeglobals`). `studio` can read the
media folder (`~/Media`) through the `playplay` group.

There is no login manager: nothing but the console decides when the desktop
appears.

## PlayPlay and PlayPlay Edit in Plasma

Plasma's app menu (under Multimedia, or by typing the name) has
**PlayPlay** and **PlayPlay Edit**. Each opens the console in a window:
PlayPlay shows the whole console, PlayPlay Edit brings Star Edit to the
front. Both can be open at once, resized, maximized and put on any screen
Plasma has.

The console doesn't move into the window. It keeps running as before, with
program, the outputs and the recording, and the window only shows its
screen and passes the mouse and keys back (`playplay-view`, see
`console/include/playplay/console/view_proto.hpp`). Closing the window
changes nothing on the console. If the console restarts, the window keeps
its last picture and picks up again when the console is back.

How it works: the console listens on `/run/playplay-air/view.sock`, which
only the `playplay` group (the console and the desktop user `studio`) can
open; nothing goes over the network. Each window gets a block of shared
memory with room for two pictures, which goes straight to KWin as the
window's buffers, so the picture is never copied on the desktop side. The
console fills a buffer only after KWin has finished with it, at up to 30
pictures a second, and a window that isn't drawing (minimized, or on a
screen nobody sees) costs the console nothing. Up to four windows at once.

## Apps

GIMP, VLC, Dolphin, Konsole, KWrite, Ark (archives) and Gwenview. They come
from Debian trixie and are updated with the image.

## Windows drives

NTFS (the kernel's ntfs3 driver, with `ntfs-3g` tools), exFAT and FAT.
Plug a drive in and open it from Dolphin's sidebar; udisks2 mounts it for
the desktop user.

## Windows shares: opening them

Dolphin opens `smb://server/share` and browses the Windows network
(`kio-extras`). `mount.cifs` (`cifs-utils`) and `smbclient` are there for
scripts.

## Windows shares: sharing this box

Off by default. In the console's **Settings** window, under **Windows file
sharing**, set a password (10 to 64 characters) and turn **Share the media
folder** on. Windows computers on the network then open:

| Share | What | Access |
|---|---|---|
| `\\playplay\Media` | the media library (`/var/lib/playplay/Media`) | read and write |
| `\\playplay\Aircheck` | the rolling recording of program | read only |

They sign in as `studio` with that password. Windows 10 and newer find it
by name as `\\playplay.local` (mDNS), and so do Macs and Linux. The image
has no Windows network-discovery service yet, so the box doesn't list itself in
Windows' Network view; type the address instead. SMB 2.1 or newer only, no guest
access, and encryption when the other side offers it.

The console can't run Samba itself. It writes `want` (`on` or `off`) and a
new password to `/var/lib/playplay/share`. `playplay-share.path` (root)
then runs `share-apply`, which sets the password in Samba, deletes the
file, and starts or stops `smbd` and `avahi-daemon`. The status it
writes to `/run/playplay-share/state` shows in Settings. Turning sharing on
is a Settings-window choice only; no action or API call can do it.

## Networking

NetworkManager runs every network: wired, Wi-Fi (Intel, Realtek, Atheros
and Broadcom firmware), OpenVPN and WireGuard. Use Plasma's network icon or
`nmcli`. Saved connections live on the data partition
(`/var/lib/NetworkManager/system-connections`), because the system slots
are read-only, and names are looked up through systemd-resolved. `ping`,
`traceroute`, `dig`, `curl`, `ssh`, `rsync` and `nft` are installed. No
firewall rules are set by default, because a rule that blocks NDI, the mesh
or casting would take a source off air.

## Size

The desktop and apps add about 3 GB, so each system slot is 8 GB (it was
4 GB). The data partition still grows over the rest of the disk.
