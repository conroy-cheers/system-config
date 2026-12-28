{
  lib,
  pkgs,
  ...
}:
let
  fan2go' = pkgs.fan2go.override { enableNVML = pkgs.config.cudaSupport; };
  flock = lib.getExe' pkgs.util-linux "flock";
  date = lib.getExe' pkgs.coreutils "date";
  mktemp = lib.getExe' pkgs.coreutils "mktemp";
  clcLockFile = "/run/clc-liquidctl.lock";
  clcStatusCache = "/run/clc-status.json";

  getClcData = pkgs.writeShellScript "get-clc-data" ''
    set -euo pipefail

    if [ "$#" -ne 2 ]; then
      echo "Usage: $0 <key> <multiplier>" >&2
      echo "Example: $0 'Liquid temperature' 1" >&2
      exit 1
    fi

    key="$1"
    multiplier="$2"
    cache="${clcStatusCache}"
    cache_ts="${clcStatusCache}.ts"
    cache_ttl_ms=900

    {
      ${flock} 9

      now_ms="$(${date} +%s%3N)"
      cached_ms=0
      if [[ -s "$cache" && -r "$cache_ts" ]]; then
        cached_ms="$(< "$cache_ts")"
      fi

      if ! [[ "$cached_ms" =~ ^[0-9]+$ ]] || ((now_ms - cached_ms >= cache_ttl_ms)); then
        tmp="$(${mktemp} "${clcStatusCache}.XXXXXX")"
        trap 'rm -f "$tmp"' EXIT
        ${lib.getExe pkgs.liquidctl} --match EVGA status --json > "$tmp"
        mv -f "$tmp" "$cache"
        trap - EXIT
        printf '%s\n' "$now_ms" > "$cache_ts"
      fi

      ${lib.getExe pkgs.jq} -er --arg k "$key" --argjson m "$multiplier" '
        .[0].status[]
        | select(.key==$k)
        | (.value * $m | floor)
      ' "$cache"
    } 9>"${clcLockFile}"
  '';

  getClcFanRpm = pkgs.writeShellScript "get-clc-fan-rpm" ''
    exec ${getClcData} "Fan speed" 1
  '';

  getClcLiquidTemp = pkgs.writeShellScript "get-clc-liquid-temp" ''
    exec ${getClcData} "Liquid temperature" "1000"
  '';

  getGpuFanPwm = pkgs.writeShellScript "get-gpu-fan-pwm" ''
    for device in /sys/bus/pci/devices/*; do
      [[ -r "$device/vendor" && -r "$device/device" ]] || continue
      [[ "$(< "$device/vendor")" == "0x1002" ]] || continue
      [[ "$(< "$device/device")" == "0x7550" ]] || continue

      for hwmon in "$device"/hwmon/hwmon*; do
        [[ -r "$hwmon/name" && -r "$hwmon/pwm1" ]] || continue
        [[ "$(< "$hwmon/name")" == "amdgpu" ]] || continue

        pwm="$(< "$hwmon/pwm1")"
        if [[ "$pwm" =~ ^[0-9]+$ ]] && ((pwm >= 0 && pwm <= 255)); then
          # fan2go command sensors use milli-units.
          printf '%d\n' "$((pwm * 1000))"
          exit 0
        fi
      done
    done

    echo "Unable to read Navi 48 GPU fan PWM" >&2
    exit 1
  '';

  liquidcfgInit = pkgs.writeShellScript "liquidcfg-init" ''
    set -euo pipefail

    {
      ${flock} 9

      if output="$(${lib.getExe pkgs.liquidctl} --match EVGA initialize 2>&1)"; then
        printf '%s\n' "$output"
        exit 0
      fi

      printf '%s\n' "$output" >&2

      if printf '%s\n' "$output" | ${lib.getExe pkgs.gnugrep} -qi 'resource busy'; then
        echo "liquidcfg: EVGA device already busy, treating initialize as already satisfied" >&2
        exit 0
      fi

      exit 1
    } 9>"${clcLockFile}"
  '';

  clcFanSpeed = pkgs.writeShellScript "clc-fan-speed" ''
    set -euo pipefail

    STATE_FILE="/run/clc-fan-speed"
    DEFAULT_SPEED=15

    get_last_speed() {
      if [[ -f "$STATE_FILE" ]]; then
        cat "$STATE_FILE"
      else
        echo "$DEFAULT_SPEED"
      fi
    }

    if [[ $# -eq 0 ]]; then
      get_last_speed
      exit 0
    fi

    SPEED="$1"
    if ! [[ "$SPEED" =~ ^[0-9]+$ ]] || ((SPEED < 0 || SPEED > 100)); then
      echo "Error: fan speed must be in range 0-100" >&2
      exit 1
    fi

    {
      ${flock} 9
      ${lib.getExe pkgs.liquidctl} --match EVGA set fan speed "$SPEED"
      tmp="$(${mktemp} "''${STATE_FILE}.XXXXXX")"
      trap 'rm -f "$tmp"' EXIT
      printf '%s\n' "$SPEED" > "$tmp"
      mv -f "$tmp" "$STATE_FILE"
      trap - EXIT
    } 9>"${clcLockFile}"
  '';
in
{
  environment.systemPackages = with pkgs; [
    fan2go'
    liquidctl
  ];

  systemd.services.liquidcfg = {
    description = "AIO startup service";
    wantedBy = [ "multi-user.target" ];
    before = [ "fan2go.service" ];
    serviceConfig = {
      ExecStart = liquidcfgInit;
      Type = "oneshot";
    };
  };

  services.fan2go = {
    enable = true;
    package = fan2go';
    settings = {
      fans = [
        {
          id = "exhaust_top";
          hwmon = {
            platform = "it8613-isa-*";
            rpmChannel = 2;
          };
          # IT8613E lacks FEAT_FANCTL_ONOFF, so the it87 driver reports
          # pwm_enable = 0 ("disabled") whenever pwm == 255, making fan2go
          # 0.16.x complain that PWM mode is stuck to 0.
          maxPwm = 254;
          curve = "exhaust_top_curve";
        }
        {
          id = "clc_intake_side";
          cmd = {
            setPwm = {
              exec = "${clcFanSpeed}";
              args = [ "%pwm%" ];
            };
            getPwm = {
              exec = "${clcFanSpeed}";
            };
            getRpm = {
              exec = "${getClcFanRpm}";
            };
          };
          curve = "clc_curve";
        }
      ];
      sensors = [
        {
          id = "gpu_fan_pwm";
          cmd = {
            exec = "${getGpuFanPwm}";
          };
        }
        {
          id = "cpu_package_temp";
          hwmon = {
            platform = "k10temp-pci-*";
            index = 1;
          };
        }
        {
          id = "cpu_liquid_temp";
          cmd = {
            exec = "${getClcLiquidTemp}";
          };
        }
      ];
      curves = [
        {
          id = "clc_curve";
          linear = {
            sensor = "cpu_liquid_temp";
            steps = [
              { "30" = 5; }
              { "40" = 50; }
              { "65" = 255; }
            ];
          };
        }
        {
          id = "gpu_fan_pwm_curve";
          linear = {
            sensor = "gpu_fan_pwm";
            steps = [
              { "0" = 0; }
              { "255" = 255; }
            ];
          };
        }
        {
          id = "exhaust_top_curve";
          function = {
            type = "sum";
            curves = [
              "clc_curve"
              "gpu_fan_pwm_curve"
            ];
          };
        }
      ];
    };
  };

  systemd.services.fan2go = {
    wants = [ "liquidcfg.service" ];
    after = [ "liquidcfg.service" ];
  };
}
