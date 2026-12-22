{ config, lib, ... }:
{
  age.secrets."conroy.user.password" = {
    rekeyFile = lib.repoSecret "home/conroy/user/password.age";
    mode = "0400";
  };
  users.users.conroy.hashedPasswordFile = config.age.secrets."conroy.user.password".path;

  age.secrets."corncheese.atuin.key" = {
    rekeyFile = lib.repoSecret "corncheese/atuin/key.age";
    owner = "conroy";
    mode = "0400";
  };
  home-manager.users.conroy.corncheese.shell.atuin.key =
    config.age.secrets."corncheese.atuin.key".path;
}
