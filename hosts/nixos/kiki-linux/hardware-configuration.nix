{ inputs, pkgs, ... }:
{
  imports = [ inputs.gravity-nix.nixosModules.default ];
  # Gravity supplies m1n1, U-Boot and the vendor firmware.
  hardware.gravity = {
    enable = true;
    boot.enable = false;
    firmware.update.enable = false;
  };
  # U-Boot's boot order lives on the ESP. Manage only the EFI files here.
  boot.loader.efi.canTouchEfiVariables = false;
  boot.loader.systemd-boot = {
    enable = true;
    configurationLimit = 3;
    extraEntries."gravity-recovery.conf" = ''
      title Gravity GRUB recovery
      efi /EFI/fedora/grubaa64.efi
      sort-key z_gravity
    '';
  };
  boot.kernelParams = [
    "appledrm.show_notch=1"
    "quiet"
  ];
  stylix.targets.plymouth.enable = false;
  boot.plymouth = {
    enable = true;
    theme = "gravity";
    themePackages = [ (pkgs.callPackage ./plymouth { }) ];
    extraConfig = "DeviceScale=1";
  };
  boot.kernelPackages = pkgs.linuxPackagesFor (pkgs.callPackage ./kernel.nix { });
  boot.initrd = {
    # Gravity omits the generic PC storage drivers in the NixOS defaults.
    includeDefaultModules = false;
    availableKernelModules = [ "dm-crypt" ];
    luks.devices.cryptroot = {
      device = "/dev/disk/by-uuid/4fab0fde-83a6-43f6-8006-cb79fd577b1e";
      # Let fstrim reach the SSD. This reveals which blocks are unused.
      allowDiscards = true;
    };

    # DCP can start with the panel dark. The saved brightness is on the
    # encrypted root, so light the built-in display for the LUKS prompt.
    services.udev.rules = ''
      ACTION=="add", SUBSYSTEM=="backlight", KERNEL=="apple-panel-bl", ATTR{brightness}="200"
    '';
  };
  fileSystems."/" = {
    device = "/dev/mapper/cryptroot";
    fsType = "btrfs";
    options = [
      "subvol=nixos"
      "compress=zstd"
    ];
  };
  fileSystems."/boot" = {
    device = "/dev/disk/by-uuid/8576-A8E9";
    fsType = "vfat";
    options = [ "umask=0077" ];
  };
  # Swap lives on the encrypted root. Its own subvolume keeps the swapfile out
  # of root snapshots, which Btrfs refuses to take of an active swapfile.
  swapDevices = [
    {
      device = "/swap/swapfile";
      size = 16 * 1024; # MiB
    }
  ];
  systemd.services.mkswap-swap-swapfile.preStart = ''
    if [[ ! -e /swap ]]; then
      btrfs subvolume create /swap
      chmod 0700 /swap
    fi
  '';
}
