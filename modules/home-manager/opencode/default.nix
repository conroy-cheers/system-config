{
  config,
  lib,
  pkgs,
  inputs,
  ...
}:
let
  inherit (lib) mkOption types;
  cfg = config.programs.opencode-profiles;
  configXdgHome = config.xdg.configHome;
  upstreamConfigDir = "${configXdgHome}/opencode";
  json = pkgs.formats.json { };
  profiles = lib.filterAttrs (_: profile: profile.enable) cfg.profiles;
  commonPackages = with pkgs; [
    git
    ripgrep
    fd
    gnused
    gawk
    jq
    curl
    wget2
    gnutar
    unzip
  ];
  settingsFile =
    name: profile:
    json.generate "opencode-${name}.json" (
      {
        "$schema" = "https://opencode.ai/config.json";
        autoupdate = false;
      }
      // profile.settings
    );
  # Leave OPENCODE_CONFIG_DIR unset for the standard directory so OpenCode
  # resolves it exactly as it would unwrapped.
  configDirArgs =
    profile:
    if profile.configDir == upstreamConfigDir then
      [
        "--unset"
        "OPENCODE_CONFIG_DIR"
      ]
    else
      [
        "--set"
        "OPENCODE_CONFIG_DIR"
        profile.configDir
      ];
  cliPackage =
    name: profile:
    pkgs.runCommand "${profile.command}-wrapped"
      {
        nativeBuildInputs = [ pkgs.makeWrapper ];
        version = lib.getVersion profile.package;
        meta.mainProgram = profile.command;
      }
      ''
        makeWrapper ${lib.getExe' profile.package "opencode"} "$out/bin/${profile.command}" \
          --argv0 opencode \
          ${lib.escapeShellArgs (configDirArgs profile)} \
          --set OPENCODE_CONFIG ${settingsFile name profile} \
          --run ${lib.escapeShellArg "${pkgs.coreutils}/bin/mkdir -p ${lib.escapeShellArg profile.configDir}"} \
          --run ${lib.escapeShellArg profile.beforeLaunch} \
          --add-flags ${lib.escapeShellArg (lib.escapeShellArgs profile.extraArgs)} \
          --prefix PATH : ${lib.escapeShellArg (lib.makeBinPath (commonPackages ++ profile.extraPackages))}
      '';
  valuesOf = f: attrs: map f (builtins.attrValues attrs);
  unique = values: builtins.length values == builtins.length (lib.unique values);
in
{
  options.programs.opencode-profiles = {
    enable = lib.mkEnableOption "OpenCode CLI profiles";
    profiles = mkOption {
      default = { };
      description = ''
        Named OpenCode profiles. Each installs a CLI wrapper whose Nix-managed
        settings are layered over the profile's own mutable config directory.
      '';
      type = types.attrsOf (
        types.submodule (
          { name, config, ... }: {
            options = {
              enable = mkOption {
                type = types.bool;
                default = true;
              };
              command = mkOption {
                type = types.strMatching "[a-zA-Z0-9][a-zA-Z0-9._-]*";
                default = if name == "default" then "opencode" else "opencode-${name}";
              };
              configDir = mkOption {
                type = types.str;
                default = "${configXdgHome}/${config.command}";
                description = "Absolute OpenCode configuration directory for mutable opencode.json, agents, commands, and plugins.";
              };
              package = mkOption {
                type = types.package;
                default = inputs.llm-agents.packages.${pkgs.stdenv.hostPlatform.system}.opencode;
                description = "Package providing bin/opencode.";
              };
              finalPackage = mkOption {
                type = types.package;
                readOnly = true;
                default = cliPackage name config;
                description = "Generated CLI wrapper.";
              };
              settings = mkOption {
                type = json.type;
                default = { };
                description = "opencode.json settings, passed read-only through OPENCODE_CONFIG.";
              };
              extraPackages = mkOption {
                type = types.listOf types.package;
                default = [ ];
              };
              extraArgs = mkOption {
                type = types.listOf types.str;
                default = [ ];
              };
              beforeLaunch = mkOption {
                type = types.lines;
                default = "";
              };
            };
          }
        )
      );
    };
  };

  config = lib.mkIf cfg.enable {
    assertions = [
      {
        assertion = unique (valuesOf (p: p.configDir) profiles);
        message = "OpenCode profiles must use distinct configDir directories.";
      }
      {
        assertion = unique (valuesOf (p: p.command) profiles);
        message = "OpenCode profile commands must be unique.";
      }
      {
        assertion =
          !config.programs.opencode.enable
          || !(builtins.any (p: p.command == "opencode") (lib.attrValues profiles));
        message = "programs.opencode and an OpenCode profile both install the opencode command.";
      }
    ]
    ++ lib.mapAttrsToList (name: profile: {
      assertion =
        builtins.match "[a-zA-Z0-9][a-zA-Z0-9._-]*" name != null && lib.hasPrefix "/" profile.configDir;
      message = "OpenCode profile ${name} requires a safe name and an absolute configDir.";
    }) profiles;
    home.packages = valuesOf (p: p.finalPackage) profiles;
  };
}
