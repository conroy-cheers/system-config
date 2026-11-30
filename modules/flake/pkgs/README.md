# Flake input packages

Use `pkgs.flakePackages.<input>.<package>` for input packages registered in
[`flake-packages.nix`](./flake-packages.nix). These providers receive the host's
configured `pkgs`, including CUDA/ROCm settings, capability lists and overlays.
Home Manager shares the system package set, so the same interface works there.

The `flakePackageProviders` flake-module option maps input names to functions
of the form `pkgs: { package = ...; }`. Add providers centrally in
`flake-packages.nix` or from another flake module. Prefer an upstream overlay
that builds with its consumer's package set; `llm-agents` provides one.
For example:

```nix
flakePackageProviders.example = pkgs:
  let shared = pkgs.extend inputs.example.overlays.default;
  in { inherit (shared) example; };
```

For flakes built from `nixpkgs.legacyPackages`, `fromLegacyPackages` re-evaluates
their original outputs with the host's package set for the target system.
It preserves the locked sources, other inputs and recursive `self` references.
SolidCraft uses this adapter.

Inputs have different build interfaces, so each provider must be reviewed.
The legacy-packages adapter cannot configure a flake that uses
`import nixpkgs { ...; }`; use its overlay, package function or another adapter.
Other dependencies imported independently inside a flake also need their own
integration if they must share the host configuration. Direct
`inputs.<input>.packages.<system>` references keep upstream's package set.
`follows` shares source revisions only.

There is no fallback to upstream packages in this namespace: an unregistered
input produces a missing-attribute error. CUDA flags only affect recipes that
support them; they do not add a CUDA backend to software such as SolidCraft.

Run the provider integration tests without building the applications:

```sh
nix eval --impure --json --expr 'import ./modules/flake/pkgs/tests.nix { }'
```

The result is an empty list on success. The tests probe the actual upstream
Rust recipes with CUDA, ROCm and default package sets, and check that a host
overlay reaches both providers.
