# Run with: nix eval --impure --json --expr 'import ./modules/flake/pkgs/tests.nix { }'
{
  flake ? builtins.getFlake (toString ../../..),
}:
let
  inherit (flake.inputs.nixpkgs) lib;
  probe =
    variant:
    let
      # Replace the Rust builder to observe the package set actually used by
      # each upstream recipe, without building the applications.
      pkgs = flake.pkgs.x86_64-linux.${variant}.extend (
        final: prev: {
          rustPlatform = prev.rustPlatform // {
            buildRustPackage = _: {
              inherit (final.config) cudaSupport cudaCapabilities rocmSupport;
              hostOverlay = true;
            };
          };
        }
      );
    in
    lib.mapAttrs
      (
        _:
        lib.getAttrs [
          "cudaSupport"
          "cudaCapabilities"
          "rocmSupport"
          "hostOverlay"
        ]
      )
      {
        solidcraft = pkgs.flakePackages.solidcraft.default;
        llm-agents = pkgs.flakePackages.llm-agents.ccusage;
      };
  expected = settings: {
    solidcraft = settings // {
      hostOverlay = true;
    };
    llm-agents = settings // {
      hostOverlay = true;
    };
  };
in
lib.runTests {
  testCuda = {
    expr = probe "withCuda86";
    expected = expected {
      cudaSupport = true;
      cudaCapabilities = [ "8.6" ];
      rocmSupport = false;
    };
  };
  testDefault = {
    expr = probe "default";
    expected = expected {
      cudaSupport = false;
      cudaCapabilities = [ ];
      rocmSupport = false;
    };
  };
  testRocm = {
    expr = probe "withRocm";
    expected = expected {
      cudaSupport = false;
      cudaCapabilities = [ ];
      rocmSupport = true;
    };
  };
}
