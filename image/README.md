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
| Disk layout: ESP, system slot A, empty slot B | `mkosi.repart/` |
| Data partition on `/var`, built in at 2 GB and grown over the disk on first boot | `mkosi.repart/30-data.conf`, `mkosi.extra/etc/fstab`, `mkosi.extra/usr/lib/repart.d/50-data.conf` |
| Self-test on boot, kernel tuning; root-grow service masked (the system slots are fixed-size and read-only) | `mkosi.extra/etc/` |
| A/B update transfers (phase 3, not installed yet) | `sysupdate.d/` |

Not yet proven: the first CI image build checks the package names and the
mkosi options. CPU isolation for the engine (`isolcpus`, IRQ affinity, full
clocks) is set per machine at first boot in phase 3, because core counts
differ from box to box.

The `pilot-vm` profile logs in automatically on the VM's console. Never use
it for a station or on a shared network.
