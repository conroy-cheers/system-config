{
  inputs,
  lib,
  pkgs,
  config,
  options,
  meta,
  ...
}:
{
  config = {
    # Keep a stable symlink for clients. Linux uses agenix's default
    # XDG_RUNTIME_DIR for the decrypted generations.
    age = {
      secretsDir = "${config.home.homeDirectory}/.agenix/agenix";
      secretsMountPoint = lib.mkIf pkgs.stdenv.hostPlatform.isDarwin "${config.home.homeDirectory}/.agenix/agenix.d";
    };
    systemd.user.services.agenix.Service.ExecStartPre = lib.mkIf (
      pkgs.stdenv.hostPlatform.isLinux && config.age.enable
    ) "${pkgs.coreutils}/bin/mkdir -p %h/.agenix";
    # NOTE: `(r)agenix` and `agenix-rekey` modules are imported by `../../../modules/flake/configurations.nix`
    age.rekey = {
      # NOTE: defined in user home-manager config
      # hostPubkey       = null;
      masterIdentities = lib.mkDefault [
        {
          identity = "${inputs.self}/secrets/yubikey.hmac";
          pubkey = "age1f0u4udt6y7qr9w74mk2d9a5g4d46qhpcuqxrljxuqe8wf00743uqm0980r";
        }
      ];
      storageMode = lib.mkDefault "local";
      localStorageDir = lib.mkDefault "${inputs.self}/secrets/rekeyed/${meta.hostname}-${config.home.username}";
      agePlugins = [ pkgs.age-plugin-fido2-hmac ];
    };
  };
}
