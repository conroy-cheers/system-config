{
  config,
  lib,
  pkgs,
  meta,
  ...
}:

let
  cfg = config.firmware;

  hasBootstrap =
    cfg.authorizedKeys != [ ] || cfg.bootstrapLanIp != null || cfg.bootstrapUciDefaults != "";

  bootstrapScript = ''
    #!/bin/sh
    ${lib.optionalString (cfg.authorizedKeys != [ ]) ''
      [ -f /etc/dropbear/authorized_keys ] && chmod 0600 /etc/dropbear/authorized_keys
    ''}
    ${lib.optionalString (cfg.bootstrapLanIp != null) ''
      uci -q batch <<'EOI'
      set system.@system[0].hostname=${lib.escapeShellArg meta.hostname}
      delete network.lan.ipaddr
      delete network.lan.netmask
      ${
        if lib.hasInfix "/" cfg.bootstrapLanIp then
          ''
            add_list network.lan.ipaddr=${lib.escapeShellArg cfg.bootstrapLanIp}
          ''
        else
          ''
            set network.lan.ipaddr=${lib.escapeShellArg cfg.bootstrapLanIp}
            set network.lan.netmask=${lib.escapeShellArg cfg.bootstrapLanNetmask}
          ''
      }
      commit system
      commit network
      EOI
    ''}
    ${cfg.bootstrapUciDefaults}
    exit 0
  '';

  hasFirmwareFiles = hasBootstrap || cfg.extraFiles != null;
in
{
  options.firmware = {
    packages = lib.mkOption {
      type = lib.types.listOf lib.types.str;
      default = [ ];
      description = ''
        Extra OpenWrt packages baked into the SquashFS firmware image by
        `nix-openwrt-imagebuilder` (prefix with `-` to remove default packages).
      '';
    };

    disabledServices = lib.mkOption {
      type = lib.types.listOf lib.types.str;
      default = [ ];
      description = ''
        Services in `/etc/init.d/` to disable in both the built firmware image
        and live `dewclaw` deployments.
      '';
    };

    enabledServices = lib.mkOption {
      type = lib.types.listOf lib.types.str;
      default = [ ];
      description = ''
        Services in `/etc/init.d/` to explicitly enable during live `dewclaw`
        deployments.
      '';
    };

    extraImageName = lib.mkOption {
      type = lib.types.nullOr lib.types.str;
      default = meta.hostname;
      description = ''
        Optional suffix embedded into the generated OpenWrt image filename.
      '';
    };

    rootFsPartSize = lib.mkOption {
      type = lib.types.nullOr lib.types.ints.positive;
      default = null;
      description = ''
        Optional `CONFIG_TARGET_ROOTFS_PARTSIZE` value (in MiB) for the image.
      '';
    };

    authorizedKeys = lib.mkOption {
      type = lib.types.listOf lib.types.str;
      default = [ ];
      description = ''
        SSH public keys installed to `/etc/dropbear/authorized_keys` in both
        the baked firmware image and live `dewclaw` deployments.
      '';
    };

    bootstrapLanIp = lib.mkOption {
      type = lib.types.nullOr lib.types.str;
      default = null;
      description = ''
        LAN IPv4 address applied via `/etc/uci-defaults/99-nix-bootstrap` on
        first boot after a clean flash (`sysupgrade -n`).
      '';
    };

    bootstrapLanNetmask = lib.mkOption {
      type = lib.types.str;
      default = "255.255.255.0";
      description = ''
        LAN IPv4 netmask paired with `firmware.bootstrapLanIp`.
      '';
    };

    bootstrapUciDefaults = lib.mkOption {
      type = lib.types.lines;
      default = "";
      description = ''
        Extra shell commands appended to `/etc/uci-defaults/99-nix-bootstrap`
        in the firmware image. Never embed secrets here; files in the firmware
        derivation live in `/nix/store`.
      '';
    };

    extraFiles = lib.mkOption {
      type = lib.types.nullOr lib.types.path;
      default = null;
      description = ''
        Optional directory whose contents are overlaid into the firmware image
        root filesystem.
      '';
    };

    managePackagesInImage = lib.mkOption {
      type = lib.types.bool;
      default = true;
      description = ''
        When enabled, packages are baked exclusively into the firmware image
        and `dewclaw`'s runtime `apk`/`opkg` deploy steps are disabled so
        deploys stay deterministic and work even when the router has no WAN.
      '';
    };
  };

  config = {
    assertions = [
      {
        assertion = !(cfg.managePackagesInImage && config.packages != [ ]);
        message = "firmware.managePackagesInImage is enabled; put packages in firmware.packages instead of dewclaw's runtime packages option (or set firmware.managePackagesInImage = false).";
      }
    ];

    etc = lib.mkIf (cfg.authorizedKeys != [ ]) {
      "dropbear/authorized_keys".text = lib.mkDefault (lib.concatStringsSep "\n" cfg.authorizedKeys);
    };

    # Ensure dewclaw's `logread -f` SSH stream detects a reboot promptly instead
    # of hanging until TCP keepalive expires (which triggers rollback).
    deploy.sshConfig = {
      ServerAliveInterval = lib.mkDefault 5;
      ServerAliveCountMax = lib.mkDefault 2;
    };

    deploySteps = lib.mkMerge [
      (lib.mkIf (cfg.authorizedKeys != [ ]) {
        dropbearAuthorizedKeysPerms = {
          priority = 21;
          apply = ''
            chmod 0600 /etc/dropbear/authorized_keys
          '';
        };
      })
      (lib.mkIf cfg.managePackagesInImage {
        distfeeds.apply = lib.mkForce ":";
        packages.copy = lib.mkForce "";
        packages.apply = lib.mkForce ":";
      })
      (lib.mkIf (cfg.disabledServices != [ ] || cfg.enabledServices != [ ]) {
        serviceState = {
          priority = 95;
          apply = ''
            ${lib.concatMapStrings (svc: ''
              if [ -x /etc/init.d/${lib.escapeShellArg svc} ]; then
                /etc/init.d/${lib.escapeShellArg svc} disable || true
                /etc/init.d/${lib.escapeShellArg svc} stop || true
              fi
            '') cfg.disabledServices}
            ${lib.concatMapStrings (svc: ''
              if [ -x /etc/init.d/${lib.escapeShellArg svc} ]; then
                /etc/init.d/${lib.escapeShellArg svc} enable || true
              fi
            '') cfg.enabledServices}
          '';
        };
      })
    ];

    build.firmwareFiles =
      if !hasFirmwareFiles then
        null
      else
        pkgs.runCommand "openwrt-${meta.hostname}-files" { } ''
          mkdir -p "$out"
          ${lib.optionalString (cfg.extraFiles != null) ''
            cp -r --no-preserve=mode,ownership ${cfg.extraFiles}/. "$out/"
          ''}
          ${lib.optionalString (cfg.authorizedKeys != [ ]) ''
            mkdir -p "$out/etc/dropbear"
            cat > "$out/etc/dropbear/authorized_keys" <<'EOF'
            ${lib.concatStringsSep "\n" cfg.authorizedKeys}
            EOF
            chmod 0600 "$out/etc/dropbear/authorized_keys"
          ''}
          ${lib.optionalString hasBootstrap ''
            mkdir -p "$out/etc/uci-defaults"
            cat > "$out/etc/uci-defaults/99-nix-bootstrap" <<'EOF'
            ${bootstrapScript}
            EOF
            chmod 0755 "$out/etc/uci-defaults/99-nix-bootstrap"
          ''}
        '';
  };
}
