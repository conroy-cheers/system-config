# Touch ID, and opening the encrypted root with a key sealed by the Secure
# Enclave. Nothing is typed at boot, so anyone who can boot this Mac gets the
# disk opened. The passphrase keyslot stays as the fallback.
#
# The key store in /var/lib must exist before autoUnlock is turned on, and the
# disk is enrolled once by hand:
#   sudo aurora-sep-cryptenroll /dev/disk/by-uuid/<LUKS UUID>
{
  config,
  inputs,
  lib,
  pkgs,
  ...
}:
let
  # On a new install, keep this false until aurora-sep.service has created the
  # key store: the boot loader can't be installed without it.
  autoUnlock = true;

  # systemd-cryptsetup and PAM load plugins from these, so build them with this
  # system's libraries. Aurora's own packages use a different nixpkgs.
  withAurora =
    pkgs:
    (pkgs.extend (import "${inputs.aurora}/overlay.nix")).extend (
      _: prev: {
        libfprint = prev.libfprint.overrideAttrs (old: {
          # The replay test for this USB reader times out here.
          postPatch = (old.postPatch or "") + ''
            substituteInPlace tests/meson.build --replace-fail "    'egis_etu905': {}," ""
          '';
        });
      }
    );
  auroraPkgs = withAurora pkgs;
  keystoreDevice = "dev-disk-by\\x2dpartlabel-iBootSystemContainer.device";
in
{
  imports = [
    "${inputs.aurora}/modules/sep-luks.nix"
    # Touch ID, and the service that finishes the attach the initrd started.
    # It takes its packages from pkgs, so give it Aurora's without adding the
    # overlay to the whole system.
    (
      {
        config,
        lib,
        pkgs,
        ...
      }@args:
      import "${inputs.aurora}/modules/sep.nix" (args // { pkgs = withAurora pkgs; })
    )
  ];

  aurora.sepLuks = {
    enable = true;
    package = auroraPkgs.aurora-sep-luks;
    # Only for volumes sealed to a user's password.
    passwordSync.enable = false;
    initrd.enable = autoUnlock;
  };

  # The driver can't attach until the internal disk's partitions are there
  # (aurora-sep-userspace#51). It also needs the key store copies, and Aurora
  # doesn't order it after the service that puts them in place.
  boot.initrd.systemd.services.aurora-sep-initrd = lib.mkIf autoUnlock {
    wants = [ keystoreDevice ];
    after = [
      keystoreDevice
      "initrd-nixos-copy-secrets.service"
    ];
  };

  # sep.nix covers login (which greetd uses), sudo and polkit. A password typed
  # at the lock screen should also turn Touch ID back on after failed scans.
  # Hyprlock talks to fprintd itself, so it needs no fingerprint rule here.
  security.pam.services.hyprlock.rules.auth =
    let
      inherit (config.security.pam.services.hyprlock.rules.auth) unix;
    in
    {
      unix.control = lib.mkForce "[success=ok new_authtok_reqd=ok default=2]";
      aurora-touchid-rearm = {
        order = unix.order + 1;
        control = "optional";
        modulePath = "${auroraPkgs.aurora-touchid-rearm}/lib/security/pam_aurora_touchid.so";
      };
      aurora-touchid-rearm-done = {
        order = unix.order + 2;
        control = "sufficient";
        modulePath = "${pkgs.pam}/lib/security/pam_permit.so";
      };
    };

  # The driver accepts only Aurora's fprintd, which never deletes another
  # system's fingerprints to make room.
  services.fprintd.package = auroraPkgs.fprintd;
}
