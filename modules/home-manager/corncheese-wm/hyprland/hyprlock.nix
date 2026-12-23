{
  lib,
  config,
  pkgs,
  ...
}:

let
  cfg = config.corncheese.wm;
  colorshellEnabled = lib.attrByPath [ "programs" "colorshell" "enable" ] false config;
  dpms = action: "hyprctl dispatch 'hl.dsp.dpms({ action = \"${action}\" })'";
in
{
  config = lib.mkIf (cfg.enable && cfg.sessionMode == "login") {
    # Colorshell configures Hyprlock but has no idle or sleep handling.
    services.hypridle = {
      enable = true;
      settings = {
        general = {
          after_sleep_cmd = dpms "on";
          ignore_dbus_inhibit = false;
          lock_cmd = "pidof hyprlock || hyprlock";
          before_sleep_cmd = "loginctl lock-session";
          # Delay sleep until the compositor reports the session as locked.
          inhibit_sleep = 3;
        };

        listener = [
          {
            timeout = 900;
            on-timeout = "loginctl lock-session";
          }
          {
            timeout = 7200;
            on-timeout = dpms "off";
            on-resume = dpms "on";
          }
        ];
      };
    };

    # Older ColorShell versions generated this file themselves. Replace any
    # leftover copy, which would otherwise make Home Manager activation fail.
    xdg.configFile."hypr/hypridle.conf".force = true;

    programs.hyprlock = lib.mkIf (!colorshellEnabled) {
      enable = true;
      settings = {
        general = {
          ignore_empty_input = true;
        };

        input-field = {
          monitor = "";
          size = "250, 50";
          outline_thickness = 0;
          dots_size = 0.26;
          dots_spacing = 0.64;
          dots_center = true;
          fade_on_empty = true;
          placeholder_text = "<i>Password...</i>";
          hide_input = false;
          position = "0, 50";
          halign = "center";
          valign = "bottom";
        };
      };
      extraConfig = with config.lib.stylix.colors; ''
        label {
            monitor =
            text = cmd[update:1000] echo "<b><big> $(date +"%H:%M") </big></b>"
            color = rgba(${base00-rgb-r}, ${base00-rgb-g}, ${base00-rgb-b}, 0.7)

            font_size = 108
            font_family = MesloLGM Nerd Font Propo

            position = 0, 310
            halign = center
            valign = center

            shadow_passes = 4
            shadow_size = 4
            shadow_boost = 0.2
        }

        label {
            monitor =
            text = cmd[update:18000000] echo "<b> "$(date +'%A, %-d %B %Y')" </b>"
            color = rgba(${base00-rgb-r}, ${base00-rgb-g}, ${base00-rgb-b}, 0.7)

            font_size = 24
            font_family = MesloLGM Nerd Font Propo

            position = 0, 215
            halign = center
            valign = center

            shadow_passes = 4
            shadow_size = 4
            shadow_boost = 0.8
        }
      '';
    };
  };
}
