{
  config,
  inputs,
  lib,
  options,
  pkgs,
  ...
}:
let
  baseKernel = config.aurora.hardware.packages.kernel;
  clpcRev = builtins.substring 0 12 (inputs.linux-aurora.rev or "clpc00000000");
  clpcVersion = "7.4.0";
  clpcModDirVersion = "${clpcVersion}-${clpcRev}";
  apfs74Patch = pkgs.fetchurl {
    url = "https://github.com/aurora-silicon/apfs/commit/65e54ae3b0.patch";
    hash = "sha256-V8PQ2AwLfNZCcJBApOTITKoy0DjzzIOlAIgR6GYOICs=";
  };
  clpcKernel =
    (baseKernel.override (oldArgs: {
      version = clpcVersion;
      modDirVersion = clpcModDirVersion;
      src = inputs.linux-aurora;
      extraMakeFlags = map (
        f: if lib.hasPrefix "LOCALVERSION=" f then "LOCALVERSION=-${clpcRev}" else f
      ) (oldArgs.extraMakeFlags or [ ]);
      extraMeta = (oldArgs.extraMeta or { }) // {
        branch = "7.4";
      };
    })).overrideAttrs
      (old: {
        configurePhase =
          builtins.replaceStrings
            [ baseKernel.modDirVersion ]
            [
              clpcModDirVersion
            ]
            old.configurePhase;
        postBuild =
          builtins.replaceStrings
            [ ''chmod -R u+w "$TMPDIR/apfs-kmod"'' ]
            [
              ''
                chmod -R u+w "$TMPDIR/apfs-kmod"
                patch -d "$TMPDIR/apfs-kmod" -p2 < ${apfs74Patch}
              ''
            ]
            old.postBuild;
      });
in
{
  # Aurora's kernel, Mesa, audio and firmware handoff, from its own nixpkgs.
  # Its boot files are staged by hand; see aurora-conversion.md.
  imports = [
    inputs.aurora.nixosModules.hardware
    ./aurora-boot
    ./secure-enclave.nix
  ];
  # U-Boot's boot order lives on the ESP. Manage only the EFI files here.
  boot.loader.efi.canTouchEfiVariables = false;
  boot.loader.systemd-boot = {
    enable = true;
    configurationLimit = 5;
    extraEntries."gravity-recovery.conf" = ''
      title Gravity GRUB recovery
      efi /EFI/fedora/grubaa64.efi
      sort-key z_gravity
    '';
  };
  # Aurora adds the module signing certificates to a second Image and links it
  # as $out/kernel. systemd-boot reads boot.json, which still names the Image
  # without them, so a locked-down boot would refuse every module.
  boot.bootspec.writer =
    let
      image = "${config.system.build.auroraKernelImage}/${config.system.boot.loader.kernelFile}";
    in
    ''
      ${options.boot.bootspec.writer.default}
      ${pkgs.buildPackages.jq}/bin/jq --sort-keys --arg kernel ${image} \
        '."org.nixos.bootspec.v1".kernel = $kernel' "$out/boot.json" > boot.json
      mv boot.json "$out/boot.json"
      test "$(readlink -f "$out/kernel")" = ${image}
    '';
  boot.kernelPackages = lib.mkForce (pkgs.linuxPackagesFor clpcKernel);
  boot.kernelParams = [
    "quiet"
  ];
  stylix.targets.plymouth.enable = false;
  boot.plymouth = {
    enable = true;
    theme = "gravity";
    themePackages = [ (pkgs.callPackage ./plymouth { }) ];
    extraConfig = "DeviceScale=1";
  };
  # The kernel looks in Aurora's folder of this Mac's own firmware first, then
  # here for the rest, such as the video decoder's. Aurora's hardware module
  # leaves this link to an activation script, which skips it at boot.
  systemd.tmpfiles.settings."10-firmware"."/lib/firmware".L.argument = "/run/current-system/firmware";
  boot.initrd = {
    # Aurora lists the Apple drivers it needs, without generic PC storage.
    includeDefaultModules = false;
    availableKernelModules = [ "dm-crypt" ];
    # This service loads the built-in keyboard's driver. Aurora orders it
    # before cryptsetup-pre.target, but nothing pulls that target in, and the
    # default dependency on sysinit.target makes it wait for the unlock.
    systemd.services.aurora-vendor-firmware = {
      unitConfig.DefaultDependencies = false;
      wants = [ "cryptsetup-pre.target" ];
    };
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
      size = 32 * 1024; # MiB
    }
  ];
  systemd.services.mkswap-swap-swapfile.preStart = ''
    if [[ ! -e /swap ]]; then
      btrfs subvolume create /swap
      chmod 0700 /swap
    fi
  '';
}
