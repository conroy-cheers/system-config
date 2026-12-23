# Converting Kiki Linux from Gravity to Aurora

This keeps the disk layout, LUKS root and macOS 26.6.2 stub. It replaces
Stage 1 (enrolled in Recovery), Stage 2 (a new file on the ESP) and the
NixOS kernel, Mesa, audio and firmware modules.

| | Gravity | Aurora |
| --- | --- | --- |
| Stage 1 | raw boot object | padded Mach-O, Aura 1.0.0b23 |
| Stage 2 | `m1n1/boot.bin` | `m1n1/boot-ctxr.bin`, Aura 1.0.0b23.1 |
| Boot entry | Gravity NixOS (rollback) | newest NixOS generation |

M4 Macs only get deep sleep from Aura with a Mach-O Stage 1, so changing
the kernel and Stage 2 alone is not enough.

Done on kiki on 2026-12-23. The enrollment script comes from Aura.

## Before starting

- Back up any data worth keeping to another machine.
- Have a second Mac with Apple Configurator and a USB-C cable. There is no
  macOS on this disk, so a DFU restore is the last resort. A restore can
  erase the disk.
- Know the LUKS passphrase and the password of the Mac owner account.
- Connect power. Keep this page open on another device.

## 1. Stage the files

From this branch:

```sh
nix build -o /tmp/aurora-stage .#nixosConfigurations.kiki.config.system.build.auroraStage
sudo /tmp/aurora-stage/bin/stage-aurora-boot
sudo /tmp/aurora-stage/bin/stage-aurora-boot --backup /var/lib/gravity-backup --commit
```

The first run only checks and prints. The second backs up the ESP and
Gravity's Stage 1, then writes `m1n1/boot-ctxr.bin`, `aurora-convert/` and a
pinned Gravity entry. It leaves `m1n1/boot.bin` alone, and Gravity still
boots. Copy `/var/lib/gravity-backup` to another machine.

### Recovery launcher

This makes Recovery open a menu for step 3, using the Finish Installation
app that Gravity's installer left on the stub:

```sh
nix build -o /tmp/aurora-launcher .#nixosConfigurations.kiki.config.system.build.auroraLauncher
sudo /tmp/aurora-launcher/bin/aurora-launcher arm /var/lib/gravity-backup/stub.img
```

It images the stub, then writes only its System volume. The files that boot
the Mac are on another volume. The menu stays available for a rollback.
`aurora-launcher disarm` restores the original files. Reboot normally once
before step 2 to confirm that an armed stub still starts Linux.

## 2. Install the Aurora generation

```sh
sudo nixos-rebuild boot --flake .#kiki
sudo poweroff
```

Use `boot`, not `switch`. Until step 3 is done the new default entry does
not match the enrolled Stage 1. If the Mac starts before then, choose
**Gravity NixOS (rollback)** in the boot menu.

## 3. Enroll Stage 1 in Recovery

With the launcher: hold the power button until "Loading startup options",
choose **Gravity Linux**, and sign in. In the menu, choose 3 to check, 1 to
switch to Aurora, then 6 to restart. Choose 2 to go back to Gravity.

If the menu does not open, use Terminal:

1. Hold the power button until "Loading startup options". Choose
   **Options**, and sign in as the Mac owner.
2. Open Utilities, then Terminal.
3. Find the EFI partition (about 1.5 GB, named `EFI - GRAVI`). It is
   usually `disk0s4`. Mount it, and note the path that `diskutil` prints:

   ```sh
   diskutil list internal
   diskutil mount disk0s4
   cd "/Volumes/EFI - GRAVI/aurora-convert"
   ```

4. Check, then enroll:

   ```sh
   bash recovery.sh check
   bash recovery.sh enroll
   reboot
   ```

If `enroll` ends with "Unable to set credentials, possibly wrong username or
password" although the password is right, Recovery has not loaded the Mac's
owner. It builds its list of owners once, from the macOS installs it can see at
that moment, and kiki's owner is on the external macOS disk. Connect and unlock
that disk, then make Recovery build the list again:

```sh
killall authd
bash recovery.sh enroll
```

A rollback needs the same.

If a check stops, nothing was changed. If it says Recovery is not paired,
select Gravity Linux as the startup disk, shut down and start from 1.

## 4. Test

The disk unlocks by itself once the Secure Enclave is enrolled (see the
[README](README.md)). Until then, enter the LUKS passphrase. If no keyboard works
there, press `e` on the entry in the boot menu and add
`systemd.set_credential=cryptsetup.passphrase:<passphrase>`. That leaves the
passphrase in the system log, so change it afterwards. Log in, and run:

```sh
nproc                                              # 10
uname -r                                           # 7.3.0-461837dc6091
tr '\0' '\n' < /proc/device-tree/chosen/aurora,aura-stage1-version
ls /proc/device-tree/chosen | grep -E 'ctxr|s2r'   # window and s2r-mailbox
cat /sys/power/mem_sleep                           # should offer deep
systemctl --failed
```

Then check Wi-Fi, Bluetooth, the GPU, speakers at low volume, microphones,
the lid and an external display. Test deep sleep last, with work saved and
no USB disks mounted:

```sh
sudo rtcwake -m mem -s 30
```

Known problems with deep sleep: USB disks disconnect at every sleep
(aurora-silicon/linux#7445), and changing a USB-C port just as the Mac goes
to sleep can reset it (#7477). To avoid deep sleep, boot with
`mem_sleep_default=s2idle`.

Gravity's battery charge limit service has no replacement in this
configuration.

## Rolling back

**Aurora does not start, or is not good enough:** choose 2 in the launcher,
or repeat step 3 in Terminal, but run

```sh
bash recovery.sh rollback
reboot
```

This enrolls Gravity's Stage 1 again, which loads the untouched
`m1n1/boot.bin`, and makes the pinned Gravity entry the default. Rebuild
from the Gravity configuration afterwards.

**Only the NixOS generation is bad:** choose another Aurora generation. A
Gravity generation needs Gravity's Stage 1.

**Recovery does not start:** use a DFU restore from another Mac.

## Afterwards

NixOS does not update Stage 1 or `m1n1/boot-ctxr.bin`. When updating the
`aurora` input, rebuild `auroraBoot` and compare its device tree ABI and
Aura release first. Once Aurora has proved itself, remove the `gravity-nix`
input, `kernel.nix`, `/boot/gravity-nixos`, `/boot/aurora-convert` and the
`kiki-gravity-rollback` GC root.
