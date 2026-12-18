# Casting program to screens on the network

The console can send program to smart TVs and Chromecasts on the same network,
for a lobby screen, a green room or a quick look from across the building. It
is a convenience output, not an air chain: it runs a few seconds behind and
uses the network the screen is on.

## Finding screens

Every 30 seconds, and whenever the operator presses **Search again**, the
console asks the network who can play video:

- **Smart TVs (DLNA / UPnP media renderers).** An SSDP search for
  `MediaRenderer:1`, then each answer's device description gives the name,
  model and the AVTransport control address.
- **Chromecasts and Google TV.** An mDNS question for `_googlecast._tcp.local`;
  the answer gives the name (`fn`), model (`md`), id, address and port.

A screen that misses three searches in a row drops off the list, unless it is
being cast to.

## Sending program

Program is encoded only while somebody watches: the switcher's program
picture is copied (never held, so the engine's own frames stay free) and
encoded to H.264 Main profile with a key picture every 2 seconds, at
4 Mb/s by default (`--cast-kbps`). The stream server on port 8090
(`--cast-port`, or `off`) offers it two ways:

| Address | For |
|---|---|
| `/program.ts` | An endless MPEG transport stream. DLNA TVs play this. |
| `/program.m3u8` | HLS with 2-second segments. Chromecasts play this. |

When the operator presses **Cast**, the console waits for the first whole
segment, then:

- tells a smart TV to play `/program.ts` (UPnP AVTransport: Stop,
  SetAVTransportURI, Play), or
- opens a Cast session to a Chromecast (TLS on port 8009), starts Google's
  Default Media Receiver and loads `/program.m3u8` as a live stream.

**Stop** stops the screen. A Chromecast that someone stops from its own remote
shows as "stopped on the screen". The screen is told the console's address on
the network that reaches it; `--cast-host` sets it by hand.

The web control page has the same list and buttons, and `/api/state` reports
the screens.

## What it needs

- The H.264 encoder (x262 in H.264 mode, built with `PLAYPLAY_X262_PREFIX`).
  Without it the Cast window says casting is off.
- OpenSSL for Chromecasts. Without it, smart TVs still work.
- The console and the screens on the same network segment. A VM behind NAT
  cannot see the TVs; it needs a bridged network.

## Safety

The stream server listens on every address, so anyone on the network can watch
program while it is being encoded. It serves nothing else, accepts no
commands and only encodes while a screen is cast to or the stream was fetched
in the last 20 seconds. Casting never touches the air chain: a screen that
stalls or leaves only stops its own copy.
