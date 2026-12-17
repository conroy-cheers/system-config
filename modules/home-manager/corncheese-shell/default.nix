{
  inputs,
  lib,
  pkgs,
  config,
  osConfig ? null,
  ...
}:

let
  cfg = config.corncheese.shell;
  useStylixTheme =
    pkgs.stdenv.hostPlatform.isLinux && config.corncheese.wm.enable && config.corncheese.theming.enable;
  rebuildScript =
    let
      inherit (pkgs.stdenv.hostPlatform)
        isx86_64
        isAarch64
        isLinux
        isDarwin
        ;
      flakeRef = if cfg.hostname != null then "${cfg.flakePath}#${cfg.hostname}" else "${cfg.flakePath}";
      rebuildCommand =
        if isLinux && (isx86_64 || (osConfig != null && osConfig ? system.nixos)) then
          ''
            if [ "$(id -u)" -eq 0 ]; then
              nixos-rebuild --log-format internal-json -v --flake "$flake_ref" "$action" "$@"
              return
            fi

            if sudo -n true 2>/dev/null; then
              sudo -n nixos-rebuild --log-format internal-json -v --flake "$flake_ref" "$action" "$@"
              return
            fi

            if [[ -t 0 ]]; then
              sudo nixos-rebuild --log-format internal-json -v --flake "$flake_ref" "$action" "$@"
              return
            fi

            echo "rebuild: sudo requires a terminal on this host" >&2
            exit 1
          ''
        else if isDarwin then
          ''
            if [ "$(id -u)" -eq 0 ]; then
              darwin-rebuild --log-format internal-json -v --flake "$flake_ref" "$action" "$@"
              return
            fi

            if sudo -n true 2>/dev/null; then
              sudo -n darwin-rebuild --log-format internal-json -v --flake "$flake_ref" "$action" "$@"
              return
            fi

            if [[ -t 0 ]]; then
              sudo darwin-rebuild --log-format internal-json -v --flake "$flake_ref" "$action" "$@"
              return
            fi

            echo "rebuild: sudo requires a terminal on this host" >&2
            exit 1
          ''
        else if isAarch64 then
          ''
            nix-on-droid --flake "$flake_ref" "$action" "$@"
          ''
        else
          ''
            home-manager --log-format internal-json -v --flake "$flake_ref" "$action" "$@"
          '';
    in
    pkgs.writeShellScriptBin "rebuild" ''
      set -euo pipefail

      flake_ref=${lib.escapeShellArg flakeRef}
      action=''${1:-switch}
      if (($# > 0)); then
        shift
      fi

      run_rebuild() {
        ${rebuildCommand}
      }

      run_rebuild "$@" |& ${lib.getExe pkgs.nix-output-monitor} ${
        lib.optionalString (
          isDarwin || !isAarch64 || (osConfig != null && osConfig ? system.nixos)
        ) "--json"
      }
    '';

  nixDirenvPackage = pkgs.nix-direnv.overrideAttrs (oldAttrs: {
    preFixup = ''
      substituteInPlace "$out/share/nix-direnv/direnvrc" \
        --replace-fail '    ["NIX_BUILD_TOP"]=''${NIX_BUILD_TOP:-__UNSET__}' '    ["NIX_BUILD_TOP"]=''${NIX_BUILD_TOP:-__UNSET__}
          ["NIX_ATTRS_JSON_FILE"]=''${NIX_ATTRS_JSON_FILE:-__UNSET__}
          ["NIX_ATTRS_SH_FILE"]=''${NIX_ATTRS_SH_FILE:-__UNSET__}'
    ''
    + (oldAttrs.preFixup or "");
  });

  tinymuxContractTest = pkgs.runCommand "tinymux_contract.py" { } ''
    substitute ${inputs.tinymux}/tests/spec/tinymux_contract.py "$out" \
      --replace-fail \
        $'            session.wait_for_after(b"TINYMUX_E2E_COMMAND_COMPLETED", submitted_start, timeout=10.0)\n\n            session.write(b"\\x04")' \
        $'            session.wait_for_after(b"TINYMUX_E2E_COMMAND_COMPLETED", submitted_start, timeout=10.0)\n            after_completed = len(session.output)\n            session.wait_for_after(b"E2E_PROMPT>", after_completed, timeout=10.0)\n            session.drain_until_idle(idle=0.2, timeout=5.0)\n\n            session.write(b"\\x04")'
  '';

  tinymuxPackage = (pkgs.callPackage "${inputs.tinymux}/package.nix" { }).overrideAttrs (oldAttrs: {
    # Wait for Fish 4.9.3 to return to E2E_PROMPT> before sending Ctrl-D.
    checkPhase =
      let
        origScript = "${builtins.path {
          path = inputs.tinymux + "/tests/spec/tinymux_contract.py";
          name = "tinymux_contract.py";
        }}";
        patched = builtins.replaceStrings [ origScript ] [ "${tinymuxContractTest}" ] oldAttrs.checkPhase;
      in
      assert patched != oldAttrs.checkPhase;
      patched;
  });

  inherit (lib)
    mkEnableOption
    mkOption
    types
    mkIf
    optionals
    optionalString
    mkMerge
    ;

  shellAliases = {
    # cp = "${pkgs.fcp}/bin/fcp";
    rebuild = "${rebuildScript}/bin/rebuild";
  };
in
{
  imports = [
    inputs.direnv-instant.homeModules.direnv-instant
    inputs.tinymux.homeManagerModules.default
    ./fastfetch.nix
  ];

  options = {
    corncheese.shell = {
      enable = mkEnableOption "corncheese shell setup";
      username = mkOption {
        description = "Username to be used (for prompt)";
        type = types.str;
        default = "${config.home.username}";
      };
      hostname = mkOption {
        description = "Hostname to be used (for `rebuild`)";
        type = types.nullOr types.str;
        default = null;
      };
      shells = mkOption {
        description = "Shells to be configured (first one is used for $SHELL)";
        type = lib.pipe [ "nushell" "zsh" "fish" ] [ types.enum types.listOf ];
        default = [
          "zsh"
        ];
      };
      starship = mkOption {
        description = "Use starship prompt";
        type = types.bool;
        default = false;
      };
      p10k = mkOption {
        description = "Use powerlevel10k";
        type = types.bool;
        default = true;
      };
      atuin = {
        enable = mkEnableOption "atuin history search" // {
          default = true;
        };
        sync = mkEnableOption "syncing atuin history to corncheese server";
        key = mkOption {
          type = with types; str;
          description = "Runtime path of decrypted Atuin sync key";
        };
      };
      direnv = mkOption {
        description = "Integrate with direnv";
        type = types.bool;
        default = true;
      };
      zoxide = mkOption {
        description = "Integrate with zoxide";
        type = types.bool;
        default = true;
      };
      bat = mkEnableOption "bat (instead of cat)" // {
        default = true;
      };
      autosuggestions = mkEnableOption "zsh-autosuggestions" // {
        default = true;
      };
      flakePath = mkOption {
        description = "Flake path (for `rebuild`)";
        type = types.str;
        default = "${config.xdg.configHome}/system-config";
      };
    };
  };

  config = mkMerge [
    { }
    (mkIf cfg.enable {
      home.packages =
        with pkgs;
        builtins.concatLists [
          (optionals pkgs.stdenv.hostPlatform.isLinux [
            psmisc
          ])
          [ rebuildScript ]
          (builtins.map (lib.flip builtins.getAttr pkgs) cfg.shells)
          (optionals cfg.starship [ starship ])
          (optionals cfg.p10k [ zsh-powerlevel10k ])
          # (optionals cfg.direnv [ direnv ])
          (optionals cfg.zoxide [ zoxide ])
        ];

      xdg = {
        enable = true;
        configFile."atuin/themes/stylix.toml" = lib.mkIf (cfg.atuin.enable && useStylixTheme) {
          text = with config.lib.stylix.colors.withHashtag; ''
            [theme]
            name = "stylix"
            parent = "default"

            [colors]
            AlertInfo = "${base0B}"
            AlertWarn = "${base0A}"
            AlertError = "${base08}"
            Annotation = "${base03}"
            Guidance = "${base0C}"
            Important = "${base0E}"
            Title = "${base0D}"
            Muted = "${base04}"
          '';
        };
      };

      # Direnv
      programs.direnv-instant = {
        enable = true;
        enableBashIntegration = builtins.elem "bash" cfg.shells;
        enableFishIntegration = builtins.elem "fish" cfg.shells;
        enableNushellIntegration = builtins.elem "nushell" cfg.shells;
        enableZshIntegration = builtins.elem "zsh" cfg.shells;
        settings = {
          mux_delay = 0;
          kitty_launch_args = [
            "--location"
            "hsplit"
            "--keep-focus"
            "--self"
          ];
        };
      };
      programs.tinymux = {
        enable = lib.mkDefault true;
        package = lib.mkDefault tinymuxPackage;
        session = {
          enable = lib.mkDefault (builtins.elem "fish" cfg.shells);
          shells = lib.mkDefault [ "fish" ];
        };
      };
      programs.direnv = mkIf cfg.direnv {
        enable = true;

        # direnv-instant replaces all shell hooks
        enableNushellIntegration = false;
        enableZshIntegration = false;
        enableFishIntegration = false;

        nix-direnv = {
          enable = true;
          package = nixDirenvPackage;
        };
      };

      # Atuin
      programs.atuin = mkIf cfg.atuin.enable {
        enable = true;

        enableNushellIntegration = builtins.elem "nushell" cfg.shells;
        enableZshIntegration = builtins.elem "zsh" cfg.shells;
        enableFishIntegration = builtins.elem "fish" cfg.shells;

        daemon.enable = true;

        settings = mkMerge [
          {
            enter_accept = true;
            inline_height = 20;
            dialect = "uk";
          }
          (mkIf useStylixTheme {
            theme = {
              name = "stylix";
            };
          })
          (mkIf cfg.atuin.sync {
            auto_sync = true;
            sync_frequency = "5m";
            sync_address = "https://atuin.corncheese.org";
            key_path = cfg.atuin.key;
          })
        ];
      };

      # Bat
      programs.bat = mkIf cfg.bat {
        enable = true;
        extraPackages = with pkgs.bat-extras; [
          batman
          batgrep
        ];
      };

      # Starship
      programs.starship = mkIf cfg.starship {
        enable = true;
        package = pkgs.starship;
        settings = import ./starship.nix { inherit lib; };

        enableFishIntegration = builtins.elem "fish" cfg.shells;
      };

      # Zoxide
      programs.zoxide = mkIf cfg.zoxide {
        enable = true;

        package = pkgs.zoxide;

        enableNushellIntegration = builtins.elem "nushell" cfg.shells;
        enableZshIntegration = builtins.elem "zsh" cfg.shells;
        enableFishIntegration = builtins.elem "fish" cfg.shells;
      };

      # GnuPG
      services.gpg-agent = {
        enableNushellIntegration = builtins.elem "nushell" cfg.shells;
        enableZshIntegration = builtins.elem "zsh" cfg.shells;
        enableFishIntegration = builtins.elem "fish" cfg.shells;
      };

      # Shell
      home.sessionVariables = {
        SHELL =
          let
            shellPackage = builtins.getAttr (builtins.head cfg.shells) pkgs;
          in
          "${shellPackage}/${shellPackage.shellPath}";
      };

      # Nushell
      programs.nushell = mkMerge [
        (mkIf (builtins.elem "nushell" cfg.shells) {
          enable = true;

          package = pkgs.nushell;

          configFile.source = ./nushell/config.nu;
          envFile.source = ./nushell/env.nu;
          loginFile.source = ./nushell/login.nu;

          inherit shellAliases;

          environmentVariables = { };
        })
      ];

      # Zsh
      home.file = {
        ".config/zsh/.p10k.zsh" = mkIf (builtins.elem "zsh" cfg.shells && cfg.p10k) {
          text = builtins.readFile ./p10k.zsh;
        };
      };
      programs.fish = mkIf (builtins.elem "fish" cfg.shells) {
        enable = true;
        package = pkgs.fish;
        interactiveShellInit = mkIf cfg.direnv ''
          # Erase direnv's vendor fish hooks — direnv-instant replaces them.
          # The vendor_conf.d/direnv.fish registers these before config.fish runs.
          functions -e __direnv_export_eval __direnv_export_eval_2 __direnv_cd_hook
        '';

        shellAliases = shellAliases // {
          ls = "${pkgs.lsd}/bin/lsd";
          mkdir = "mkdir -vp";
        };

        plugins =
          with pkgs.fishPlugins;
          let
            mkFishPlugin = pkg: {
              name = lib.getName pkg;
              inherit (pkg) src;
            };
          in
          [
            (mkFishPlugin fish-you-should-use)
            (mkFishPlugin bang-bang)
            {
              name = "fish-bat";
              src = pkgs.fetchFromGitHub {
                owner = "givensuman";
                repo = "fish-bat";
                rev = "db44ed58ea0c593b6809ab335f42e59bdafa31d9";
                hash = "sha256-yjeDzlv0J+ss9jbaM9hfQuFJhusKTlI5kXd6D9Gc9Ww=";
              };
            }
          ];
      };
      programs.zsh = mkIf (builtins.elem "zsh" cfg.shells) (
        let
          dotDir = "${config.xdg.configHome}/zsh";
        in
        {
          enable = true;
          package = pkgs.zsh;

          enableCompletion = true;

          inherit dotDir;

          shellAliases =
            shellAliases
            // {
              ls = "${pkgs.lsd}/bin/lsd";
              mkdir = "mkdir -vp";
              sudo = "sudo ";
            }
            // lib.optionalAttrs cfg.bat { man = "batman"; };

          history = {
            size = 5000;
            path = "${config.xdg.dataHome}/zsh/history";
          };

          initContent = lib.mkMerge [
            ''
              function take() {
                mkdir -p "''${@}" && cd "''${@}"
              }
            ''
            (optionalString cfg.p10k ''
              source ${pkgs.zsh-powerlevel10k}/share/zsh-powerlevel10k/powerlevel10k.zsh-theme  
              test -f ${dotDir}/.p10k.zsh && source ${dotDir}/.p10k.zsh
            '')
            # (lib.mkBefore ''
            #   # Prevent macOS updates from destroying nix
            #   if [ -e "/nix/var/nix/profiles/default/etc/profile.d/nix-daemon.sh" ] && [ "''${SHLVL}" -eq 1 ]; then
            #     source "/nix/var/nix/profiles/default/etc/profile.d/nix-daemon.sh"
            #   fi
            # '')
            ''
              bind '^[[1;3D' backward-word  # Alt + Left
              bind '^[[1;3C' forward-word   # Alt + Right
            ''
          ];

          plugins = [
            {
              name = "zsh-nix-shell";
              file = "nix-shell.plugin.zsh";
              src = pkgs.fetchFromGitHub {
                owner = "chisui";
                repo = "zsh-nix-shell";
                rev = "v0.8.0";
                hash = "sha256-Z6EYQdasvpl1P78poj9efnnLj7QQg13Me8x1Ryyw+dM=";
              };
            }
            {
              name = "fast-syntax-highlighting";
              file = "fast-syntax-highlighting.plugin.zsh";
              src = pkgs.fetchFromGitHub {
                owner = "zdharma-continuum";
                repo = "fast-syntax-highlighting";
                rev = "cf318e06a9b7c9f2219d78f41b46fa6e06011fd9";
                hash = "sha256-RVX9ZSzjBW3LpFs2W86lKI6vtcvDWP6EPxzeTcRZua4=";
              };
            }
            (mkIf cfg.autosuggestions {
              name = "zsh-autosuggestions";
              file = "zsh-autosuggestions.plugin.zsh";
              src = pkgs.fetchFromGitHub {
                owner = "zsh-users";
                repo = "zsh-autosuggestions";
                rev = "c3d4e576c9c86eac62884bd47c01f6faed043fc5";
                hash = "sha256-B+Kz3B7d97CM/3ztpQyVkE6EfMipVF8Y4HJNfSRXHtU=";
              };
            })
            (mkIf cfg.bat {
              name = "zsh-bat";
              file = "zsh-bat.plugin.zsh";
              src = pkgs.fetchFromGitHub {
                owner = "fdellwing";
                repo = "zsh-bat";
                rev = "c47f2de99d0c4c778e9de56ac8e527ddfd9b02e2";
                hash = "sha256-7TL47mX3eUEPbfK8urpw0RzEubGF2x00oIpRKR1W43k=";
              };
            })
            (mkIf cfg.p10k {
              name = "powerlevel10k";
              file = "share/zsh-powerlevel10k/powerlevel10k.zsh-theme";
              src = pkgs.zsh-powerlevel10k;
            })
          ];
        }
      );
    })
  ];

  meta = {
  };
}
