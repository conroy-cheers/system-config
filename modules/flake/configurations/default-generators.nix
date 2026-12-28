{
  lib,
  config,
  self,
  inputs,
  withSystem,
  ...
}:

let
  # HACK: doesn't get automatically overriden for some reason
  lib = config._module.args.lib;
  inherit (config.lib)
    and
    hasNixFiles
    hasDirectories
    extractDirectory
    ;

  # Global `pkgs` with flake's overlays and packages
  # See <../pkgs/default.nix>
  pkgsFor =
    {
      system,
      nixpkgs,
    }:
    (config.perSystem system).pkgs.${nixpkgs.variant};

  genUsers =
    configurationFiles:
    lib.pipe configurationFiles [
      # Enter `home` subdirectory, if it exists
      (cf: extractDirectory cf "home")
      # Filter out only the nix files, extracting their contents
      (lib.concatMapAttrs (
        file: value:
        lib.optionalAttrs (value._type == "nix") {
          ${lib.strings.removeSuffix ".nix" file} = value.content;
        }
      ))
    ];

  # HACK: `agenix-rekey`'s `nixosModules.default` module
  #       actually works everywhere where `(r)agenix` works
  agenix-module-for =
    host-type:
    { meta, ... }:
    {
      imports = [
        inputs.ragenix."${config.lib.kebabToCamel host-type}Modules".default
      ]
      ++ lib.optionals (meta.pubkey != null) [
        (import "${inputs.agenix-rekey}/modules/agenix-rekey.nix" inputs.nixpkgs)
        {
          age.rekey.hostPubkey = meta.pubkey;
        }
        (if host-type == "homeManager" then ./agenix-rekey/home.nix else ./agenix-rekey)
      ];
    };

  homeManagerModule =
    {
      meta,
      # NOTE: `{}` is default for normal systems
      #       set to module directly for `nixOnDroid`
      # FIXME: `nixOnDroid` module has to not be an attrset
      users ? { },
      extraModules ? [ ],
    }:
    {
      home-manager = {
        # Use same `pkgs` instance as system (i.e. carry over overlays)
        useGlobalPkgs = true;
        # Do not keep packages in ${HOME}
        useUserPackages = true;
        # Default import provided modules
        # Usually `builtins.attrValues config.flake.${config.auto.modules.moduleTypes."home-manager".modulesName}`
        sharedModules = extraModules ++ [
          (
            { lib, ... }:
            {
              _module.args.lib = lib.extend inputs.nix-lib-net.overlays.raw;
              # Home Manager's generated manpage currently drops the string
              # context from Nixpkgs module declaration paths.
              manual.manpages.enable = false;
            }
          )
        ];
        # Pass in `inputs` and `meta`
        extraSpecialArgs = {
          inherit inputs;
          inherit meta;
          # inherit lib;
        };
      }
      // (
        if builtins.isAttrs users then
          {
            # Not nixOnDroid
            inherit users;
          }
        else
          {
            # nixOnDroid
            config = users;
          }
      );
    };

  nixHomebrewModules = [
    (inputs.nix-homebrew.darwinModules.nix-homebrew)
    (
      { config, ... }:
      {
        homebrew.taps = builtins.attrNames config.nix-homebrew.taps;
      }
    )
  ];

  mkNixosHost =
    {
      meta,
      configuration,
      users,
      extraModules ? [ ],
      extraHomeModules ? [ ],
    }:
    inputs.nixpkgs.lib.nixosSystem {
      inherit (meta) system;
      pkgs = pkgsFor { inherit (meta) system nixpkgs; };

      modules = [
        # Main configuration
        configuration

        # Home Manager
        inputs.home-manager.nixosModules.home-manager
        (homeManagerModule {
          inherit meta users;
          extraModules = extraHomeModules;
        })

        # nix-topology
        inputs.nix-topology.nixosModules.default
        {
          topology.extractors.services.enable = false;
        }

        # Sane default `networking.hostName`
        {
          networking.hostName = lib.mkDefault meta.hostname;
        }
      ]
      ++ extraModules;

      specialArgs = {
        inherit inputs;
        inherit meta;
        inherit lib;
      };
    };

  mkNixOnDroidHost =
    {
      meta,
      configuration,
      homeConfiguration,
      extraModules ? [ ],
      extraHomeModules ? [ ],
    }:
    inputs.nix-on-droid.lib.nixOnDroidConfiguration {
      # NOTE: inferred by `pkgs.system`
      # inherit system;
      pkgs = pkgsFor { inherit (meta) system nixpkgs; };

      modules = [
        # Main configuration
        configuration
        # Home Manager
        (homeManagerModule {
          inherit meta;
          users = homeConfiguration;
          extraModules = extraHomeModules;
        })
        # UID and GUI
        {
          user = {
            inherit (meta)
              uid
              gid
              ;
          };
        }
      ]
      ++ extraModules;

      extraSpecialArgs = {
        inherit inputs;
        inherit meta;
        inherit lib;
      };

      home-manager-path = inputs.home-manager.outPath;
    };

  mkNixDarwinHost =
    {
      meta,
      configuration,
      users,
      extraModules ? [ ],
      extraHomeModules ? [ ],
    }:
    inputs.nix-darwin.lib.darwinSystem {
      inherit (meta) system;
      pkgs = pkgsFor { inherit (meta) system nixpkgs; };

      modules = [
        # Main configuration
        configuration
      ]
      ++ nixHomebrewModules
      ++ [
        # Home Manager
        inputs.home-manager.darwinModules.home-manager
        (homeManagerModule {
          inherit meta users;
          extraModules = extraHomeModules;
        })
      ]
      ++ extraModules;

      specialArgs = {
        inherit inputs;
        inherit meta;
        inherit lib;
      };
    };

  mkHomeManagerHost =
    {
      meta,
      configuration,
      extraModules ? [ ],
    }:
    inputs.home-manager.lib.homeManagerConfiguration {
      inherit (meta) system;
      pkgs = pkgsFor { inherit (meta) system nixpkgs; };

      modules = [
        configuration
        {
          # Home Manager's generated manpage currently drops the string
          # context from Nixpkgs module declaration paths.
          manual.manpages.enable = false;
        }
      ]
      ++ extraModules;

      extraSpecialArgs = {
        inherit inputs;
        inherit meta;
        inherit lib;
      };
    };

  mkOpenwrt =
    {
      meta,
      configuration,
      extraModules ? [ ],
    }:
    let
      evalHost =
        targetPkgs:
        let
          evaluated = lib.evalModules {
            modules = [
              "${inputs.dewclaw}/openwrt"
              {
                openwrt.${meta.hostname} = {
                  imports = [
                    {
                      _module.args = {
                        inherit inputs meta;
                      };
                    }
                  ]
                  ++ extraModules
                  ++ [
                    configuration
                  ];
                };
              }
            ];
            specialArgs = {
              pkgs = targetPkgs;
            };
          };
        in
        lib.asserts.checkAssertWarn evaluated.config.assertions evaluated.config.warnings
          evaluated.config.openwrt.${meta.hostname};

      pkgs = pkgsFor { inherit (meta) system nixpkgs; };
      hostCfg = evalHost pkgs;

      profiles = inputs.openwrt-imagebuilder.lib.profiles {
        inherit pkgs;
        inherit (meta) release;
      };
      firmware = inputs.openwrt-imagebuilder.lib.build (
        profiles.identifyProfile meta.profile
        // {
          inherit (hostCfg.firmware)
            packages
            disabledServices
            extraImageName
            rootFsPartSize
            ;
          files = hostCfg.build.firmwareFiles;
        }
      );

      sshOpts =
        extraConfig:
        lib.escapeShellArgs (
          lib.mapAttrsToList
            (
              arg: val:
              "-o${arg}=${
                if val == true then
                  "yes"
                else if val == false then
                  "no"
                else
                  toString val
              }"
            )
            (
              {
                User = hostCfg.deploy.user;
              }
              // hostCfg.deploy.sshConfig
              // extraConfig
            )
        );

      flash = pkgs.writeShellApplication {
        name = "flash-${meta.hostname}";
        runtimeInputs = [
          pkgs.coreutils
          pkgs.openssh
          pkgs.util-linux
        ];
        text = ''
          usage() {
            cat <<EOF
          usage: $(basename "$0") [options]
          Flash ${meta.hostname} (${meta.profile}, OpenWrt ${meta.release}) via sysupgrade.

          options:
            -h, --help                  Show this help
            -t, --target <host>         Override target host (default: ${hostCfg.deploy.host})
            -n, --clean                 Wipe overlay configuration (sysupgrade -n)
            -y, --yes                   Skip confirmation prompt
                --dry-run               Upload, verify sha256, and run sysupgrade -T only
                --no-host-key-checking  Disable SSH host key checking
          EOF
          }

          TARGET_HOST=${lib.escapeShellArg hostCfg.deploy.host}
          CLEAN=false
          ASSUME_YES=false
          DRY_RUN=false
          NO_HOST_KEY_CHECKING=false

          TEMP="$(getopt -o "ht:ny" -l "help,target:,clean,yes,dry-run,no-host-key-checking" -n "$0" -- "$@")"
          eval set -- "$TEMP"
          while true; do
            case "$1" in
              -h|--help) usage; exit 0 ;;
              -t|--target) TARGET_HOST="$2"; shift 2 ;;
              -n|--clean) CLEAN=true; shift ;;
              -y|--yes) ASSUME_YES=true; shift ;;
              --dry-run) DRY_RUN=true; shift ;;
              --no-host-key-checking) NO_HOST_KEY_CHECKING=true; shift ;;
              --) shift; break ;;
              *) echo "Unexpected argument: $1" >&2; exit 2 ;;
            esac
          done

          shopt -s nullglob
          images=(${firmware}/*-sysupgrade.bin ${firmware}/*-sysupgrade.img.gz)
          shopt -u nullglob
          if (( ''${#images[@]} != 1 )); then
            echo "Expected exactly 1 sysupgrade image in ${firmware}, found ''${#images[@]}:" >&2
            printf '  %s\n' "''${images[@]}" >&2
            exit 1
          fi
          IMAGE="''${images[0]}"
          LOCAL_SHA="$(sha256sum "$IMAGE" | awk '{print $1}')"

          SSH_EXTRA=()
          if $NO_HOST_KEY_CHECKING; then
            SSH_EXTRA=(-oStrictHostKeyChecking=no -oUserKnownHostsFile=/dev/null)
          fi

          run_ssh() {
            ssh ${sshOpts { }} "''${SSH_EXTRA[@]}" "$TARGET_HOST" "$@"
          }

          run_scp() {
            scp -Op ${sshOpts { }} "''${SSH_EXTRA[@]}" "$@"
          }

          echo "Image:  $(basename "$IMAGE")"
          echo "SHA256: $LOCAL_SHA"
          echo "Target: ${hostCfg.deploy.user}@$TARGET_HOST"
          if $CLEAN; then
            echo "Mode:   clean flash (sysupgrade -n; run deploy-${meta.hostname} after reboot)"
          else
            echo "Mode:   upgrade keeping overlay config (sysupgrade)"
          fi

          echo "Uploading image to $TARGET_HOST:/tmp/sysupgrade.bin ..."
          run_scp "$IMAGE" "$TARGET_HOST:/tmp/sysupgrade.bin"

          REMOTE_SHA="$(run_ssh 'sha256sum /tmp/sysupgrade.bin' | awk '{print $1}')"
          if [[ "$REMOTE_SHA" != "$LOCAL_SHA" ]]; then
            echo "SHA256 mismatch! local=$LOCAL_SHA remote=$REMOTE_SHA" >&2
            run_ssh 'rm -f /tmp/sysupgrade.bin' || true
            exit 1
          fi
          echo "SHA256 verified on target."

          echo "Validating image with sysupgrade -T ..."
          run_ssh 'sysupgrade -T /tmp/sysupgrade.bin'

          if $DRY_RUN; then
            echo "Dry run passed; removing /tmp/sysupgrade.bin."
            run_ssh 'rm -f /tmp/sysupgrade.bin'
            exit 0
          fi

          if ! $ASSUME_YES; then
            read -r -p "Proceed with flashing $TARGET_HOST? [y/N] " reply
            case "$reply" in
              [yY]|[yY][eE][sS]) ;;
              *)
                echo "Aborted; removing /tmp/sysupgrade.bin."
                run_ssh 'rm -f /tmp/sysupgrade.bin'
                exit 1
                ;;
            esac
          fi

          SYSUPGRADE_ARGS=()
          if $CLEAN; then
            SYSUPGRADE_ARGS+=(-n)
          fi

          echo "Starting sysupgrade (SSH will disconnect as the router reboots) ..."
          run_ssh "sysupgrade ''${SYSUPGRADE_ARGS[*]} /tmp/sysupgrade.bin" || true
        '';
      };
    in
    {
      config = hostCfg;
      inherit firmware flash;
      deploy = hostCfg.build.deploy;
      mkDeploy = targetPkgs: (evalHost targetPkgs).build.deploy;
    };
in
{
  auto.configurations.configurationTypes = lib.mkDefault {
    nixos = {
      predicate = (
        { meta, configurationFiles, ... }:
        and [
          meta.enable
          (hasNixFiles [ "configuration.nix" ] configurationFiles)
        ]
      );
      metaModule =
        { lib, metaModules, ... }:
        {
          imports = [
            metaModules.enable
            metaModules.system
            metaModules.hostname
            metaModules.nixpkgs
            metaModules.pubkey
            metaModules.deploy
            metaModules.gui
          ];
        };
      mkHost = (
        { meta, configurationFiles, ... }:
        mkNixosHost {
          inherit meta;
          configuration = configurationFiles."configuration.nix".content;
          users = genUsers configurationFiles;
          extraModules = builtins.attrValues config.flake.nixosModules ++ [
            (agenix-module-for "nixos")
            inputs.agenix-template.nixosModules.default
          ];
          extraHomeModules = builtins.attrValues config.flake.homeManagerModules ++ [
            (agenix-module-for "homeManager")
          ];
        }
      );
      mkDeployNode = (
        { meta, configuration }:
        {
          inherit (meta.deploy) hostname;
          profiles.system = meta.deploy // {
            # Hosts with strict boot-path validation can embed the activation
            # helpers in their toplevel instead of using a symlink-joined wrapper.
            path =
              configuration.config.system.build.deploy
                or (inputs.deploy-rs.lib.${meta.system}.activate."nixos" configuration);
          };
        }
      );
    };
    # nix-on-droid = {
    #   predicate = (
    #     { meta, configurationFiles, ... }:
    #     and [
    #       meta.enable
    #       (hasNixFiles [ "configuration.nix" "home.nix" ] configurationFiles)
    #     ]
    #   );
    #   metaModule =
    #     { lib, metaModules, ... }:
    #     {
    #       imports = [
    #         metaModules.enable
    #         metaModules.system
    #         metaModules.hostname
    #         metaModules.pubkey
    #         metaModules.deploy
    #       ];

    #       options =
    #         let
    #           inherit (lib)
    #             mkOption
    #             types
    #             ;
    #         in
    #         {
    #           uid = mkOption {
    #             type = types.ints.positive;
    #           };
    #           gid = mkOption {
    #             type = types.ints.positive;
    #           };
    #         };
    #     };
    #   mkHost = (
    #     { meta, configurationFiles, ... }:
    #     mkNixOnDroidHost {
    #       inherit meta;
    #       configuration = configurationFiles."configuration.nix".content;
    #       homeConfiguration = configurationFiles."home.nix".content;
    #       extraModules = builtins.attrValues config.flake.nixOnDroidModules;
    #       extraHomeModules = builtins.attrValues config.flake.homeManagerModules;
    #     }
    #   );
    #   mkDeployNode = (
    #     { meta, configuration }:
    #     {
    #       inherit (meta.deploy) hostname;
    #       profiles.system = meta.deploy // {
    #         path =
    #           inputs.deploy-rs.lib.${meta.system}.activate.custom configuration.activationPackage
    #             "${configuration.activationPackage}/activate";
    #       };
    #     }
    #   );
    # };
    nix-darwin = {
      hostsName = "darwinHosts";
      configurationsNameOld = "darwinConfigurations";
      configurationsNameNew = "darwin";
      predicate = (
        { meta, configurationFiles, ... }:
        and [
          meta.enable
          (hasNixFiles [ "configuration.nix" ] configurationFiles)
          (hasDirectories [ "home" ] configurationFiles)
        ]
      );
      metaModule =
        { lib, metaModules, ... }:
        {
          imports = [
            metaModules.enable
            metaModules.system
            metaModules.hostname
            metaModules.nixpkgs
            metaModules.pubkey
            metaModules.deploy
          ];
        };
      mkHost = (
        { meta, configurationFiles, ... }:
        mkNixDarwinHost {
          inherit meta;
          configuration = configurationFiles."configuration.nix".content;
          users = genUsers configurationFiles;
          extraModules = builtins.attrValues config.flake.darwinModules ++ [
            (agenix-module-for "darwin")
          ];
          extraHomeModules = builtins.attrValues config.flake.homeManagerModules ++ [
            (agenix-module-for "homeManager")
          ];
        }
      );
      mkDeployNode = (
        { meta, configuration }:
        {
          inherit (meta.deploy) hostname;
          profiles.system = meta.deploy // {
            path = inputs.deploy-rs.lib.${meta.system}.activate."darwin" configuration;
          };
        }
      );
    };
    home-manager = {
      hostsName = "homeHosts";
      configurationsNameOld = "homeConfigurations";
      configurationsNameNew = "home";
      predicate = (
        { meta, configurationFiles, ... }:
        and [
          meta.enable
          (hasNixFiles [ "home.nix" ] configurationFiles)
        ]
      );
      metaModule =
        { lib, metaModules, ... }:
        {
          imports = [
            metaModules.enable
            metaModules.system
            metaModules.hostname
            # metaModules.pubkey
          ];
        };
      mkHost = (
        { meta, configurationFiles, ... }:
        mkHomeManagerHost {
          inherit meta;
          configuration = configurationFiles."home.nix".content;
          extraModules = builtins.attrValues config.flake.homeManagerModules;
        }
      );
    };
    openwrt = {
      predicate = (
        { meta, configurationFiles, ... }:
        and [
          meta.enable
          (hasNixFiles [ "configuration.nix" ] configurationFiles)
        ]
      );
      metaModule =
        { lib, metaModules, ... }:
        {
          imports = [
            metaModules.enable
            metaModules.system
            metaModules.hostname
            metaModules.nixpkgs
            metaModules.pubkey
          ];

          options =
            let
              inherit (lib)
                mkOption
                types
                ;
            in
            {
              release = mkOption {
                type = types.str;
                description = "OpenWrt release version (must exist in openwrt-imagebuilder cache)";
              };
              profile = mkOption {
                type = types.str;
                description = "OpenWrt hardware profile name (e.g. glinet_gl-mt6000)";
              };
            };
        };
      mkHost = (
        { meta, configurationFiles, ... }:
        mkOpenwrt {
          inherit meta;
          configuration = configurationFiles."configuration.nix".content;
          extraModules = builtins.attrValues config.flake.openwrtModules;
        }
      );
    };
  };

  perSystem =
    { pkgs, system, ... }:
    let
      openwrtHosts = config.auto.configurations.configurationTypes.openwrt.result or { };
    in
    {
      apps = lib.concatMapAttrs (
        host:
        { configuration, meta, ... }:
        {
          "deploy-${host}" = {
            type = "app";
            program = "${configuration.mkDeploy pkgs.default}/bin/deploy-${meta.hostname}";
          };
        }
        // lib.optionalAttrs (system == meta.system) {
          "flash-${host}" = {
            type = "app";
            program = "${configuration.flash}/bin/flash-${meta.hostname}";
          };
        }
      ) openwrtHosts;
    };
}
