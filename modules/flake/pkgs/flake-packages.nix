{ inputs }:
let
  # Re-evaluate flakes that construct packages from nixpkgs.legacyPackages.
  # Keep their locked inputs and source metadata, and tie self to the new
  # outputs so package aliases and dependencies use the same package set.
  # This does not affect flakes that instead `import nixpkgs { ...; }`.
  fromLegacyPackages =
    input: pkgs:
    let
      inherit (pkgs.stdenv.hostPlatform) system;
      outputs = (import (input + "/flake.nix")).outputs (
        input.inputs
        // {
          self = input // outputs;
          nixpkgs = input.inputs.nixpkgs // {
            legacyPackages = input.inputs.nixpkgs.legacyPackages // {
              ${system} = pkgs;
            };
          };
        }
      );
    in
    outputs.packages.${system};
in
{
  # Prefer an upstream overlay that builds against its consumer's package set.
  llm-agents = pkgs: (pkgs.extend inputs.llm-agents.overlays.shared-nixpkgs).llm-agents;

  solidcraft = fromLegacyPackages inputs.solidcraft;
}
