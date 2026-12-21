{ inputs, pkgs, ... }:
let
  enclosure = "be030000-0062-640e-03d0-2ecbe471ca06";
in
{
  imports = [ inputs.gravity-nix.nixosModules.default ];
  # Leave Gravity's m1n1, U-Boot, GRUB and vendor firmware intact.
  hardware.gravity = {
    enable = true;
    boot.enable = false;
    firmware.update.enable = false;
  };
  boot.loader.external = {
    enable = true;
    installHook = pkgs.writeShellScript "kiki-grub-entry" ''
      export PATH=${
        pkgs.lib.makeBinPath [
          pkgs.coreutils
          pkgs.util-linux
        ]
      }
      exec ${pkgs.bash}/bin/bash ${./install-boot.sh} /boot "$1"
    '';
  };
  boot.kernelParams = [ "appledrm.show_notch=1" ];
  boot.kernelPackages = pkgs.linuxPackagesFor (pkgs.callPackage ./kernel.nix { });
  boot.initrd = {
    # Gravity omits the generic PC storage drivers in the NixOS defaults.
    includeDefaultModules = false;
    availableKernelModules = [
      "typec_thunderbolt"
      "nvme"
    ];
    # The root disk only appears after the ACASIS enclosure is authorized.
    services.udev.rules = ''
      ACTION=="add", SUBSYSTEM=="thunderbolt", ATTR{unique_id}=="${enclosure}", ATTR{authorized}=="0", ATTR{authorized}="1"
    '';

    # Thunderbolt authorization and NVMe namespace discovery are separate.
    # Retry both while waiting for the Btrfs device.
    systemd.services.kiki-storage = {
      wantedBy = [ "initrd.target" ];
      after = [ "systemd-udev-trigger.service" ];
      before = [ "sysroot.mount" ];
      unitConfig.DefaultDependencies = false;
      serviceConfig = {
        Type = "oneshot";
        StandardOutput = "journal+console";
      };
      script = ''
        for i in {1..20}; do
          test ! -b /dev/disk/by-uuid/f3a911f6-4b18-4147-af1d-e5451bdaae42 || exit 0
          # Let udev finish first. The driver rejects a second authorization.
          if (( i >= 4 )); then
            for dev in /sys/bus/thunderbolt/devices/*; do
              [[ -r $dev/unique_id && $(<"$dev/unique_id") == ${enclosure} ]] || continue
              if [[ $(<"$dev/authorized") == 0 ]] && ! echo 1 2>/dev/null > "$dev/authorized"; then
                [[ $(<"$dev/authorized") == 1 ]] || echo "Kiki: enclosure authorization pending"
              fi
            done
          fi
          # A namespace can become ready after the first scan without a
          # change notification. Queue another scan on empty PCIe controllers.
          # The internal Apple NVMe uses the apple-nvme transport.
          case "$i" in
            4|10|18)
              for ctrl in /sys/class/nvme/nvme*; do
                [[ -w $ctrl/rescan_controller && $(<"$ctrl/transport") == pcie ]] || continue
                [[ $(<"$ctrl/state") == live ]] || continue
                name=''${ctrl##*/}
                for disk in /sys/class/block/"$name"n*; do
                  [[ ! -e $disk ]] || continue 2
                done
                echo "Kiki: rescanning $name for NVMe namespaces"
                echo 1 > "$ctrl/rescan_controller" || true
              done
              ;;
          esac
          sleep 1
        done
        echo "Kiki: waiting for external NVMe"
        ls /sys/class/block /sys/bus/thunderbolt/devices /dev/disk/by-uuid || true
        esp=/run/kiki-esp
        mkdir -p "$esp"
        mount -t vfat -o umask=0077 PARTUUID=019ba75e-a602-4790-a6cf-40b503db40fd "$esp"
        trap 'umount "$esp"' EXIT
        {
          ls -l /sys/class/block /sys/bus/thunderbolt/devices /dev/disk/by-uuid || true
          for f in /sys/bus/thunderbolt/devices/*/{authorized,device_name}; do
            if [ -r "$f" ]; then echo "$f: $(cat "$f")"; fi
          done
          journalctl -b --no-pager -n 200 -g 'thunderbolt|nvme|btrfs|acio|tps6598|pcie|gravity-firmware|usb4' || true
        } > "$esp/nixos/storage-failure.log" 2>&1
      '';
    };
  };
  fileSystems."/" = {
    device = "/dev/disk/by-uuid/f3a911f6-4b18-4147-af1d-e5451bdaae42";
    fsType = "btrfs";
    options = [
      "subvol=nixos"
      "x-systemd.device-timeout=120s"
    ];
  };
  fileSystems."/boot" = {
    device = "/dev/disk/by-uuid/8576-A8E9";
    fsType = "vfat";
    options = [ "umask=0077" ];
  };
}
