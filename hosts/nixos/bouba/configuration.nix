{
  inputs,
  lib,
  pkgs,
  ...
}:
let
  sshKey =
    (import ../../../modules/common/corncheese-development/ssh-identities.nix).conroy-home.publicKey;
  # Build the same ARM kernel used for the guarded CDSP hardware qualification
  # on the x86 builder that also builds the Hexagon firmware.
  kernelBuilder = inputs.nixpkgs.legacyPackages.x86_64-linux.pkgsCross.aarch64-multiplatform;
  frameKernel = kernelBuilder.callPackage (inputs.steam-frame-nixos + "/pkgs/valve/kernel") {
    enableDSPRemoteproc = true;
    steam-frame-dsp-remoteproc = inputs.steam-frame-nixos.inputs.deckard-hexagon.lib.remoteproc;
    kernelPatches = [ ];
  };
in
{
  imports = [
    inputs.steam-frame-nixos.nixosModules.default
    ./hardware-configuration.nix
    ./deploy.nix
  ];
  # The flake supplies pkgs with allowUnfree already enabled.
  nixpkgs.config = lib.mkForce { };
  networking.hostName = "bouba";
  hardware.steam-frame.dsp.rust = {
    enable = true;
    qnnTrackingProfile = "handspotter";
    qnnHandspotterModel = toString (
      pkgs.requireFile {
        name = "handspotter-iobt-multitask-r3-integer.onnx";
        sha256 = "df730e40bdd1c8edebeda1454cc68735f6485784a61c1ea071114b6f62063f33";
        message = "Import the shared Handspotter+IOBT Round 3 B.2 checkpoint with nix-store --add-fixed sha256 handspotter-iobt-multitask-r3-integer.onnx.";
      }
    );
  };
  hardware.steam-frame.handTracking = {
    enable = true;
    body = {
      enable = true;
      temporalModel = toString (
        pkgs.requireFile {
          name = "frame-iobt-temporal-wrist-r3.onnx";
          sha256 = "96f2892b3ef10823a3d9057408795b87232f6e08f63757a45b5500d9a58cbc5e";
          message = "Import the Round 3 wrist-conditioned temporal ONNX with nix-store --add-fixed sha256 frame-iobt-temporal-wrist-r3.onnx.";
        }
      );
      interval = 2;
    };
  };
  boot.kernelPackages = lib.mkForce (kernelBuilder.linuxPackagesFor frameKernel);
  time.timeZone = "Australia/Melbourne";
  determinate.enable = false;
  corncheese.development.enable = false;
  corncheese.development.nebula.enable = true;
  corncheese.theming = {
    enable = true;
    theme = "catppuccin";
  };
  # Valve's U-Boot extlinux parser has a 512-byte APPEND buffer. The three
  # VT colour palettes exceed it once the Frame boot handoff is included.
  stylix.targets.console.enable = false;
  nix.registry = lib.mkForce { };
  nix.nixPath = lib.mkForce [ ];
  nix.settings.trusted-users = [
    "root"
    "conroy"
  ];
  services.openssh = {
    enable = true;
    settings = {
      PermitRootLogin = "prohibit-password";
      PasswordAuthentication = false;
      KbdInteractiveAuthentication = false;
    };
  };
  services.avahi = {
    enable = true;
    nssmdns4 = true;
    settings.publish = {
      disable-publishing = false;
      publish-addresses = true;
    };
  };
  users.users.root.openssh.authorizedKeys.keys = [ sshKey ];
  users.users.conroy = {
    isNormalUser = true;
    uid = 1000;
    home = "/home/conroy";
    extraGroups = [ "wheel" ];
    hashedPassword = "!";
    shell = pkgs.fish;
    openssh.authorizedKeys.keys = [ sshKey ];
  };
  programs.fish.enable = true;
  # As on panda: direnv-instant's PTY timing tests fail in build isolation on
  # the Frame (blocking_envrc_calls_tmux, daemon still running after Ctrl-C).
  home-manager.users.conroy.programs.direnv-instant.package =
    inputs.direnv-instant.packages.${pkgs.stdenv.hostPlatform.system}.default.overrideAttrs
      {
        doCheck = false;
      };
  security.sudo.wheelNeedsPassword = false;
  services.steam-frame = {
    enable = true;
    user = "conroy";
    desktopSession = null;
  };
  networking.networkmanager.settings.keyfile.path = "/etc/NetworkManager/system-connections";
  environment.systemPackages = with pkgs; [
    git
    rsync
    ethtool
    lm_sensors
    pciutils
    usbutils
    vulkan-tools
  ];
  system.stateVersion = "26.05";
}
