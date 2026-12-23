{
  lib,
  inputs,
  config,
  pkgs,
  ...
}:

let
  cfg = config.corncheese.wm;
  inherit (lib)
    mkEnableOption
    mkIf
    mkOption
    types
    ;

  hypr-pkgs = import inputs.hyprland.inputs.nixpkgs {
    system = pkgs.stdenv.hostPlatform.system;
  };

  hyprlandPackage = inputs.hyprland.packages.${pkgs.stdenv.hostPlatform.system}.default;
in
{
  imports = [
    ./sunshine.nix
    (import ./audio { inherit lib config pkgs; })
    (import ./common/wayland.nix { inherit lib config pkgs; })
    (import ./common/fonts.nix { inherit lib config pkgs; })
  ];

  options = {
    corncheese.wm = {
      enable = mkEnableOption "corncheese system window manager setup";
      audio = {
        enable = mkEnableOption "audio configuration";
        equalizer = {
          enable = mkEnableOption "AutoEQ headphone equalizer profile";
          defaultEnabled = mkOption {
            type = types.bool;
            default = true;
            description = lib.mdDoc ''
              Default runtime state for the MOTU M2 equalizer when no persisted
              user preference exists yet.
            '';
          };
        };
      };
      nvidia = mkEnableOption "special nvidia configuration";
      gaming = {
        enable = mkEnableOption "corncheese gaming configuration";
        steam.disableShaderRateLimiter = mkEnableOption ''
          aggressive Steam shader processing without Fossilize's
          pressure-based worker throttling
        '';
      };
    };
  };

  config = mkIf cfg.enable (
    lib.mkMerge [
      {
        environment.systemPackages = with pkgs; [
          brightnessctl
          seahorse
          file-roller
          gpu-screen-recorder-gtk
        ];

        hardware.graphics = lib.mkIf pkgs.stdenv.hostPlatform.isx86_64 {
          # Allow platform modules such as Gravity to supply their own Mesa.
          package = hypr-pkgs.mesa;
          package32 = hypr-pkgs.pkgsi686Linux.mesa;
        };

        fonts.fontconfig.enable = true;

        # Home Manager installs Hyprlock but cannot create its PAM service.
        security.pam.services.hyprlock = { };

        programs = {
          librepods.enable = true;

          chromium.extraOpts = {
            AllowSystemNotifications = true;
            BrowserThemeColor = lib.mkForce config.lib.stylix.colors.withHashtag.base0D;
          };

          hyprland = {
            enable = true;
            xwayland.enable = true;
            withUWSM = true;
            package = hyprlandPackage;
            portalPackage =
              inputs.hyprland.packages.${pkgs.stdenv.hostPlatform.system}.xdg-desktop-portal-hyprland;
          };

          # thunar file manager
          thunar = {
            enable = true;
            plugins = with pkgs; [
              thunar-archive-plugin
              thunar-volman
            ];
          };

          _1password.enable = true;
          _1password-gui = {
            enable = true;
            polkitPolicyOwners = [ "conroy" ];
          };

          gpu-screen-recorder.enable = true;
        };

        users.groups.librepods.members = lib.attrNames (
          lib.filterAttrs (_: user: user.isNormalUser) config.users.users
        );

        systemd.user.services.librepods = {
          description = "LibrePods AirPods integration";
          wantedBy = [ "graphical-session.target" ];
          after = [ "graphical-session.target" ];
          partOf = [ "graphical-session.target" ];
          unitConfig.ConditionGroup = "librepods";
          path = [ pkgs.bluez ];
          serviceConfig = {
            ExecStart = "${config.security.wrapperDir}/librepods --hide";
            Restart = "on-failure";
            RestartSec = 5;
          };
        };

        # greetd can launch the desktop as its default session, which logind
        # classes as "greeter". WirePlumber's seat check may then never see an
        # active user session, leaving Bluetooth audio unavailable.
        services.pipewire.wireplumber.extraConfig."50-bluez-no-seat-monitoring" = {
          "wireplumber.profiles".main."monitor.bluez.seat-monitoring" = "disabled";
        };

        services.gvfs.enable = true;
        services.tumbler.enable = true;
        services.upower.enable = true;

        # For home-manager xdg portal config
        environment.pathsToLink = [
          "/share/xdg-desktop-portal"
          "/share/applications"
        ];

        xdg.portal = {
          enable = true;
          xdgOpenUsePortal = true;
          config = {
            common.default = [ "gtk" ];
            hyprland.default = [ "hyprland" ];
          };
          extraPortals = [ pkgs.xdg-desktop-portal-gtk ];
        };

        services.gnome.gnome-keyring.enable = true;
        security.pam.services.greetd.enableGnomeKeyring = true;

      }
      (lib.mkIf cfg.gaming.enable {
        programs.steam = lib.mkIf pkgs.stdenv.hostPlatform.isx86_64 {
          enable = true;
          protontricks.enable = true;
          gamescopeSession.enable = true;
          package = pkgs.steam.override {
            extraEnv = lib.optionalAttrs cfg.gaming.steam.disableShaderRateLimiter {
              FOSSILIZE_DISABLE_RATE_LIMITER = "1";
            };
            extraPkgs =
              pkgs': with pkgs'; [
                libxcursor
                libxi
                libxinerama
                libxscrnsaver
                libpng
                libpulseaudio
                libvorbis
                stdenv.cc.cc.lib # Provides libstdc++.so.6
                libkrb5
                keyutils
                # Add other libraries as needed
              ];
          };
        };
        programs.gamescope.enable = true;
        programs.gamemode.enable = true;
        environment.systemPackages =
          with pkgs;
          [
            prismlauncher
          ]
          ++ lib.optionals pkgs.stdenv.hostPlatform.isx86_64 [
            (heroic.override {
              extraPkgs =
                pkgs': with pkgs'; [
                  gamescope
                  gamemode
                ];
            })
            steamtinkerlaunch
          ];
      })
    ]
  );
}
