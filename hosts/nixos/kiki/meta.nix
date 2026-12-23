{
  system = "aarch64-linux";
  nixpkgs.variant = "default";
  pubkey = "ssh-ed25519 AAAAC3NzaC1lZDI1NTE5AAAAIH15SumXSRgBeefTORDJK8foGFEDcj334vi8OviNUSse";
  deploy = {
    hostname = "kiki.local";
    sshUser = "conroy";
    user = "root";
    sshOpts = [
      "-o"
      "IdentitiesOnly=yes"
      "-i"
      "~/.ssh/conroy_home.id_ed25519.pub"
    ];
    # Build from the deploying machine, which can reach the aarch64 builder.
    # Kiki is not on that builder's network.
    remoteBuild = false;
    autoRollback = true;
    magicRollback = true;
  };
}
