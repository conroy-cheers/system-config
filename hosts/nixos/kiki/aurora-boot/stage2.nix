# Automatic Stage 2 updates for kiki using Aurora's upstream trial-then-commit
# updater (modules/installed.nix + scripts/install-stage2.sh + stage2/).
#
# Adapted for hosts using aurora.nixosModules.hardware (without Aurora's global
# nixpkgs overlay or nixos-apple-silicon): consumes aura/uboot from
# config.aurora.hardware.packages and aurora-sep from inputs.aurora.packages.
{
  config,
  inputs,
  lib,
  pkgs,
  ...
}:
let
  cfg = config.aurora.stage2;
  esp = config.boot.loader.efi.efiSysMountPoint;
  aura = config.aurora.hardware.packages.aura.overrideAttrs (old: {
    patches = (old.patches or [ ]) ++ [
      ./aura-cpu-opp-voltages.patch
      ./aura-aon-ptd-power-budget.patch
    ];
  });
  inherit (config.aurora.hardware.packages) uboot;
  inherit (config.boot.kernelPackages) kernel;
  dtbAbi = kernel.auroraDtbAbi or 0;
  bootloader = if config.boot.loader.systemd-boot.enable then "systemd-boot" else "grub";
  configurationLimit = toString (
    if config.boot.loader.systemd-boot.enable then
      (
        if config.boot.loader.systemd-boot.configurationLimit == null then
          0
        else
          config.boot.loader.systemd-boot.configurationLimit
      )
    else
      config.boot.loader.grub.configurationLimit
  );
  signer = config.system.build.auroraStage2Signer or null;
  signerEnv = lib.optionalString (signer != null) "AURORA_STAGE2_SIGNER=${signer} ";
  bootFileArg = lib.optionalString (
    cfg.bootFile != null
  ) "--boot-file ${lib.escapeShellArg cfg.bootFile} ";

  scripts = "${inputs.aurora}/scripts";
  stage2Parser = pkgs.writeTextDir "stage2.py" (builtins.readFile "${scripts}/stage2.py");
  auroraStage2 = pkgs.callPackage "${inputs.aurora}/stage2/package.nix" {
    aurora-sep = inputs.aurora.packages.${pkgs.stdenv.hostPlatform.system}.sep;
  };

  combined =
    pkgs.runCommand "kiki-boot.bin"
      {
        nativeBuildInputs = [ pkgs.dtc ];
      }
      ''
        cat ${aura}/lib/m1n1/m1n1.bin > $out
        tmp=$(mktemp)
        cp --no-preserve=mode ${kernel}/dtbs/apple/t8132-j713.dtb "$tmp"
        if fdtget -l "$tmp" / | grep -qx '__symbols__'; then
          fdtput -r "$tmp" /__symbols__
          fdtput -c "$tmp" /__symbols__
        fi
        dtc -q -a 8 -I dtb -O dtb "$tmp" >> $out
        rm -f -- "''${tmp:?}"
        cat ${uboot}/u-boot-nodtb.bin.gz >> $out
      '';

  stage2 =
    pkgs.runCommand "kiki-aurora-stage2"
      {
        nativeBuildInputs = [ pkgs.python3 ];
      }
      ''
        export PYTHONPATH=${stage2Parser}
        mkdir $out
        cp ${combined} $out/boot.bin
        ln -s ${aura}/lib/m1n1/m1n1.bin $out/aura.bin
        echo ${toString dtbAbi} > $out/dtb-abi
        python3 ${scripts}/check-stage2.py --stage2 $out/boot.bin \
          --aura ${aura}/lib/m1n1/m1n1.bin ${
            lib.concatMapStringsSep " " (
              board: "--require-board ${lib.escapeShellArg board}"
            ) cfg.requiredBoards
          } \
          > $out/manifest.json
        sha256sum $out/boot.bin | cut -d' ' -f1 > $out/boot.bin.sha256
        if [[ -e ${aura}/share/aura/monitor-free ]]; then
          touch $out/monitor-free
          ${pkgs.runtimeShell} ${scripts}/build-ctxr-stage2.sh ${scripts}/check-stage2.py \
            ${scripts}/prepare-stage2.py ${scripts}/prepare-ctxr-stage2.py \
            $out/boot.bin ${aura}/lib/m1n1/m1n1.bin $out/ctxr
        fi
      '';

  installStage2 = pkgs.writeShellApplication {
    name = "aurora-install-stage2";
    runtimeInputs = [
      pkgs.coreutils
      pkgs.util-linux
      auroraStage2
    ];
    text = lib.removePrefix "#!/usr/bin/env bash\n" (builtins.readFile "${scripts}/install-stage2.sh");
  };

  commit = pkgs.writeShellApplication {
    name = "aurora-stage2-commit";
    runtimeInputs = [
      pkgs.coreutils
      pkgs.util-linux
      auroraStage2
    ];
    text = ''
      mode=''${1:-commit}
      esp=${lib.escapeShellArg esp}
      if ! mountpoint -q "$esp"; then
        echo "aurora-stage2-commit: $esp is not mounted" >&2
        exit 1
      fi
      ESP_ROOT=$esp
      ESP_DEVICE=$(findmnt -n -o SOURCE --mountpoint "$esp" | tail -n 1)
      ESP_FSTYPE=$(findmnt -n -o FSTYPE --mountpoint "$esp" | tail -n 1)
      TARGET=$esp/m1n1/boot.bin
      AURORA_MONITOR_FREE_MARKER=${aura}/share/aura/monitor-free
      AURORA_BOOTLOADER=${bootloader}
      AURORA_CONFIGURATION_LIMIT=${configurationLimit}
      export ESP_ROOT ESP_DEVICE ESP_FSTYPE TARGET AURORA_MONITOR_FREE_MARKER AURORA_BOOTLOADER AURORA_CONFIGURATION_LIMIT
      exec aurora-stage2 ${bootFileArg}"$mode"
    '';
  };
in
{
  options.aurora.stage2 = {
    enable = lib.mkOption {
      type = lib.types.bool;
      default = true;
      description = ''
        Refresh the checked ESP Stage 2 on bootloader installs and commit trials
        on compatible aura versions. Stage 1 is never written by this module.
      '';
    };
    bootFile = lib.mkOption {
      type = lib.types.nullOr (
        lib.types.enum [
          "boot.bin"
          "boot-ctxr.bin"
        ]
      );
      default = null;
      description = ''
        Optional ESP Stage 2 filename relative to m1n1/. Null uses Aurora's
        packaged selection (m1n1/boot-ctxr.bin on Mach-O Macs with monitor-free aura).
      '';
    };
    requiredBoards = lib.mkOption {
      type = lib.types.listOf lib.types.str;
      default = [ "j713" ];
      description = "Board identifiers whose device trees must be present in Stage 2.";
    };
  };

  config = {
    assertions = [
      {
        assertion = !(aura.auroraMonitorFree or false) || (kernel.auroraCtxrExecmem or false);
        message = "This aura has no monitor, so the kernel needs CONFIG_ARM64_CTXR_EXECMEM=y.";
      }
    ];

    boot.loader.systemd-boot.extraInstallCommands = lib.mkIf cfg.enable ''
      ${signerEnv}AURORA_BOOTLOADER=${bootloader} AURORA_CONFIGURATION_LIMIT=${configurationLimit} \
        ${installStage2}/bin/aurora-install-stage2 ${bootFileArg}${stage2} ${lib.escapeShellArg esp} "''${1:-}"
    '';

    system.preSwitchChecks.aurora-stage2-dt-abi = lib.mkIf cfg.enable ''
      case "$2" in
        switch|boot)
          ${signerEnv}AURORA_STAGE2_DIR=${stage2} ESP_ROOT=${lib.escapeShellArg esp} AURORA_TOPLEVEL="$1" \
            AURORA_BOOTLOADER=${bootloader} AURORA_CONFIGURATION_LIMIT=${configurationLimit} ${auroraStage2}/bin/aurora-stage2 ${bootFileArg}check
          ;;
      esac
    '';

    systemd.services.aurora-stage2-commit = lib.mkIf cfg.enable {
      description = "Commit a successful Aurora Stage 2 trial";
      wantedBy = [ "multi-user.target" ];
      after = [
        "local-fs.target"
        "multi-user.target"
        "aurora-sep-identity-mirror.service"
      ];
      before = [ "shutdown.target" ];
      conflicts = [ "shutdown.target" ];
      unitConfig = {
        DefaultDependencies = false;
        RequiresMountsFor = esp;
        ConditionPathExists = "${esp}/aura-try";
      };
      restartIfChanged = false;
      serviceConfig = {
        Type = "oneshot";
        RemainAfterExit = true;
        ExecStart = "${commit}/bin/aurora-stage2-commit commit";
      };
    };

    systemd.services.aurora-stage2-guard = lib.mkIf cfg.enable {
      description = "Return an uncommitted Aurora trial to the configured Stage 2";
      unitConfig = {
        ConditionPathExists = "/proc/device-tree/chosen/aurora,trial";
        RequiresMountsFor = esp;
      };
      serviceConfig = {
        Type = "oneshot";
        ExecStart = "${commit}/bin/aurora-stage2-commit guard";
      };
    };

    systemd.timers.aurora-stage2-guard = lib.mkIf cfg.enable {
      description = "Limit an uncommitted Aurora Stage 2 trial to twelve minutes";
      wantedBy = [ "timers.target" ];
      unitConfig.ConditionPathExists = "/proc/device-tree/chosen/aurora,trial";
      timerConfig = {
        OnBootSec = "12min";
        AccuracySec = "10s";
      };
    };

    system.build.auroraStage2 = stage2;
    environment.systemPackages = [ installStage2 ];
  };
}
