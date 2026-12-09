{ inputs, ... }:

final: prev: {
  lib = prev.lib // {
    maintainers = prev.lib.maintainers // {
      conroy-cheers = {
        name = "Conroy Cheers";
        email = "conroy@corncheese.org";
        github = "conroy-cheers";
        githubId = "9310662";
        keys = [
          {
            # fingerprint = "8A29 0250 C775 7813 1DD1  DC57 7275 0ABE E181 26D0";
          }
        ];
      };
    };
  };

  nix-monitored = inputs.nix-monitored.packages.${prev.stdenv.hostPlatform.system}.default.override {
    nix = final.nix;
    nix-output-monitor = final.nix-output-monitor;
  };

  ceph = prev.ceph.overrideAttrs (oldAttrs: {
    postPatch = (oldAttrs.postPatch or "") + ''
      # Both QAT autogen.sh scripts have license headers before their shebangs.
      substituteInPlace cmake/modules/BuildQAT{,zip}.cmake \
        --replace-fail 'CONFIGURE_COMMAND ./autogen.sh' \
          'CONFIGURE_COMMAND ${prev.runtimeShell} ./autogen.sh'
    '';
  });

  libfabric = prev.libfabric.overrideAttrs (
    oldAttrs:
    let
      inherit (final) cudaPackages;
      # CUDA 12.x ships crt/host_config.h (included by cuda_runtime.h) in
      # cuda_nvcc; nixpkgs' libfabric only adds cuda_cudart, which carries it
      # via cuda_crt on newer CUDA. Without it, configure fails to find
      # cuda_runtime.h on our pinned cudaPackages_12_8.
      needsCrtHeaders =
        (prev.config.cudaSupport or false) && !(cudaPackages.cuda_crt.meta.available or false);
    in
    prev.lib.optionalAttrs needsCrtHeaders {
      env = (oldAttrs.env or { }) // {
        NIX_CFLAGS_COMPILE = toString [
          (oldAttrs.env.NIX_CFLAGS_COMPILE or "")
          "-isystem ${prev.lib.getInclude cudaPackages.cuda_nvcc}/include"
        ];
      };
    }
  );

  pywal16 = prev.pywal16.overrideAttrs (oldAttrs: {
    # The Python wrapper hook now preserves array argument boundaries.
    makeWrapperArgs = prev.lib.concatMap (prev.lib.splitString " ") oldAttrs.makeWrapperArgs;
  });

  audacity = prev.audacity.overrideAttrs (oldAttrs: {
    # Avoid a collision with Qt 6.12's generated QML validation Type.
    patches = (oldAttrs.patches or [ ]) ++ [ ./audacity-extension-type.patch ];
  });

  klipper-firmware = prev.klipper-firmware.overrideAttrs (oldAttrs: {
    postPatch = (oldAttrs.postPatch or "") + ''
      echo "${oldAttrs.version}-NixOS" > klippy/.version
      python3 - <<'PY'
      from pathlib import Path

      path = Path("scripts/buildcommands.py")
      text = path.read_text()
      old = """    if not version:
              cleanbuild = False
              version = file_version()
              if not version:
                  version = "?"
      """
      new = """    if not version:
              version = file_version()
              if not version:
                  version = "?"
                  cleanbuild = False
      """
      if old not in text:
          raise RuntimeError("Klipper buildcommands.py version fallback changed")
      path.write_text(text.replace(old, new))
      PY
    '';
  });

  nixVersions = prev.nixVersions // {
    monitored = final.lib.concatMapAttrs (
      version: package:
      let
        eval = builtins.tryEval package;
      in
      final.lib.optionalAttrs
        (
          eval.success
          && final.lib.and (final.lib.all (prefix: !final.lib.hasPrefix prefix version)
            # TODO: smarter filtering of deprecated and non-packages
            [
              "nix_2_4"
              "nix_2_5"
              "nix_2_6"
              "nix_2_7"
              "nix_2_8"
              "nix_2_9"
              "nix_2_10"
              "nix_2_11"
              "nix_2_12"
              "nix_2_13"
              "nix_2_14"
              "nix_2_15"
              "nix_2_16"
              "nix_2_17"
              "nix_2_18"
              "nix_2_19"
              "nix_2_20"
              "nix_2_21"
              "nix_2_22"
              "nix_2_23"
              "unstable"
            ]
          ) (final.lib.isDerivation eval.value)
        )
        {
          # NOTE: `lib.getBin` is needed, otherwise the `-dev` output is chosen
          "${version}" = final.lib.getBin (
            inputs.nix-monitored.packages.${final.stdenv.hostPlatform.system}.default.override {
              nix = eval.value;
              nix-output-monitor = final.nix-output-monitor;
            }
          );
        }
    ) prev.nixVersions;
  };

  river = prev.river.overrideAttrs (oldAttrs: rec {
    xwaylandSupport = true;
  });

  discord = prev.discord.override {
    withOpenASAR = true;
    withVencord = true;
  };

  prismlauncher = prev.prismlauncher.overrideAttrs (oldAttrs: {
    patches = (oldAttrs.patches or [ ]) ++ [ ./offline-mode-prism-launcher.diff ];
  });

}
