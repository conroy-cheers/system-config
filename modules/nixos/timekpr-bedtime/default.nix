{
  config,
  lib,
  pkgs,
  ...
}:

let
  cfg = config.services.timekpr-bedtime;
  days = [
    "fri"
    "mon"
    "sat"
    "sun"
    "thu"
    "tue"
    "wed"
  ];
  account = config.users.users.${cfg.user} or { };
  clockTime = "([01][0-9]|2[0-3]):[0-5][0-9]";
  baseline = pkgs.writeText "timekpr-bedtime-baseline.json" (
    builtins.toJSON {
      version = 1;
      days = cfg.baseline;
    }
  );
  python = pkgs.python3.withPackages (ps: [ ps.dbus-python ]);
  sync = pkgs.writeShellScript "timekpr-bedtime-sync" ''
    exec ${python}/bin/python3 ${./sync.py} \
      --user ${lib.escapeShellArg cfg.user} \
      --baseline ${baseline} \
      --endpoint ${lib.escapeShellArg cfg.endpoint} \
      --curl ${pkgs.curl}/bin/curl \
      ${lib.optionalString (cfg.bearerTokenFile != null) "--bearer-credential"}
  '';
in
{
  options.services.timekpr-bedtime = {
    enable = lib.mkEnableOption "pulling a bedtime schedule for one local Timekpr account";

    user = lib.mkOption {
      type = lib.types.strMatching "[a-z_][a-z0-9_-]*";
      description = "Existing NixOS-managed regular account subject to the schedule.";
    };

    endpoint = lib.mkOption {
      type = lib.types.strMatching "https://[^/@?#[:space:]]+(/[^?#[:space:]]*)?";
      description = "Non-secret HTTPS URL returning a complete schedule. Use a credential file for authentication.";
    };

    bearerTokenFile = lib.mkOption {
      type = lib.types.nullOr lib.types.str;
      default = null;
      description = "Absolute runtime path to a root-readable bearer token file, such as an agenix secret.";
    };

    baseline = lib.mkOption {
      type = lib.types.attrsOf (
        lib.types.listOf (
          lib.types.submodule {
            options = {
              start = lib.mkOption {
                type = lib.types.strMatching clockTime;
                description = "Inclusive local start time in HH:MM.";
              };
              end = lib.mkOption {
                type = lib.types.strMatching "(${clockTime}|24:00)";
                description = "Exclusive local end time in HH:MM, or 24:00 for end of day.";
              };
            };
          }
        )
      );
      description = ''
        Complete local schedule applied before any remote schedule has been accepted.
        Each day from mon through sun needs an ordered list of allowed windows.
        This baseline is stored in the Nix store.
      '';
    };
  };

  config = lib.mkIf cfg.enable {
    assertions = [
      {
        assertion = (account.isNormalUser or false) && cfg.user != "root";
        message = "Timekpr bedtime needs an existing regular NixOS user.";
      }
      {
        assertion =
          !(lib.elem (account.group or "") [
            "root"
            "timekpr"
            "wheel"
          ])
          &&
            lib.intersectLists (account.extraGroups or [ ]) [
              "root"
              "timekpr"
              "wheel"
            ] == [ ]
          && !(lib.elem cfg.user config.services.timekpr.adminUsers)
          && !(lib.elem cfg.user (config.users.groups.timekpr.members or [ ]))
          && !(lib.elem cfg.user (config.users.groups.wheel.members or [ ]));
        message = "The Timekpr bedtime account must be separate from the administrator account.";
      }
      {
        assertion =
          builtins.attrNames cfg.baseline == days
          && lib.all (windows: windows != [ ]) (builtins.attrValues cfg.baseline);
        message = "Timekpr bedtime needs an explicit local baseline with allowed windows for all seven days.";
      }
      {
        assertion =
          cfg.bearerTokenFile == null
          || (lib.hasPrefix "/" cfg.bearerTokenFile && !(lib.hasPrefix "/nix/store/" cfg.bearerTokenFile));
        message = "Timekpr bedtime credentials must be loaded from an absolute runtime path outside the Nix store.";
      }
      {
        assertion = pkgs.timekpr.version == "0.5.10";
        message = "Recheck the Timekpr bedtime D-Bus contract and privacy patch after upgrading from 0.5.10.";
      }
    ];

    services.timekpr = {
      enable = true;
      package = pkgs.timekpr.overrideAttrs (old: {
        patches = (old.patches or [ ]) ++ [ ./no-schedule-log.patch ];
      });
    };

    systemd.services.timekpr-bedtime = {
      description = "Reconcile the local Timekpr bedtime schedule";
      wants = [ "timekpr.service" ];
      after = [
        "dbus.service"
        "timekpr.service"
      ];
      serviceConfig = {
        Type = "oneshot";
        ExecStart = sync;
        LoadCredential = lib.optional (
          cfg.bearerTokenFile != null
        ) "schedule-bearer:${cfg.bearerTokenFile}";
        # A missing source credential must not prevent local reconciliation.
        # This marker is invalid as a bearer token, so fetch will fail visibly.
        SetCredential = lib.optional (cfg.bearerTokenFile != null) "schedule-bearer:!";
        StateDirectory = "timekpr-bedtime";
        StateDirectoryMode = "0700";
        UMask = "0077";
        TimeoutStartSec = "2min";
        NoNewPrivileges = true;
        CapabilityBoundingSet = "";
        ProtectSystem = "strict";
        ProtectHome = true;
        PrivateDevices = true;
        PrivateTmp = true;
        ProtectKernelTunables = true;
        ProtectKernelModules = true;
        ProtectKernelLogs = true;
        ProtectControlGroups = true;
        RestrictAddressFamilies = [
          "AF_UNIX"
          "AF_INET"
          "AF_INET6"
        ];
        RestrictSUIDSGID = true;
      };
    };

    systemd.timers.timekpr-bedtime = {
      description = "Poll for Timekpr bedtime schedule changes";
      wantedBy = [ "timers.target" ];
      timerConfig = {
        OnBootSec = "15s";
        OnUnitInactiveSec = "2min";
        AccuracySec = "5s";
      };
    };
  };
}
