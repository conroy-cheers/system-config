{
  inputs,
  lib,
  pkgs,
  ...
}:
{
  imports = [
    ../../../modules/common/conroy-workstation.nix
    "${inputs.aurora}/modules/steam.nix"
    ./hardware-configuration.nix
    ./keyboard.nix
    ./scx-apple-clpc.nix
  ];

  andromeda.development = {
    enable = true;
    tailscale.enable = true;
    remoteBuilders.enable = true;
    nixDaemonSecrets.enable = true;
  };

  corncheese = {
    development = {
      enable = true;
      remoteBuilders.enable = false; # this machine isn't colocated with the corncheese builders
    };
    theming = {
      enable = true;
      theme = "catppuccin";
    };
    silakka54.enable = true;
    wm = {
      enable = true;
      gaming.enable = true;
    };
  };

  stylix.targets.console.enable = false;
  # Use the same cursors without rebuilding Inkscape for each Stylix palette.
  stylix.cursor.package =
    lib.mkForce
      inputs.nixpkgs.legacyPackages.${pkgs.stdenv.hostPlatform.system}.catppuccin-cursors.mochaLavender;

  hardware.bluetooth.enable = true;
  # Keep the compositor, portal and keyboard plugin on the same nixpkgs ABI.
  programs.hyprland = {
    # Both the compositor and its backend link libinput directly.
    package =
      let
        libinput = pkgs.callPackage ./maccurves.nix { };
      in
      lib.mkForce (
        pkgs.hyprland.override {
          inherit libinput;
          aquamarine = pkgs.aquamarine.override { inherit libinput; };
        }
      );
    portalPackage = lib.mkForce pkgs.xdg-desktop-portal-hyprland;
  };

  # Aurora's ARM64 Steam client (4 KiB userpages + bundled Aurora-Proton11-9)
  # and GameMode defaults (leave core placement to scx-apple-clpc rather than pinning
  # all game/Wine/FEX helper threads onto P-cores).
  programs.steam = {
    enable = true;
    package = inputs.aurora.packages.${pkgs.stdenv.hostPlatform.system}.steam;
  };
  programs.gamemode.settings = {
    general = {
      desiredgov = "schedutil";
      defaultgov = "schedutil";
    };
    cpu = {
      pin_cores = "no";
      park_cores = "no";
    };
  };

  # Published at https://api.github.com/meta
  programs.ssh.knownHosts."github.com".publicKey =
    "ssh-ed25519 AAAAC3NzaC1lZDI1NTE5AAAAIOMqqnkVzrm0SdG6UOoqKLsabgH5C9okWi0dh2l9GKJl";
  programs.fish.enable = true;
  users.users.conroy.shell = pkgs.fish;
  services.greetd = {
    enable = true;
    settings.default_session.command = "${lib.getExe pkgs.tuigreet} --time --cmd /home/conroy/.wayland-session";
  };

  time.timeZone = "Australia/Melbourne";
  networking.networkmanager.enable = true;
  services = {
    printing.enable = true;
    udisks2.enable = true;
    pipewire.enable = true;
    avahi = {
      enable = true;
      nssmdns4 = true;
      settings.publish = {
        disable-publishing = false;
        publish-addresses = true;
      };
    };
    openssh = {
      enable = true;
      settings = {
        PasswordAuthentication = false;
        KbdInteractiveAuthentication = false;
        PermitRootLogin = "no";
      };
    };
  };

  users.users.conroy = {
    isNormalUser = true;
    uid = 1000;
    extraGroups = [
      "wheel"
      "networkmanager"
      "dialout"
    ];
    openssh.authorizedKeys.keys = [
      (import ../../../modules/common/corncheese-development/ssh-identities.nix).conroy-home.publicKey
    ];
  };

  security.sudo.wheelNeedsPassword = false;
  nix.settings = {
    experimental-features = [
      "nix-command"
      "flakes"
    ];
    trusted-users = [
      "root"
      "conroy"
    ];
  };

  environment.systemPackages = with pkgs; [
    pipewire.jack
    xdg-utils
    wget
    git
    vim
  ];

  system.stateVersion = "26.11";
}
