{
  lib,
  meta,
  ...
}:

let
  sshIdentities = import ../../../modules/common/corncheese-development/ssh-identities.nix;
  bridgeIp = "10.1.1.32";
  staMac = "94:83:c4:bd:0b:32";
in
{
  deploy = {
    host = bridgeIp;
    rebootAllowance = 90;
    rollbackTimeout = 90;
    sshConfig = {
      IdentitiesOnly = true;
      IdentityFile = "~/.ssh/${sshIdentities.conroy-home.fileName}";
      # floznet-7 (EAP620-HD) drops non-interactive OpenSSH DSCP CS1 packets.
      IPQoS = "none";
    };
  };

  ageSecrets.file = lib.repoSecret "openwrt/flint2/secrets.json.age";
  users.root.hashedPasswordSecret = "root_password_hash";

  firmware = {
    managePackagesInImage = true;
    # Fallback wired management IP on clean flashes (separate from 10.1.0.0/22).
    bootstrapLanIp = "192.168.99.1/24";
    authorizedKeys = [
      sshIdentities.conroy-home.publicKey
    ];
    packages = [
      "bind-dig"
      "ca-bundle"
      "ca-certificates"
      "luci"
      "luci-app-attendedsysupgrade"
      "luci-proto-relay"
      "luci-ssl"
      "owut"
      "relayd"
      "tcpdump"
    ];
    disabledServices = [
      "dnsmasq"
      "odhcpd"
    ];
    enabledServices = [
      "relayd"
    ];
  };

  # Retain stock OpenWrt / LuCI / bootloader UCI configs rather than deleting them.
  uci.retain = [
    "attendedsysupgrade"
    "luci"
    "rpcd"
    "ubihealthd"
    "ubootenv"
    "ucitrack"
    "uhttpd"
  ];

  uci.settings = {
    system = {
      system = [
        {
          hostname = meta.hostname;
          timezone = "GMT0";
          zonename = "UTC";
          ttylogin = false;
          log_size = 128;
          urandom_seed = 0;
        }
      ];

      timeserver.ntp = {
        enabled = true;
        enable_server = false;
        server = [
          "0.openwrt.pool.ntp.org"
          "1.openwrt.pool.ntp.org"
          "2.openwrt.pool.ntp.org"
          "3.openwrt.pool.ntp.org"
        ];
      };
    };

    dropbear = {
      dropbear.main = {
        enable = true;
        PasswordAuth = "off";
        RootPasswordAuth = "off";
        Port = 22;
      };
    };

    network = {
      globals.globals = {
        dhcp_default_duid = "00042d596474e1234a708e5664d7073f5e7a";
        ula_prefix = "fddc:bce0:4883::/48";
      };

      # Bridge all 6 Ethernet ports (both 2.5G ports lan1+eth1 and 1G lan2-lan5).
      device = [
        {
          name = "br-lan";
          type = "bridge";
          bridge_empty = true;
          ports = [
            "lan1"
            "lan2"
            "lan3"
            "lan4"
            "lan5"
            "eth1"
          ];
        }
      ];

      interface = {
        loopback = {
          device = "lo";
          proto = "static";
          ipaddr = [ "127.0.0.1/8" ];
        };

        # Wired fallback management subnet (must not overlap 10.1.0.0/22).
        lan = {
          device = "br-lan";
          proto = "static";
          ipaddr = [ "192.168.99.1/24" ];
        };

        # 5 GHz Wi-Fi uplink to floznet-7; receives pinned 10.1.1.32/22 from tdns.lan.
        wwan = {
          proto = "dhcp";
          hostname = meta.hostname;
        };

        # relayd pseudo-bridge exposing Ethernet ports directly on floznet-7 LAN.
        stabridge = {
          proto = "relay";
          network = [
            "lan"
            "wwan"
          ];
          ipaddr = bridgeIp;
          forward_bcast = true;
          forward_dhcp = true;
        };
      };
    };

    wireless = {
      "wifi-device" = {
        radio0 = {
          type = "mac80211";
          path = "platform/soc/18000000.wifi";
          band = "2g";
          # Non-overlapping with floznet-7 (ch 11) and neighbors (ch 5).
          channel = 1;
          htmode = "HE20";
          txpower = 20;
          country = "AU";
          cell_density = 0;
          disabled = false;
        };

        radio1 = {
          type = "mac80211";
          path = "platform/soc/18000000.wifi+1";
          band = "5g";
          # Match floznet-7's 5 GHz channel (ch 36, 80 MHz) so hostapd gets a
          # valid initial VHT/HE80 center channel alongside the STA interface.
          channel = 36;
          htmode = "HE80";
          txpower = 20;
          country = "AU";
          disabled = false;
        };
      };

      "wifi-iface" = {
        wwan = {
          device = "radio1";
          network = "wwan";
          mode = "sta";
          ssid = "floznet-7";
          encryption = "psk2";
          key._secret = "floznet_7_key";
          macaddr = staMac;
        };

        ap_2g = {
          device = "radio0";
          network = "lan";
          mode = "ap";
          ssid = "floznet-ext";
          encryption = "psk2";
          key._secret = "floznet_7_key";
          ieee80211r = true;
          ft_over_ds = false;
          ft_psk_generate_local = true;
        };

        ap_5g = {
          device = "radio1";
          network = "lan";
          mode = "ap";
          ssid = "floznet-ext";
          encryption = "sae-mixed";
          key._secret = "floznet_7_key";
          # Explicit locally-administered MAC so ap_5g (sorted before wwan)
          # never claims phy1's base MAC reserved for wwan (94:83:c4:bd:0b:32).
          macaddr = "96:83:c4:bd:0b:32";
          ocv = 0;
          ieee80211r = true;
          ft_over_ds = false;
          ft_psk_generate_local = true;
        };
      };
    };

    # Disable local DHCP/RA completely; tdns.lan serves all bridged Ethernet clients.
    dhcp = {
      dhcp = {
        lan = {
          interface = "lan";
          ignore = true;
          dhcpv4 = "disabled";
          dhcpv6 = "disabled";
          ra = "disabled";
        };

        wwan = {
          interface = "wwan";
          ignore = true;
        };
      };
    };

    # Permissive bridge firewall: no NAT, no filtering between lan and wwan.
    firewall = {
      defaults = [
        {
          syn_flood = true;
          input = "ACCEPT";
          output = "ACCEPT";
          forward = "ACCEPT";
        }
      ];

      zone = {
        lan = {
          name = "lan";
          input = "ACCEPT";
          output = "ACCEPT";
          forward = "ACCEPT";
          masq = false;
          mtu_fix = false;
          network = [
            "lan"
            "wwan"
          ];
        };
      };
    };
  };
}
