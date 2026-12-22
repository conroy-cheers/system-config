# Keep the complete kernel ABI from the J713 installation together. Unpack
# the upstream artifacts without running RPM scriptlets or touching the ESP.
{
  lib,
  runCommand,
  fetchurl,
  libarchive,
  kmod,
  features ? { },
  ...
}:
let
  version = "7.3.0";
  release = "${version}-544.gravity.fc44.aarch64";
  modDirVersion = "${release}+16k";
  rpms =
    lib.mapAttrsToList
      (
        part: hash:
        fetchurl {
          url = "https://download.copr.fedorainfracloud.org/results/adevwithanidea/gravity/fedora-44-aarch64/Packages/k/kernel-16k-${part}-${release}.rpm";
          inherit hash;
        }
      )
      {
        core = "sha256-3zuXZmBCx28veHRgYWUDAh4GiIxXdm/DrGbPxGnJLgc=";
        modules-core = "sha256-obgo5E0fzUzHKowfb95wpgt/C6hTQZWrujMSY5XzTtE=";
        modules = "sha256-Pz8JfjM4aSUCyMpLUhm0bxygr4OgxdaMNxHL6NYFo5o=";
        modules-extra = "sha256-f3STORecblq8hz9deDSuiYjgdhKBvJKjxfdO68uycgY=";
      };
in
runCommand "linux-gravity-${release}"
  {
    inherit version;
    outputs = [
      "out"
      "configfile"
    ];
    nativeBuildInputs = [
      libarchive
      kmod
    ];
    passthru = {
      inherit modDirVersion;
      # The Gravity RPM ships an ARM64 EFI zboot image with CONFIG_EFI_STUB.
      features = features // {
        efiBootStub = true;
      };
      isModular = true;
      # Options that NixOS modules assert on, both =y in the RPM's config.
      config.isSet = lib.flip lib.elem [
        "MODULES"
        "SWAP"
      ];
      config.isYes = lib.flip lib.elem [
        "MODULES"
        "SWAP"
      ];
      buildDTBs = false;
      target = "Image";
      kernelAtLeast = lib.versionAtLeast version;
      kernelOlder = lib.versionOlder version;
    };
    meta.platforms = [ "aarch64-linux" ];
  }
  ''
    for rpm in ${lib.escapeShellArgs rpms}; do
      bsdtar -xf "$rpm"
    done
    tree=lib/modules/${modDirVersion}
    mkdir -p "$out/$tree"
    cp "$tree/vmlinuz" "$out/Image"
    cp "$tree/config" "$configfile"
    cp -r "$tree"/{kernel,modules.builtin,modules.builtin.modinfo,modules.order} "$out/$tree/"
    depmod -b "$out" ${modDirVersion}
  ''
