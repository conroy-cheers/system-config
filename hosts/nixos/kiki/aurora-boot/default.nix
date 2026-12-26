# Aurora boot files for the J713, built but never installed by NixOS.
# stage-aurora-boot copies them beside Gravity's m1n1/boot.bin, and Stage 1 is
# enrolled by hand from Recovery. See ../aurora-conversion.md.
{
  config,
  inputs,
  pkgs,
  ...
}:
let
  aura = config.aurora.hardware.packages.aura.overrideAttrs (old: {
    patches = (old.patches or [ ]) ++ [
      ./aura-cpu-opp-voltages.patch
      ./aura-aon-ptd-power-budget.patch
    ];
  });
  inherit (config.aurora.hardware.packages) uboot;
  inherit (config.boot.kernelPackages) kernel;
  scripts = "${inputs.aurora}/scripts";
  espPartUuid = "019ba75e-a602-4790-a6cf-40b503db40fd";
  stage2Path = "m1n1/boot-ctxr.bin";

  bootFiles =
    pkgs.runCommand "kiki-aurora-boot"
      {
        nativeBuildInputs = [
          pkgs.dtc
          pkgs.python3
        ];
      }
      ''
        mkdir -p $out work

        # The combined Stage 2, as nixos-aurora's installed.nix assembles it,
        # with this Mac's device tree only.
        cat ${aura}/lib/m1n1/m1n1.bin > work/boot.bin
        cp --no-preserve=mode ${kernel}/dtbs/apple/t8132-j713.dtb work/j713.dtb
        if fdtget -l work/j713.dtb / | grep -qx __symbols__; then
          fdtput -r work/j713.dtb /__symbols__
          fdtput -c work/j713.dtb /__symbols__
        fi
        dtc -q -a 8 -I dtb -O dtb work/j713.dtb >> work/boot.bin
        cat ${uboot}/u-boot-nodtb.bin.gz >> work/boot.bin
        bash ${scripts}/build-ctxr-stage2.sh ${scripts}/check-stage2.py \
          ${scripts}/prepare-stage2.py ${scripts}/prepare-ctxr-stage2.py \
          work/boot.bin ${aura}/lib/m1n1/m1n1.bin work/ctxr
        test -s work/ctxr/boot-ctxr-j713.bin.sha256
        cp work/ctxr/boot-ctxr-j713.bin $out/boot-ctxr.bin
        python3 ${scripts}/check-stage2.py --stage2 $out/boot-ctxr.bin \
          --aura ${aura}/lib/m1n1/m1n1.bin --require-board j713 > $out/stage2.json

        # Stage 1: the published release, told which Stage 2 to load, then
        # wrapped and padded for the M4 execute window.
        test -e ${aura}/share/aura/monitor-free
        tools=${aura}/share/aura/tools
        python3 $tools/fill_stage1_config.py --input ${aura}/share/aura/stage1/aura-raw.bin \
          --output work/stage1.bin --esp-partuuid ${espPartUuid} --stage2-path ${stage2Path}
        python3 $tools/macho_boot_object.py --execute-window work/stage1.bin $out/aura-stage1.macho
        cp $tools/enroll-stage1.sh $out/
        (cd $out && md5sum aura-stage1.macho boot-ctxr.bin > MD5SUMS && sha256sum aura-stage1.macho boot-ctxr.bin > SHA256SUMS)
      '';

  stage = pkgs.writeShellApplication {
    name = "stage-aurora-boot";
    runtimeInputs = [
      pkgs.coreutils
      pkgs.diffutils
      pkgs.gnused
      pkgs.gnutar
      inputs.aurora.packages.${pkgs.stdenv.hostPlatform.system}.aurora-stub-tools
    ];
    text = ''
      files=${bootFiles}
      recovery=${./recovery.sh}
      gravitySha256=986acb05decaec526921a13c93cab7d6dc7c3d8eedc31389ce9f8f23812fe513
    ''
    + builtins.readFile ./stage.sh;
  };

  menu = pkgs.runCommand "aurora-menu.sh" { } ''
    substitute ${./menu.sh} $out --replace-fail @espPartUuid@ ${espPartUuid}
  '';
  launcher = pkgs.writeShellApplication {
    name = "aurora-launcher";
    runtimeInputs = [
      pkgs.coreutils
      pkgs.diffutils
      pkgs.gnugrep
      inputs.aurora.packages.${pkgs.stdenv.hostPlatform.system}.aurora-stub-tools
    ];
    text = ''
      menu=${menu}
      launcher=${./launcher.sh}
    ''
    + builtins.readFile ./arm.sh;
  };
in
{
  imports = [ ./stage2.nix ];

  system.build = {
    auroraLauncher = launcher;
    auroraBoot = bootFiles;
    auroraStage = stage;
  };
}
