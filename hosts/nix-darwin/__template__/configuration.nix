{ pkgs, ... }:
{
  users.users.conroy = {
    uid = 501;
    home = "/Users/conroy";
    shell = pkgs.fish;
  };
  users.knownUsers = [ "conroy" ];

  corncheese = {
    system.enable = true;
    development.enable = true;
  };

  programs.fish.enable = true;

  system.primaryUser = "conroy";

  # Used for backwards compatibility, please read the changelog before changing.
  # > darwin-rebuild changelog
  system.stateVersion = 5;
}
