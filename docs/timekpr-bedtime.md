# Timekpr bedtime

Enable this module on the one workstation whose desktop should be locked at bedtime.
Set the options below in that host’s configuration. The flake already discovers
the module for its NixOS hosts. The baseline is the workstation’s
policy until it accepts a valid schedule, including when the publisher is offline.
Choose hours explicitly and keep a separate, tested administrator login.

```nix
services.timekpr-bedtime = {
  enable = true;
  user = "<local non-admin account>";
  endpoint = "<schedule HTTPS URL>";
  baseline = (builtins.fromJSON (builtins.readFile ./bedtime-baseline.json)).days;
  # bearerTokenFile = config.age.secrets.bedtime-schedule-token.path;
};
```

Use [the example schedule](../modules/nixos/timekpr-bedtime/example-schedule.json)
as a starting point for the host-local baseline. Keep the managed account out of
`wheel`, `timekpr`, and any other group or rule that grants administrative access.
Keep all seven weekdays enabled in Timekpr for that account. The module owns lock
mode and allowed hours. Existing Timekpr usage quotas and PlayTime settings can
still impose additional restrictions. Use an account with its default Timekpr
quotas and PlayTime off for bedtime-only behavior.

Timekpr creates its user configuration and accounting files on the first tracked
graphical login. For first enrollment, use a fresh Timekpr profile and sign in
during an allowed window. A sync before those files exist fails visibly and
retries. On a host with an ephemeral root, persist both `/var/lib/timekpr`
and `/var/lib/timekpr-bedtime` using the host's existing impermanence configuration.

## Publishing from Home Assistant

Expose a read-only HTTPS GET on your home server that returns HTTP 200 with the
complete JSON document and `Content-Type: application/json`. Use a separate
authenticated write endpoint for Home Assistant. An automation can collect the
household's bedtime settings, render the seven days with `to_json`, and send the
result to that write endpoint with [RESTful Command](https://www.home-assistant.io/integrations/rest_command/).
On the server, validate the new document and replace the served file atomically.
The following automation action shape assumes the automation already has a
`bedtime_days` map and that the server accepts authenticated PUT. Store the
write URL and Authorization header in [Home Assistant secrets](https://www.home-assistant.io/docs/configuration/secrets/).

```yaml
rest_command:
  publish_workstation_bedtime:
    url: !secret bedtime_schedule_write_url
    method: PUT
    headers:
      authorization: !secret bedtime_schedule_write_authorization
    content_type: application/json
    payload: "{{ {'version': 1, 'days': days} | to_json }}"
```

```yaml
- action: rest_command.publish_workstation_bedtime
  data:
    days: "{{ bedtime_days }}"
```

Use the same schema for the [example JSON](../modules/nixos/timekpr-bedtime/example-schedule.json),
the GET response, and the local baseline file. Times are local to the workstation
and follow its timezone and daylight-saving changes. Each day must have at least
one allowed window. Start is inclusive and end is exclusive. Use `24:00` only
as an end. Split windows at midnight across the corresponding day keys. For
example, the sample Friday night continues into Saturday from `00:00` to
`00:30`. Order windows by start time and avoid overlap. Timekpr models each hour
with one contiguous interval, so two separate pieces of the same hour are invalid.

Supply a read-only bearer credential to the workstation through `bearerTokenFile`
when authentication is required. The file contains the token, with an optional
final newline. Credentials are read through systemd and passed to curl over stdin.
A missing credential fails the fetch after the local policy is reconciled.
Keep the URL free of credentials and query parameters. The workstation validates
HTTPS with its system trust store and accepts a direct HTTP 200 response up to
8 KiB with a ten-second fetch deadline. Its only network operation is the outbound
GET. Home Assistant needs access to the publisher only.

## Enforcement and recovery

The systemd timer starts about 15 seconds after boot and retries about two minutes
after the previous run finishes. Each run first reconciles Timekpr with the
accepted schedule or local baseline, then fetches a possible replacement. This
also repairs drift after a daemon restart or an interrupted apply. Network
recovery takes effect on the next successful poll. A previously accepted
schedule stays in force during an outage, with no automatic expiry. At first
boot or enrollment there can be a gap before the timer applies its local policy.

This uses the local administrative D-Bus methods behind `timekpra`. At
the pinned version, `--setlockouttype USER lock` selects the desktop lock and
`--setallowedhours USER DAY HOURS` replaces one ISO weekday's per-hour intervals.
The daemon immediately reloads each changed day for a logged-in user. A brief
mixed live schedule is possible while days are written separately, including
during rollback. The updater compares saved settings through D-Bus before
replacing its private cache by atomic rename. If apply or cache write fails, it
tries to restore the previous schedule immediately. If rollback fails or the
process is interrupted, the next run reconciles against the old cache or baseline
before any fetch. Fetch and validation failures also produce a failed service run.
Updater logs omit credentials, response bodies and allowed hours. The packaged
daemon is patched to omit its normal full user configuration dump.

Timekpr requests a logind session lock, keeping the desktop and applications
running. It repeats the request if the active graphical session is unlocked
outside the allowed window. Its default enforcement loop runs about every three
seconds. It can start warnings near a scheduled boundary and applies a roughly
15-second countdown when an active session first becomes restricted. A newly
published change can also wait for the next poll, and an immediate restriction can
skip earlier warnings. Timekpr's desktop client and a working notification daemon
are needed for visible warnings. Start `timekprc` in the desktop session if it
doesn't process the packaged XDG autostart entry.

Lock mode needs a tracked graphical logind session and a locker that handles
logind's lock request. A working manual lock shortcut alone is insufficient.
The repo has multiple Hyprland setups. For Hyprland with hypridle, check its
`lock_cmd` integration. On a Colorshell setup, verify its logind lock handler.
Confirm lock, unlock and relock in a disposable graphical session before relying
on bedtime. TTYs and SSH are outside Timekpr's default graphical tracking.
This is a self-control lock with password-based unlock and a short relock delay,
and the morning window still requires a normal unlock.

Use `systemctl status timekpr-bedtime.service` and
`journalctl -u timekpr-bedtime.service` to diagnose polling. For manual recovery
from the separate administrator account, stop `timekpr-bedtime.timer` and
`timekpr-bedtime.service` before changing the account's policy in the Timekpr
admin UI. Stopping the timer alone leaves the last written policy active.
Stopping `timekpr.service` stops further enforcement while it stays stopped.
The user can then unlock at their locker. If the cache is corrupt or if you
explicitly want to fall back to the baseline, stop the timer and sync service and
move the managed account's cache file out of `/var/lib/timekpr-bedtime`. When
the timer starts again, it will apply the baseline and accept the next valid
publisher response.

Run the local fixture tests without starting any services.

```sh
python3 -B -m unittest discover -s modules/nixos/timekpr-bedtime -v
```
