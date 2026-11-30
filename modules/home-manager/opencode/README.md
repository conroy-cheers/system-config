# OpenCode profiles

Enable `programs.opencode-profiles.enable` and add named profiles. Each profile
installs a CLI wrapper with its own settings and configuration directory. The
module uses its own namespace because Home Manager already defines
`programs.opencode`, which supports only one configuration. Unlike the Claude and
ChatGPT modules, this module creates no implicit `default` profile.

```nix
programs.opencode-profiles = {
  enable = true;
  profiles.deepseek.settings = {
    model = "deepseek/deepseek-flash";
    enabled_providers = [ "deepseek" ];
    provider.deepseek.options.apiKey = "{file:/run/secrets/deepseek-key}";
  };
};
```

A profile named `default` installs `opencode` and uses `~/.config/opencode`.
Other names install `opencode-<name>` and set `OPENCODE_CONFIG_DIR` to
`~/.config/opencode-<name>`. Override `command`, `configDir`, `package`,
`extraArgs`, `extraPackages`, or `beforeLaunch` per profile. `finalPackage`
exposes the generated wrapper.

`settings` is rendered to a read-only store file and passed through
`OPENCODE_CONFIG`. OpenCode layers it over the profile directory's mutable
`opencode.json`. Project configuration can still override it. The module
defaults `autoupdate` to `false` because Nix manages the package. Use
`{file:...}` substitutions for credentials so that no secret enters the store.
Sessions and `auth.json` stay in OpenCode's shared data directory
(`~/.local/share/opencode`).

The personal development module configures `deepseek` (`opencode-deepseek`).
It uses the same agenix secret as the Codex DeepSeek profile
(`age.secrets."corncheese.deepseek.key"`) and models.dev's built-in `deepseek`
provider, with `deepseek-flash` as the default model. Select Pro with
`opencode-deepseek --model deepseek/deepseek-v4-pro`.
