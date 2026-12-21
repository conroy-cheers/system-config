# Kiki Linux

The J713 boots through Gravity's existing Apple stub, m1n1, U-Boot and
Fedora GRUB. Keep the original Gravity entry available for recovery.
The internal 500 MiB ESP is mounted at `/boot` in NixOS and `/boot/efi`
in Gravity. Gravity's external ext4 `/boot` is invisible to GRUB.

Gravity's `/usr/local/sbin/gravity-ssd-sync` regenerates
`EFI/fedora/grub.cfg` on startup and kernel changes. Its local modification
appends this after the Gravity entries, before publishing the file.

```grub
if [ -f /nixos/menu.cfg ]; then
  source /nixos/menu.cfg
fi
```

The NixOS external bootloader hook writes the kernel and initrd to the
inactive slot, then replaces that fragment. The fragment selects the current
NixOS entry by ID, leaving Gravity selectable during the five-second timeout.
Roll back using a retained system profile generation and
rerun its boot hook. Check ESP free space before large kernel updates.

The root filesystem is the `nixos` subvolume alongside Gravity's `root`
and `home`. Keep the ACASIS drive connected throughout use. Changing its
enclosure requires updating the Thunderbolt rule in the initrd first.
From Gravity, mount the NixOS root with

```sh
sudo mount -o subvol=nixos UUID=f3a911f6-4b18-4147-af1d-e5451bdaae42 /mnt/nixos
```

Use `kiki-linux.local` for SSH. The two OS installations have independent
host keys even if DHCP assigns the same IP. The Darwin host remains `kiki`.

## Reproduce a missed NVMe notification

Run from the flake root on Linux with an aarch64-linux builder available.
The test uses Python 3.14, QEMU system emulation and a disposable Btrfs
filesystem. It needs no physical disk or root privileges.

```sh
nix build .#nixosConfigurations.kiki-linux.config.system.build.toplevel -o result-kiki
nix shell nixpkgs#qemu nixpkgs#btrfs-progs nixpkgs#python314 -c \
  python3 hosts/nixos/kiki-linux/test-storage.py result-kiki
```

QEMU starts with an empty controller. Once the initrd starts the storage
service, the test attaches the namespace with asynchronous events disabled
(`aer_max_queued=0`). It checks that a rescan discovers the filesystem and
systemd mounts `/sysroot`, then stops the VM. The image omits stage two.
This exercises a possible cause of the UUID timeout. Apple Thunderbolt,
the enclosure firmware and the display still need testing on Kiki.
