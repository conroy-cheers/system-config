{
  config,
  lib,
  pkgs,
  inputs,
  ...
}:

let
  cfg = config.ageSecrets;
in
{
  options.ageSecrets = {
    file = lib.mkOption {
      type = lib.types.nullOr lib.types.path;
      default = null;
      description = ''
        Path to an age-encrypted JSON file whose top-level object maps secret
        names to string values for `dewclaw` (`_secret`, `hashedPasswordSecret`,
        and `etc.<name>.secret`).
      '';
    };

    identity = lib.mkOption {
      type = lib.types.path;
      default = "${inputs.self}/secrets/yubikey.hmac";
      defaultText = lib.literalExpression ''"''${inputs.self}/secrets/yubikey.hmac"'';
      description = ''
        Default age identity file used by `rage -d -i` at deploy time.
        Can be overridden per-invocation with `OPENWRT_AGE_IDENTITY=/path/to/key`.
      '';
    };
  };

  config = {
    assertions = [
      {
        assertion = !(cfg.file != null && config.sopsSecrets != null);
        message = "Cannot set both ageSecrets.file and sopsSecrets.";
      }
    ];

    secretsCommand = lib.mkIf (cfg.file != null) (
      lib.mkDefault (
        lib.getExe (
          pkgs.writeShellApplication {
            name = "openwrt-age-secrets";
            runtimeInputs = [
              pkgs.rage
              pkgs.age-plugin-fido2-hmac
            ];
            text = ''
              identity="''${OPENWRT_AGE_IDENTITY:-${cfg.identity}}"
              exec rage -d -i "$identity" ${lib.escapeShellArg "${cfg.file}"}
            '';
          }
        )
      )
    );
  };
}
