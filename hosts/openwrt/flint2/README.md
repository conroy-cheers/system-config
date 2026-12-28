# `flint2` (GL.iNet GL-MT6000 / OpenWrt Wi-Fi Bridge & Repeater)

`flint2` runs as a 5 GHz Wi-Fi-to-Ethernet `relayd` bridge + dual-band Wi-Fi
repeater uplinked to `floznet-7` (`10.1.0.0/22`), exposing all 6 Ethernet ports
(`lan1`–`lan5` + `eth1`, including both 2.5GbE ports) and the dual-band
`floznet-ext` SSID directly onto the main LAN:

- **Management IP:** `10.1.1.32` (`flint2.lan`, reserved in Technitium `tdns.lan`
  for 5 GHz STA MAC `94:83:c4:bd:0b:32`).
- **Wired rescue fallback:** `192.168.99.1/24` on `br-lan` (plug directly into
  any Ethernet port with a static `192.168.99.x/24` address if `floznet-7` is
  unreachable).
- **Firmware (`nix-openwrt-imagebuilder`):** OpenWrt `25.12.7` with `relayd`,
  `luci-proto-relay`, `luci-ssl`, `tcpdump`, `bind-dig`, `owut`, and
  `conroy-home` SSH keys baked into SquashFS (`dnsmasq` and `odhcpd` disabled).
- **Configuration (`dewclaw`):** Declarative UCI (`/etc/config/*`), SSH keys,
  and `root` password hash deployed over SSH with atomic `/overlay/upper`
  rollback.
- **Secrets (`rage`):** Encrypted at
  `secrets/master/openwrt/flint2/secrets.json.age` (`root_password_hash`,
  `floznet_7_key`), decrypted at deploy time via `secrets/yubikey.hmac`
  (override with `OPENWRT_AGE_IDENTITY=/path/to/key`).

## Inspect & Build

```bash
# Inspect rendered UCI config (secrets stay as @secret_...@ placeholders)
nix build .#openwrtConfigurations.flint2.config.build.configFile --print-out-paths
cat result

# Build OpenWrt sysupgrade firmware image (x86_64-linux)
nix build .#openwrtConfigurations.flint2.firmware --print-out-paths
ls -lh result/
```

## Deploy Configuration (`dewclaw`)

```bash
# Live reload without rebooting (with automatic overlay rollback on failure)
nix run .#deploy-flint2 -- --reload

# Full deploy with reboot + confirmation rollback
nix run .#deploy-flint2
```

Direct fallback (bypasses `perSystem.apps` if an unrelated NixOS host is mid-edit):

```bash
"$(nix build --no-link --print-out-paths .#openwrtConfigurations.flint2.deploy)/bin/deploy-flint2" --reload
```

## Flash Firmware (`sysupgrade`)

```bash
# Upload image, verify sha256, and run `sysupgrade -T` without flashing
nix run .#flash-flint2 -- --dry-run

# Upgrade firmware while preserving overlay config
nix run .#flash-flint2

# Clean flash (`sysupgrade -n`), then re-apply declarative config
nix run .#flash-flint2 -- --clean
nix run .#deploy-flint2 -- --target 192.168.99.1 --no-host-key-checking
```

Direct fallback (bypasses `perSystem.apps`):

```bash
"$(nix build --no-link --print-out-paths .#openwrtConfigurations.flint2.flash)/bin/flash-flint2" --dry-run
```

## Updating Secrets

`secrets/master/openwrt/flint2/secrets.json.age` is an age-encrypted JSON object
with keys `root_password_hash` and `floznet_7_key`. To re-encrypt:

```bash
rage -e -r "$(cat secrets/recipient.txt)" -o secrets/master/openwrt/flint2/secrets.json.age
```
