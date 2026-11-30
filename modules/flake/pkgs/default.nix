{
  inputs,
  self,
  lib,
  config,
  ...
}:

{
  imports = [
    (
      {
        lib,
        flake-parts-lib,
        ...
      }:
      flake-parts-lib.mkTransposedPerSystemModule {
        name = "pkgs";
        file = ./default.nix;
        option = lib.mkOption {
          type = lib.types.unspecified;
        };
      }
    )
  ];

  options.flakePackageProviders = lib.mkOption {
    type = lib.types.lazyAttrsOf (lib.types.functionTo lib.types.unspecified);
    default = { };
    description = ''
      Package providers for pkgs.flakePackages.<input>. Each function receives
      the configured host package set and returns that input's package set.
    '';
  };

  config.flakePackageProviders = import ./flake-packages.nix { inherit inputs; };

  config.perSystem =
    {
      pkgs,
      system,
      ...
    }:
    {
      _module.args.pkgs =
        let
          overlays = lib.concatLists [
            # NOTE: packages from flake outputs
            [
              (_: _: (config.perSystem system).packages)
              # (_: _: self.packages.${system})
            ]

            # NOTE: overlays from flake outputs
            (lib.attrValues self.overlays)

            # NOTE: overlays from flake inputs
            [
              (final: _: {
                flakePackages = lib.mapAttrs (_: provider: provider final) config.flakePackageProviders;
              })
              inputs.nur.overlays.default
              inputs.neovim-nightly-overlay.overlays.default
              inputs.zig-overlay.overlays.default
              inputs.nix-topology.overlays.default
              inputs.wired.overlays.default
              inputs.affinity.overlays.default
              # NOTE: nix-on-droid overlay (needed for `proot`)
              inputs.nix-on-droid.overlays.default
              # inputs.nix-lib-net.overlays.default
            ]
          ];

          mkPkgs =
            config:
            import inputs.nixpkgs {
              inherit system;
              overlays = overlays ++ [
                (_: _: {
                  # NOTE: `nixpkgs-stable` -> `pkgs.nixpkgs.stable.*`
                  nixpkgs = lib.pipe inputs [
                    (lib.concatMapAttrs (
                      name: input:
                      if lib.hasPrefix "nixpkgs-" name then
                        {
                          ${lib.removePrefix "nixpkgs-" name} = import input {
                            inherit system;
                            inherit overlays;
                          };
                        }
                      else
                        {
                        }
                    ))
                  ];
                })
              ];
              inherit config;
            };
        in
        mkPkgs { }
        // {
          default = mkPkgs { allowUnfree = true; };
          withCuda = mkPkgs {
            allowUnfree = true;
            cudaSupport = true;
          };
          withCuda86 = mkPkgs {
            allowUnfree = true;
            cudaSupport = true;
            cudaCapabilities = [ "8.6" ];
          };
          withCuda60 = mkPkgs {
            allowUnfree = true;
            allowUnsupportedSystem = true;
            cudaSupport = true;
            cudaCapabilities = [ "6.0" ];
            cudaForwardCompat = false;
            # `sleet`'s encrypted Mautrix-Meta bridge still requires libolm.
            # Remove this when the upstream package no longer depends on it.
            permittedInsecurePackages = [ "olm-3.2.16" ];
          };
          withRocm = mkPkgs {
            allowUnfree = true;
            rocmSupport = true;
          };
        };

      # NOTE: Export this custom `pkgs` instance
      inherit pkgs;
    };
}
