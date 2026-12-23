# Kiki Linux

Kiki runs Aurora since 2026-12-23. See [aurora-conversion.md](aurora-conversion.md)
for the conversion and rollback. The boot notes below describe the Gravity install.

## Secure Enclave

[secure-enclave.nix](secure-enclave.nix) sets up both of these.

**Automatic unlock.** The Secure Enclave opens the encrypted root, so nothing is
typed at boot. Anyone who can start this Mac gets the disk opened: the boot chain
is not verified and the boot menu can be edited. The passphrase in keyslot 0 is
the fallback. The boot image carries a copy of the key store in
`/var/lib/aurora-sep-*.bin`. If kiki asks for the passphrase again, rebuild to
refresh the copy, then check the enrolment:

```sh
disk=/dev/disk/by-uuid/4fab0fde-83a6-43f6-8006-cb79fd577b1e
sudo aurora-sep-cryptenroll --test $disk
sudo aurora-sep-cryptenroll --wipe-slot=sep $disk   # enrol again
```

On a new install, build once with `autoUnlock = false` to create the key store.

**Touch ID** works at the lock screen and in admin prompts, after one password
login per boot. Add a finger with `sudo fprintd-enroll -f right-index-finger conroy`.
The sensor is the power button, so a short press sleeps and a 5 second press
powers off.

## Boot

The J713 boots through Gravity's existing Apple stub, m1n1, U-Boot and
systemd-boot. U-Boot loads Boot0004 before the Fedora shim in Boot0003.
The internal 1.5 GiB ESP is mounted at `/boot` in NixOS and `/boot/efi`
in Gravity. Gravity's external ext4 `/boot` is invisible to GRUB.

Gravity's `/usr/local/sbin/gravity-ssd-sync` regenerates
`EFI/fedora/grub.cfg` on startup and kernel changes. Its local modification
appends this after the Gravity entries, before publishing the file.

```grub
if [ -f /nixos/menu.cfg ]; then
  source /nixos/menu.cfg
fi
```

NixOS manages systemd-boot at `/EFI/systemd/systemd-bootaa64.efi` and the
fallback path `/EFI/BOOT/BOOTAA64.EFI`. U-Boot persists its own boot order
in `/boot/ubootefi.var`. NixOS keeps five generations in `/loader/entries`
with kernels and initrds in `/EFI/nixos`.

Select **Gravity GRUB recovery** to reach the original GRUB menu. Keep
`/EFI/fedora`, `/nixos` and the generation 15 closure pinned by
`/nix/var/nix/gcroots/kiki-grub-recovery` intact.

Plymouth uses the 256×256 RGBX image following the `m1n1_logo_256128`
marker in Kiki’s `/boot/m1n1/boot.bin`, converted losslessly to RGB PNG.
The firmware framebuffer starts 64 rows below the top of the panel.
The logo’s top left is (1152, 672) on the firmware framebuffer and
(1152, 736) on the full panel. Press Escape for the text console.

For rollback, use a generation built for the same root device. Generations
through 13 expect the external SSD. Check ESP free space before large kernel
updates.

The internal root is a Btrfs subvolume named `nixos` in the LUKS2 mapping
`cryptroot`. Enter the passphrase on the early boot console before the desktop
keyboard mapping loads. The Apple NVMe driver is built into the Gravity kernel.

The optional `/boot/nixos/external.cfg` fragment keeps the original Thunderbolt
installation bootable. Keep its kernel and initrd in `/boot/nixos/external`.
That system uses the same host keys. Keep the unencrypted external disk
secure. Its old boot hook replaces the shared GRUB fragment, so avoid running
a rebuild there. To mount the internal root from the external system,

```sh
sudo /nix/var/nix/gcroots/kiki-recovery/sw/bin/cryptsetup open \
  /dev/disk/by-uuid/4fab0fde-83a6-43f6-8006-cb79fd577b1e cryptroot
sudo mount --mkdir -o subvol=nixos /dev/mapper/cryptroot /mnt/nixos
```

Use `kiki.local` for SSH, or `kiki.nebula` over the corncheese Nebula mesh.

## Trackpad

Hyprland and Aquamarine use the same [maccurves](https://github.com/NayamAmarshe/maccurves)
build of libinput. The default adaptive profile at sensitivity 0 selects the
reference MacBook Air curve. Hyprland still applies its shared scroll factor
after libinput. The Apple palm rules use pressure and contact size and
replace disable-while-typing on the built-in trackpad.

Once an Apple trackpad starts a three-finger swipe, libinput keeps reporting
that swipe while any eligible finger remains down. Lifting or replacing
fingers changes which contacts contribute motion. The final lift ends the
swipe. This patch is independent of the maccurves settings below.

For comparisons, set one of these variables before starting Hyprland and
log in again. Reloading the compositor configuration keeps the existing
libinput context.

- `LIBINPUT_TOUCHPAD_ACCEL=adaptive` restores the standard pointer curve.
- `LIBINPUT_TOUCHPAD_SCROLL=stock` restores standard scrolling.
- `LIBINPUT_TOUCHPAD_PALM=stock` restores standard palm handling.
