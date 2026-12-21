# Remote desktop in a browser

The console can show its own desktop in a web browser on another computer on
the station's network, and take that browser's mouse and keyboard. Nothing has
to be installed on the other computer.

## Turning it on

Open **Settings** from the launcher (SYSTEM) and look under **REMOTE DESKTOP**.

1. Type a password of 10 to 128 characters and press **Set password** (or
   Enter). Only a salted, slow hash of it is kept, in `remote-password` in the
   state folder (mode 600).
2. Turn **Remote desktop** on.
3. The line underneath shows the address to open, for example
   `http://192.0.2.10:8091/`.

**Clear password** turns sign-in off, which stops the remote desktop until a
new password is set. **-** and **+** set how many pictures a second it sends
(1 to 30, 15 by default).

The switch, the password and the picture rate live only in the Settings
window. None of them is an action, so the API, `pp`, MCP, automations and the
assistant can neither read nor change them.

## What a viewer can do

A signed-in browser has **full control of the console**, the same as the
operator sitting at it. That includes the switcher, so a click there changes
what is on air. Give the password only to people who may run the station.

- Up to 4 browsers can watch at once.
- The pointer, the left mouse button and the keyboard are passed through.
  The wheel and the right button are not passed through yet.
- **Full screen** fills the browser's screen; **Sign out** ends the session.

## Who can connect

- **This network only.** Requests from outside the private ranges (10/8,
  172.16/12, 192.168/16, 169.254/16 and the box itself) are turned away.
- **Port 8091** on every address by default (`remote_listen` in
  `console.conf`). The cast stream server already uses 8090.
- **Password, then a session.** A good sign-in gives the browser a session
  cookie (HttpOnly, SameSite=Strict) that lasts 12 hours. At most 8 sessions
  are kept; the oldest goes first.
- **Changing or clearing the password signs everyone out.** Open pictures
  close within a couple of seconds with "You were signed out".
- **Wrong passwords.** Five wrong tries from one address lock that address
  out for 5 minutes, and the console raises an alert in the tray. Every good
  sign-in is listed in the tray alerts too.
- **Other pages can't drive it.** The picture connection is refused unless it
  comes from the remote desktop's own page, and sign-in needs a header that
  only that page sends.

## How it works

The console draws its desktop once a frame as usual. When a browser is
watching it also hands the newest picture to the remote server, which encodes
it as JPEG (through libavcodec when it is there, otherwise uncompressed BMP at
half size) on its own thread and sends it over a WebSocket. Pictures a browser
is too slow to take are skipped, never queued, so the remote view never slows
the program output.

The connection is plain `http` on the local network: the box has no
certificate to offer. Sending H.264 to the browser instead of JPEG needs
WebCodecs, which browsers only allow over `https`; that comes with
certificates later.

## For people building it

- Server: `console/src/remote.cpp`, page: `console/src/remote_page.cpp`.
- Test: `tests/test_remote.cpp` signs in, checks the cookie, origin, picture,
  input and lockout rules on a loopback port.
