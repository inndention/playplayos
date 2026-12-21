# The PlayPlay OS image

Built with [mkosi](https://github.com/systemd/mkosi) v25 from Debian 13
(trixie).

```sh
cd image
sudo mkosi -f build                       # station image
sudo mkosi -f --profile pilot-vm build    # VM pilot: console autologin, SSH
```

| Piece | Where |
|---|---|
| Packages, kernel command line, build of the engine | `mkosi.conf`, `mkosi.build.chroot` |
| Disk layout: ESP, system slot A, empty slot B (8 GB each) | `mkosi.repart/` |
| Data partition on `/var`, built in at 2 GB and grown over the disk on first boot | `mkosi.repart/30-data.conf`, `mkosi.extra/etc/fstab`, `mkosi.extra/usr/lib/repart.d/50-data.conf` |
| CPU plan at boot (`playplay-tune.service`, `playplay-air.slice`, `playplay-bg.slice`) | `mkosi.extra/etc/systemd/system/` |
| Standby engine and the console's watchdog (`playplay-standby.service`, `WatchdogSec=` on the console) | `mkosi.extra/etc/systemd/system/` |
| Self-test on boot, kernel tuning; root-grow service masked (the system slots are fixed-size and read-only) | `mkosi.extra/etc/` |
| Plasma desktop beside the console, GIMP, VLC, Windows drives and shares, NetworkManager (see `docs/desktop.md`) | `mkosi.conf`, `mkosi.extra/etc/systemd/system/playplay-desktop*`, `playplay-share*`, `mkosi.extra/usr/lib/playplay/` |
| A/B update transfers (phase 3, not installed yet) | `sysupdate.d/` |

Not yet proven: the first CI image build checks the package names and the
mkosi options. `playplay-tune.service` sets CPUs aside for the air path at
every boot and moves services, interrupts and kernel work queues off them,
because core counts differ from box to box (see `docs/cpu-tiers.md`).
Kernel command-line isolation (`isolcpus`, `nohz_full`) waits for the
installer, which can write it per machine.

The `pilot-vm` profile logs in automatically on the VM's console. Never use
it for a station or on a shared network.

## Boot screen

From early boot until the operator console takes the screen, Plymouth shows
the Titanium sign-in picture with a thin `#FF7300` progress bar under its logo
(`splash` on the kernel command line). The theme is in
`mkosi.extra/usr/share/plymouth/themes/playplay`; `tools/make_boot_theme.py`
copies the picture from `console/share/brand/login.png` and draws the bar and
the fallback logo. The console asks
Plymouth to quit with `--retain-splash`, so the screen never goes black in
between. Boot messages still go to the serial port.
