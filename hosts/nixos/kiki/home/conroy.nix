{
  inputs,
  lib,
  pkgs,
  ...
}:
let
  notifd = inputs.astal.packages.${pkgs.stdenv.hostPlatform.system}.notifd;
  chatgpt = webviewPort: {
    package = inputs.nixpkgs.legacyPackages.${pkgs.stdenv.hostPlatform.system}.codex;
    desktop = {
      enable = true;
      inherit webviewPort;
    };
  };
  bind = key: command: {
    _args = [
      key
      (lib.generators.mkLuaInline "hl.dsp.exec_cmd(${builtins.toJSON command})")
    ];
  };
  internalDisplay = {
    output = "eDP-1";
    bitdepth = 10;
    cm = "dp3"; # The built-in Display P3 panel exposes no EDID primaries.
    mode = "preferred";
    position = "auto";
    scale = 4.0 / 3.0; # 2560×1664 → 1920×1248
  };
  lidBind = state: action: {
    _args = [
      "switch:${state}:Apple SMC power/lid events"
      (lib.generators.mkLuaInline "function() ${action} end")
      { locked = true; }
    ];
  };
in
{
  home = {
    packages = with pkgs; [
      audacity
      gparted
      pciutils
      usbutils
      rofi
    ];
    username = "conroy";
    homeDirectory = "/home/conroy";
    stateVersion = "26.11";
  };
  age.rekey.hostPubkey = lib.mkForce "ssh-ed25519 AAAAC3NzaC1lZDI1NTE5AAAAIMsm/YaNWiE3OyHHGRaJ14wX4hdaXVHAPxlsVgbs8sC9 conroy@kiki-linux";
  andromeda.development.enable = true;
  corncheese = {
    development = {
      enable = true;
      electronics.enable = true;
      mechanical.enable = true;
      vscode.enable = true;
      ssh = {
        enable = true;
        onePassword = true;
      };
      photo.enable = true;
    };
    desktop = {
      enable = true;
      chromium.enable = true;
      firefox.enable = true;
      element.enable = true;
      mail.enable = true;
    };
    silakka54 = {
      enable = true;
      sound.enable = false;
    };
    wm = {
      # Count lighter fingers in multi-touch gestures while keeping the edge guard.
      environment.LIBINPUT_PALM_FIRM = "5";
      enable = true;
      notch = true;
      enableFancyEffects = true;
      keyboardLayerViewer.enable = true;
      hyprpaper.enable = true;
    };
    theming = {
      enable = true;
      theme = "catppuccin";
    };
    shell = {
      enable = true;
      starship = true;
      p10k = false;
      direnv = true;
      zoxide = true;
      atuin.sync = true;
      shells = [ "fish" ];
    };
  };

  services.udiskie.enable = true;
  services.gpg-agent = {
    enable = true;
    defaultCacheTtl = 1800;
  };

  programs.gpg.enable = true;
  programs.vifm.enable = true;
  programs.ripgrep.enable = true;
  programs.btop.enable = true;
  programs.cava.enable = true;
  programs.neovim = {
    enable = true;
    defaultEditor = true;
    withPython3 = true;
    withRuby = true;
  };

  programs.colorshell.enable = true;
  # Touch ID; see ../secure-enclave.nix. The patch adds the last two messages.
  programs.hyprlock = {
    package = pkgs.hyprlock.overrideAttrs (old: {
      patches = (old.patches or [ ]) ++ [ ../hyprlock-fingerprint-status.patch ];
    });
    settings.auth.fingerprint = {
      enabled = true;
      ready_message = "󰈷  Touch ID or password";
      present_message = "󰈷  Checking…";
      retry_message = "󰈷  Not recognised. Try again";
      password_message = "󰌾  Enter your password to turn on Touch ID";
    };
  };

  # Decode video on the Apple Video Decoder. nixpkgs builds aarch64 Chromium with
  # its V4L2 decoder, which upstream leaves off. Only the last --enable-features
  # counts, so repeat the one from the nixpkgs wrapper.
  programs.chromium.commandLineArgs = [
    "--enable-features=AcceleratedVideoDecoder,WaylandWindowDecorations"
  ];
  programs.mpv.config.hwdec = "auto-safe";

  programs.chatgpt = {
    enable = true;
    profiles.default = chatgpt 5175;
    profiles.andromeda = chatgpt 5176;
  };
  # hid-apple translates the M4 function row. The shared desktop already
  # handles display brightness and volume, and Fn restores F1–F12.
  wayland.windowManager.hyprland.settings.bind = [
    (bind "XF86LaunchA" "rofi -show window")
    (bind "XF86Search" "colorshell runner")
    (bind "XF86AudioMicMute" "wpctl set-mute @DEFAULT_AUDIO_SOURCE@ toggle")
    (bind "XF86Sleep" "${notifd}/bin/astal-notifd dnd --toggle")
    (bind "XF86AudioPrev" "colorshell media previous")
    (bind "XF86AudioPlay" "colorshell media play-pause")
    (bind "XF86AudioNext" "colorshell media next")
    (bind "XF86AudioMute" "wpctl set-mute @DEFAULT_AUDIO_SINK@ toggle")
    # Logind suspends on lid close unless an external display is connected.
    # Then move everything to that display while the lid is closed.
    (lidBind "on" ''if #hl.get_monitors() > 1 then hl.monitor({ output = "eDP-1", disabled = true }) end'')
    (lidBind "off" "hl.monitor(${lib.generators.toLua { } internalDisplay})")
  ];
  # Longer travel under the fingers, with a softer finish on release.
  wayland.windowManager.hyprland.settings.config.gestures = {
    workspace_swipe_distance = lib.mkForce 400;
    workspace_swipe_cancel_ratio = 0.35;
    workspace_swipe_min_speed_to_force = 15;
  };
  wayland.windowManager.hyprland.settings.curve = [
    {
      _args = [
        "workspaceGlide"
        {
          type = "bezier";
          points = [
            [
              0.22
              0.75
            ]
            [
              0.25
              1.0
            ]
          ];
        }
      ];
    }
  ];
  wayland.windowManager.hyprland.settings.animation = lib.mkAfter [
    {
      leaf = "workspaces";
      enabled = true;
      speed = 4;
      bezier = "workspaceGlide";
    }
  ];
  wayland.windowManager.hyprland.settings.gesture = [
    {
      fingers = 3;
      direction = "horizontal";
      action = "workspace";
    }
    {
      fingers = 3;
      direction = "up";
      action = lib.generators.mkLuaInline ''function() hl.exec_cmd("rofi -show window") end'';
    }
    {
      fingers = 3;
      direction = "down";
      action = lib.generators.mkLuaInline "function() hl.dispatch(hl.dsp.workspace.toggle_special()) end";
    }
  ];

  wayland.windowManager.hyprland.settings.monitor = [
    internalDisplay
    {
      output = "";
      mode = "preferred";
      position = "auto";
      scale = 1;
    }
  ];

  programs.home-manager.enable = true;
  programs.git = {
    enable = true;
    # Andromeda repositories override the email through andromeda.scm.
    settings.user = {
      name = "Conroy Cheers";
      email = "conroy@corncheese.org";
    };
  };
}
