{
  inputs,
  lib,
  pkgs,
  ...
}:
let
  scx-apple-clpc = inputs.self.packages.${pkgs.stdenv.hostPlatform.system}.scx-apple-clpc;
in
{
  environment.systemPackages = [ scx-apple-clpc ];

  systemd.services.scx-apple-clpc = {
    description = "Apple Silicon (M1-M5) AppleCLPC-grounded sched_ext scheduler";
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
      ExecStart = "${lib.getExe scx-apple-clpc}";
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
