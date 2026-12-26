{
  inputs,
  lib,
  pkgs,
  ...
}:
let
  scx-t8132 = inputs.self.packages.${pkgs.stdenv.hostPlatform.system}.scx-t8132;
in
{
  environment.systemPackages = [ scx-t8132 ];

  systemd.services.scx-t8132 = {
    description = "Apple Silicon M4 (T8132/J713) AppleCLPC-grounded sched_ext scheduler";
    after = [
      "local-fs.target"
      "systemd-modules-load.service"
    ];
    wantedBy = [ "multi-user.target" ];
    unitConfig = {
      ConditionPathExists = "/sys/kernel/sched_ext/state";
      StartLimitBurst = 3;
      StartLimitIntervalSec = 60;
    };
    serviceConfig = {
      Type = "simple";
      ExecStart = "${lib.getExe scx-t8132}";
      Nice = -10;
      OOMScoreAdjust = -900;
      Restart = "on-failure";
      RestartSec = "5s";
      CapabilityBoundingSet = [
        "CAP_BPF"
        "CAP_SYS_ADMIN"
        "CAP_PERFMON"
        "CAP_DAC_READ_SEARCH"
      ];
    };
  };
}
