# Running PlayPlay OS in a VirtualBox VM

The off-air pilot runs in a VM with fixed CPU and memory limits, so a busy
pilot can never slow the host's other work.

## What a VM can and can't prove

- **Can:** the Linux build, the core's CPU path, file, NDI and SRT output,
  the schedule, the console and login, A/B updates (including a pulled-power
  test by killing the VM), and boot time. Snapshots make rollback instant.
- **Can't:** SDI output and GPU decode and encode need real hardware, and
  frame timing in a VM is less steady than on bare metal. A short bare-metal
  run with a DeckLink card comes before any station moves.

## Create the VM

The image is a UEFI disk with systemd-boot, so the VM must use EFI firmware.
Convert the raw image (or download the `.vdi` from the image workflow):

```sh
VBoxManage convertfromraw playplay-os_0.0.1.raw playplay-os.vdi --format VDI
VBoxManage modifymedium disk playplay-os.vdi --resize 32768   # room for the data partition
```

```sh
VBoxManage createvm --name playplay-os-pilot --ostype Debian_64 --register
VBoxManage modifyvm playplay-os-pilot --firmware efi --cpus 2 --memory 4096 \
    --cpu-execution-cap 100 --paravirt-provider kvm --ioapic on \
    --nic1 nat --uart1 0x3F8 4 --uartmode1 file playplay-os-serial.log \
    --audio-enabled off --usb-ohci off --graphicscontroller vmsvga
VBoxManage storagectl playplay-os-pilot --name SATA --add sata --controller IntelAhci
VBoxManage storageattach playplay-os-pilot --storagectl SATA --port 0 --device 0 \
    --type hdd --medium playplay-os.vdi
VBoxManage startvm playplay-os-pilot --type headless
```

Pick `--cpus` and `--memory` from what the host can spare; leave the host at
least half its cores. The kernel writes to the serial port, so the boot log
and the self-test result land in `playplay-os-serial.log` on the host.

## What you should see

On every boot, `playplay-selftest.service` runs the core tests and the
benchmark and prints:

```
PlayPlay OS self-test on playplay, kernel 6.12.x-rt-amd64
  pass  test_time
  ...
PlayPlay self-test passed
```

The JSON result is kept in `/var/log/playplay/selftest.json`.
