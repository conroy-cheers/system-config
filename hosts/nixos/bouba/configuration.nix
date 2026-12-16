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
    qnnTrackingProfile = "unified";
  };
  hardware.steam-frame.handTracking = {
    enable = true;
    allowControllers = true;
    rawElbows = true;
    lendCameraBuffers = true;
    body = {
      enable = true;
      useRustService = true;
      temporalModel = toString (
        pkgs.requireFile {
          name = "iobt-2l-w4g-temporal-wrist.onnx";
          sha256 = "5fc4618ace9a7b561fd2ea2e391a64ffce29f17b51f9de98a8067b08a5c76ff7";
          message = "Import the Phase B 3020-col wrist-conditioned temporal ONNX with nix-store --add-fixed sha256 iobt-2l-w4g-temporal-wrist.onnx.";
        }
      );
      fbsModel = toString (
        pkgs.requireFile {
          name = "generative_legs_iobt.onnx";
          sha256 = "7e0d505954947cc2f4ad0cf16d839c636ab281cbcf5f57db1ea4050ed0518659";
          message = "Import the recovered Quest 3 FBS generative legs ONNX with nix-store --add-fixed sha256 generative_legs_iobt.onnx.";
        }
      );
      fbsContract = toString (
        pkgs.requireFile {
          name = "generative_legs_iobt-contract.json";
          sha256 = "12d2671821f2c3e552aea1214b9eb7bf8ab13cfe926e31da58a4ebbbbb234444";
          message = "Import the recovered Quest 3 FBS contract JSON with nix-store --add-fixed sha256 generative_legs_iobt-contract.json.";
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
