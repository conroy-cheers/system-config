{ config, lib, ... }:
let
  topology = config.corncheese-server._meta.topology;
  wotboxPath = "/media/music/wotbox";
  endpointFor = service: port: {
    scheme = "http";
    inherit port;
    bindAddress = topology.serviceListenAddress service "127.0.0.1";
  };
in
{
  # Keep Matrix discovery intact. Only the three static site files are
  # linked into the existing document root on sleet. Switching the profile
  # updates them together without restarting nginx.
  systemd.tmpfiles.rules = lib.mkIf config.corncheese-server.matrix.enable (
    map (file: "L /var/lib/matrix-static/${file} - - - - /nix/var/nix/profiles/corncheese-web/${file}")
      [
        "index.html"
        "sim_app.js"
        "sim_app_bg.wasm"
      ]
  );

  corncheese-server._meta.ingress.routes.corncheese-sim = {
    host = "corncheese.org";
    rule = "Host(`corncheese.org`) && (Path(`/`) || Path(`/index.html`) || Path(`/sim_app.js`) || Path(`/sim_app_bg.wasm`))";
    backend.url = "http://${topology.hostAddress "sleet"}:8009";
    auth.mode = "public";
    # Store paths use normalized mtimes and these URLs have no content hash.
    responseHeaders = {
      Cache-Control = "no-store";
      X-Content-Type-Options = "nosniff";
    };
    extraMiddlewares = [ "corncheese-compress" ];
  };

  services.traefik.dynamicConfigOptions.http.middlewares.corncheese-compress =
    lib.mkIf topology.isIngressHost
      { compress.minResponseBodyBytes = 1024; };

  corncheese-server._meta.services = {
    icloud-mail-mcp = {
      endpoint = endpointFor "icloud-mail-mcp" 8781;
      route = {
        host = "mail.corncheese.org";
        auth.mode = "public";
        rateLimit = {
          average = 60;
          burst = 30;
        };
      };
      oidcClient = {
        clientId = "chatgpt-icloud-mail";
        clientName = "ChatGPT iCloud Mail MCP";
        public = true;
        authorizationPolicy = "two_factor";
        requirePkce = true;
        pkceChallengeMethod = "S256";
        redirectUris = [ "https://chatgpt.com/connector/oauth/MpquINjZt3t1" ];
        audience = [ "https://mail.corncheese.org/mcp" ];
        scopes = [
          "openid"
          "profile"
          "email"
          "offline_access"
          "mail.read"
          "mail.send"
        ];
        grantTypes = [
          "authorization_code"
          "refresh_token"
        ];
        responseTypes = [ "code" ];
        lifespan = "chatgpt-mcp";
        accessTokenSignedResponseAlg = "RS256";
        userinfoSignedResponseAlg = "none";
        tokenEndpointAuthMethod = "none";
        consentMode = "explicit";
      };
    };
    bunnings-powerpass-invoices = {
      endpoint = endpointFor "bunnings-powerpass-invoices" 8782;
      route = {
        host = "powerpass.corncheese.org";
        auth.mode = "public";
        rateLimit = {
          average = 30;
          burst = 10;
        };
      };
      oidcClient = {
        clientId = "chatgpt-bunnings-powerpass";
        clientName = "ChatGPT Bunnings PowerPass MCP";
        public = true;
        authorizationPolicy = "two_factor";
        requirePkce = true;
        pkceChallengeMethod = "S256";
        redirectUris = [ "https://chatgpt.com/connector/oauth/ZY3idjoAiEQE" ];
        audience = [ "https://powerpass.corncheese.org/mcp" ];
        scopes = [
          "openid"
          "profile"
          "email"
          "offline_access"
          "powerpass.invoices.read"
        ];
        grantTypes = [
          "authorization_code"
          "refresh_token"
        ];
        responseTypes = [ "code" ];
        lifespan = "chatgpt-mcp";
        accessTokenSignedResponseAlg = "RS256";
        userinfoSignedResponseAlg = "none";
        tokenEndpointAuthMethod = "none";
        consentMode = "explicit";
      };
    };
    ultramoji = {
      endpoint = endpointFor "ultramoji" 8765;
      route = {
        host = "ultramoji.corncheese.org";
        auth.mode = "public";
        backend.url = "http://127.0.0.1:8765";
      };
    };
    pancakeslicer = {
      endpoint = endpointFor "pancakeslicer" 6868;
      route = {
        host = "slicer.home.conroycheers.me";
        auth.mode = "forwardAuth";
        auth.policy = "one_factor";
      };
    };
    wotbox = {
      endpoint = endpointFor "wotbox" 8780;
      route = {
        host = "home.conroycheers.me";
        path = wotboxPath;
        stripPrefix = [ wotboxPath ];
        auth.mode = "forwardAuth";
        auth.policy = "one_factor";
      };
      homepage = {
        section = "Media";
        order = 110;
        name = "Wotbox";
        route = "wotbox";
        icon = "mdi-music-box-multiple";
        description = "Music tracker search and downloads";
      };
    };
  };

  corncheese-server.auth.authelia.oidcScopes = {
    "mail.read".claims = [ ];
    "mail.send".claims = [ ];
    "powerpass.invoices.read".claims = [ ];
  };
}
