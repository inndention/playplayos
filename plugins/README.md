# Plugins

Hardware whose SDK is proprietary (DeckLink, NDI, DekTec, AJA) is supported
through plugins that the engine loads at run time through the C interface in
`include/playplay/plugin_abi.h`.

- Never commit vendor headers, libraries or installers to this repository.
- A plugin finds the vendor runtime installed on the system (for example
  Blackmagic Desktop Video's `.deb`), which the user installs and whose terms
  the user accepts.
- `null_output/` is the template: an output that accepts frames and discards
  them. CI loads it to check the interface.

Read `docs/licensing.md` before writing a plugin that links a proprietary SDK:
whether such a plugin may load into the GPL engine process, or must run in a
process of its own, is not settled yet.
