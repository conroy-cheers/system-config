{
  description = "corncheese's NixOS, nix-on-droid and nix-darwin configs";

  outputs =
    inputs:
    inputs.flake-parts.lib.mkFlake { inherit inputs; } (
      {
        withSystem,
        flake-parts-lib,
        ...
      }:
      {
        systems = [
          "aarch64-linux"
          "i686-linux"
          "x86_64-linux"
          "aarch64-darwin"
        ];

        # BUG: infinite recursion
        # imports = [
        #   ./modules/flake/modules
        # ] ++ inputs.self.flakeModules;

        imports = [
          ./modules/flake/lib
          ./modules/flake/lib-custom
          ./modules/flake/pkgs
          ./modules/flake/modules
          ./modules/flake/configurations
          ./modules/flake/agenix
          ./modules/flake/checks
          ./modules/flake/hydra
          ./modules/flake/nixos-vms
          ./modules/flake/topology
          ./modules/flake/packages
          ./modules/flake/overlays
          ./modules/flake/shells
          ./modules/flake/panda
        ];

        auto = {
          # Automatic modules, see `./modules/flake/modules/default.nix`
          modules.enableAll = true;

          # Automatic configurations, see `./modules/flake/configurations/default.nix`
          configurations.enableAll = true;

          # Automatic packages, see `./modules/flake/packages/default/default.nix`
          packages.enable = true;

          # Automatic checks, see `./modules/flake/checks/default.nix`
          checks.enable = true;

          # Automatic NixOS VM packages and apps, see `./modules/flake/nixos-vms/default.nix`
          nixos-vms.enable = true;

          # Automatic overlays, see `./modules/flake/overlays/default/default.nix`
          overlays.enable = true;

          # Automatic devShells, see `./modules/flake/shells/default/default.nix`
          devShells.enable = true;
        };

        perSystem =
          {
            pkgs,
            ...
          }:
          {
            # Apps (`nix run`)
            apps = import ./apps { inherit pkgs; };

            # Formatter (`nix fmt`)
            formatter = pkgs.nixfmt-tree;
          };

        flake = {
          inherit (inputs) self;

          # Templates
          templates = import ./templates {
            inherit inputs;
          };
        };
      }
    );

  inputs = {
    # Nixpkgs
    nixpkgs = {
      url = "github:nixos/nixpkgs/nixos-unstable";
    };

    # Keep Aurora's own nixpkgs, so its kernel and Mesa come from its cache.
    aurora.url = "github:aurora-silicon/nixos-aurora/channel-testing";

    # Generalized Apple Silicon CLPC/thermal/power/scheduler fork branches
    linux-aurora = {
      url = "github:conroy-cheers/linux/clpc-refactor";
      flake = false;
    };
    aura-clpc = {
      url = "github:conroy-cheers/aura/clpc-adt-handoff";
      flake = false;
    };

    gravity-nix = {
      url = "github:Youwes09/gravity-nix";
      inputs.flake-compat.follows = "";
      inputs.nixpkgs.follows = "nixpkgs";
    };

    # Firmware source of truth. Keep this non-flake input locked with its
    # submodules so the firmware, keycodes, schemas, and config catalog always
    # come from the same QMK revision.
    qmk = {
      url = "git+https://github.com/qmk/qmk_firmware.git?submodules=1";
      flake = false;
    };

    determinate = {
      url = "https://flakehub.com/f/DeterminateSystems/determinate/*";
    };

    nixos-generators = {
      url = "github:nix-community/nixos-generators";
      inputs.nixpkgs.follows = "nixpkgs";
    };

    flake-parts = {
      url = "github:hercules-ci/flake-parts";
      inputs.nixpkgs-lib.follows = "nixpkgs";
    };

    dream2nix = {
      url = "github:nix-community/dream2nix";
      inputs.nixpkgs.follows = "nixpkgs";
    };

    # Nix on Droid
    nix-on-droid = {
      url = "github:t184256/nix-on-droid";
      # url = "github:t184256/nix-on-droid/master";
      inputs.nixpkgs.follows = "nixpkgs";
      inputs.home-manager.follows = "home-manager";
    };

    # Nix Darwin
    nix-darwin = {
      url = "github:nix-darwin/nix-darwin";
      inputs.nixpkgs.follows = "nixpkgs";
    };

    mac-app-util.url = "github:hraban/mac-app-util";

    # Home Manager
    home-manager = {
      url = "github:nix-community/home-manager";
      inputs.nixpkgs.follows = "nixpkgs";
    };

    flake-compat = {
      url = "github:inclyc/flake-compat";
      flake = false;
    };

    impermanence = {
      url = "github:nix-community/impermanence";
    };

    nix-topology = {
      url = "github:oddlama/nix-topology";
      inputs.nixpkgs.follows = "nixpkgs";
    };

    nix-lib-net = {
      url = "github:reo101/nix-lib-net";
    };

    yants = {
      url = "git+https://code.tvl.fyi/depot.git:/nix/yants.git";
      flake = false;
    };

    infuse = {
      url = "git+https://codeberg.org/amjoseph/infuse.nix";
      flake = false;
    };

    nix-monitored = {
      url = "github:ners/nix-monitored";
      inputs.nixpkgs.follows = "nixpkgs";
    };

    disko = {
      url = "github:nix-community/disko";
      inputs.nixpkgs.follows = "nixpkgs";
    };

    steam-frame-nixos = {
      url = "github:conroy-cheers/steam-frame-nixos/cdsp-generic-runtime";
      inputs.nixpkgs.follows = "nixpkgs";
      inputs.home-manager.follows = "home-manager";
      inputs.disko.follows = "disko";
    };

    jovian-nixos = {
      url = "github:Jovian-Experiments/Jovian-NixOS";
      inputs.nixpkgs.follows = "nixpkgs";
    };

    deploy-rs = {
      url = "github:serokell/deploy-rs";
      inputs.nixpkgs.follows = "nixpkgs";
    };

    agenix = {
      url = "github:ryantm/agenix";
      inputs = {
        nixpkgs.follows = "nixpkgs";
      };
    };

    ragenix = {
      url = "github:yaxitech/ragenix";
      inputs.agenix.follows = "agenix";
      inputs.nixpkgs.follows = "nixpkgs";
    };

    agenix-rekey = {
      url = "github:oddlama/agenix-rekey";
      inputs.nixpkgs.follows = "nixpkgs";
    };

    agenix-template.url = "github:jhillyerd/agenix-template/1.0.0";

    nix-jetbrains-plugins = {
      url = "github:theCapypara/nix-jetbrains-plugins";
      inputs.nixpkgs.follows = "nixpkgs";
    };

    # Nix User Repository
    nur = {
      url = "github:nix-community/NUR";
      inputs.nixpkgs.follows = "nixpkgs";
    };

    spicetify-nix = {
      url = "github:the-argus/spicetify-nix";
    };

    hardware = {
      url = "github:nixos/nixos-hardware";
    };

    nix-colors = {
      url = "github:misterio77/nix-colors";
    };

    neovim-nightly-overlay = {
      url = "github:nix-community/neovim-nightly-overlay";
      inputs.nixpkgs.follows = "nixpkgs";
    };

    zig-overlay = {
      url = "github:mitchellh/zig-overlay";
      inputs.nixpkgs.follows = "nixpkgs";
    };

    zls-overlay = {
      url = "github:zigtools/zls";
      inputs.nixpkgs.follows = "nixpkgs";
    };

    wired = {
      url = "github:Toqozz/wired-notify";
      inputs.nixpkgs.follows = "nixpkgs";
    };

    ags.url = "github:Aylur/ags/v1";
    aagl.url = "github:ezKEa/aagl-gtk-on-nix";
    aagl.inputs.nixpkgs.follows = "nixpkgs";
    superfile.url = "github:yorukot/superfile";
    stylix.url = "github:conroy-cheers/stylix/allow-custom-palette-generator";
    swww.url = "github:LGFae/swww";
    nixvim = {
      url = "github:nix-community/nixvim";
      inputs.nixpkgs.follows = "nixpkgs";
    };

    nixcraft = {
      url = "github:loystonpais/nixcraft";
      inputs.nixpkgs.follows = "nixpkgs";
    };

    hyprland = {
      url = "github:hyprwm/Hyprland";
      inputs.nixpkgs.follows = "nixpkgs";
    };
    hyprland-plugins = {
      url = "github:hyprwm/hyprland-plugins";
      inputs.hyprland.follows = "hyprland";
      inputs.nixpkgs.follows = "hyprland";
    };

    pkl-flake = {
      url = "github:capslock/pkl-flake";
      inputs.nixpkgs.follows = "nixpkgs";
    };

    vscode-server = {
      url = "github:nix-community/nixos-vscode-server";
      flake = false;
    };

    nix-vscode-extensions = {
      url = "github:nix-community/nix-vscode-extensions";
      inputs.nixpkgs.follows = "nixpkgs";
    };

    waveforms = {
      url = "github:liff/waveforms-flake";
      inputs.nixpkgs.follows = "nixpkgs";
    };

    j-link = {
      url = "github:liff/j-link-flake";
      inputs.nixpkgs.follows = "nixpkgs";
    };

    affinity = {
      url = "github:mrshmllow/affinity-nix";
      inputs.nixpkgs.follows = "nixpkgs";
    };

    direnv-instant = {
      url = "github:Mic92/direnv-instant";
      inputs.nixpkgs.follows = "nixpkgs";
    };

    andromeda-shell-config = {
      url = "git+ssh://git@github.com/andromeda-robotic/shell-config.git";
      inputs.nixpkgs.follows = "nixpkgs";
    };

    tinymux = {
      url = "github:conroy-cheers/tinymux";
      inputs.nixpkgs.follows = "nixpkgs";
    };

    sigma-studio = {
      url = "github:conroy-cheers/sigma-studio";
      inputs.nixpkgs.follows = "nixpkgs";
    };

    # Provisional: tracks the performance branch until it is merged. Keep its own
    # nixpkgs, which the tested Wine and data builds come from.
    ista.url = "github:conroy-cheers/ista/go-fast-mode";

    solidcraft = {
      url = "github:tangency-labs/solidcraft";
      inputs.nixpkgs.follows = "nixpkgs";
    };

    llm-agents = {
      url = "github:numtide/llm-agents.nix";
      inputs.nixpkgs.follows = "nixpkgs";
    };

    codex-flake = {
      url = "github:conroy-cheers/codex-flake";
      inputs.nixpkgs.follows = "nixpkgs";
    };

    codex-desktop-linux = {
      url = "github:ilysenko/codex-desktop-linux";
      inputs.nixpkgs.follows = "nixpkgs";
    };

    weave = {
      url = "github:ataraxy-labs/weave";
      inputs.nixpkgs.follows = "nixpkgs";
    };

    nvf = {
      url = "github:notashelf/nvf";
      # inputs.nixpkgs.follows = "nixpkgs";
    };

    ghostty = {
      url = "github:ghostty-org/ghostty";
      inputs.nixpkgs.follows = "nixpkgs";
    };

    nix-homebrew = {
      url = "github:zhaofengli/nix-homebrew";
    };
    homebrew-core = {
      url = "github:homebrew/homebrew-core";
      flake = false;
    };
    homebrew-cask = {
      url = "github:homebrew/homebrew-cask";
      flake = false;
    };

    prusa-slicer-profiles = {
      url = "github:mjonuschat/PrusaSlicer-Profiles";
      flake = false;
    };

    # nixpkgs dropped the Astal ecosystem (2026-09-18); use upstream's flake.
    astal = {
      url = "github:aylur/astal";
      inputs.nixpkgs.follows = "nixpkgs";
    };

    colorshell = {
      url = "github:conroy-cheers/colorshell/fix/gtk-blur-and-first-run";
      inputs.nixpkgs.follows = "nixpkgs";
      inputs.home-manager.follows = "home-manager";
    };

    walbridge = {
      url = "github:conroy-cheers/walbridge";
      inputs.nixpkgs.follows = "nixpkgs";
    };

    ultramoji-4d = {
      url = "github:conroy-cheers/ultramoji-4d";
    };

    corncheese-server = {
      url = "github:conroy-cheers/corncheese-server-config";
      inputs.nixpkgs.follows = "nixpkgs";
      inputs.ragenix.follows = "ragenix";
    };

    wotbox = {
      url = "github:conroy-cheers/wotbox";
      inputs.nixpkgs.follows = "nixpkgs";
    };

    openwrt-imagebuilder = {
      url = "github:astro/nix-openwrt-imagebuilder";
      inputs.nixpkgs.follows = "nixpkgs";
    };

    dewclaw = {
      url = "github:MakiseKurisu/dewclaw";
      inputs.nixpkgs.follows = "nixpkgs";
    };
  };

  nixConfig = {
    extra-substituters = [
      "https://cache.corncheese.org/nix-cache"
    ];
    extra-trusted-public-keys = [
      "nix-cache:kWK431WqAGFMswlTp4Y6XEC3eNTE0awBqtI/PWylnTg="
    ];
  };
}
