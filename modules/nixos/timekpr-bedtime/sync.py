"""Reconcile one local Timekpr account with an HTTPS bedtime schedule."""

import argparse
import fcntl
import grp
import json
import os
from pathlib import Path
import pwd
import re
import subprocess
import sys
import tempfile
from urllib.parse import urlsplit


DAYS = ("mon", "tue", "wed", "thu", "fri", "sat", "sun")
WEEKDAYS = tuple(str(day) for day in range(1, 8))
MAX_BYTES = 8192
TIME = re.compile(r"([01][0-9]|2[0-3]):([0-5][0-9])")


class SyncError(Exception):
    pass


def unique_keys(pairs):
    result = {}
    for key, value in pairs:
        if key in result:
            raise SyncError("Schedule contains a duplicate key.")
        result[key] = value
    return result


def minutes(value, *, end=False):
    if end and value == "24:00":
        return 24 * 60
    match = TIME.fullmatch(value) if isinstance(value, str) else None
    if match is None:
        raise SyncError("Schedule contains an invalid local time.")
    return int(match[1]) * 60 + int(match[2])


def decode_schedule(body):
    if len(body) > MAX_BYTES:
        raise SyncError("Schedule exceeds the size limit.")
    try:
        payload = json.loads(body.decode("utf-8"), object_pairs_hook=unique_keys)
    except (ValueError, RecursionError):
        raise SyncError("Schedule is invalid UTF-8 JSON.") from None
    if (
        not isinstance(payload, dict)
        or set(payload) != {"version", "days"}
        or type(payload["version"]) is not int
        or payload["version"] != 1
        or not isinstance(payload["days"], dict)
        or set(payload["days"]) != set(DAYS)
    ):
        raise SyncError("Schedule must use schema version 1 and include all seven days.")

    hours_by_day = {}
    for day, name in zip(WEEKDAYS, DAYS, strict=True):
        windows = payload["days"][name]
        if not isinstance(windows, list) or not 1 <= len(windows) <= 24:
            raise SyncError("Each day needs between 1 and 24 allowed windows.")
        hours = {}
        previous_end = 0
        for window in windows:
            if not isinstance(window, dict) or set(window) != {"start", "end"}:
                raise SyncError("Each allowed window needs a start and end.")
            start = minutes(window["start"])
            end = minutes(window["end"], end=True)
            if start < previous_end or end <= start:
                raise SyncError("Allowed windows must increase in order within one day.")
            previous_end = end

            for hour in range(start // 60, (end - 1) // 60 + 1):
                first = max(start - hour * 60, 0)
                last = min(end - hour * 60, 60)
                key = str(hour)
                if key in hours:
                    if hours[key]["ENDMIN"] != first:
                        raise SyncError("Timekpr allows only one continuous window per hour.")
                    first = hours[key]["STARTMIN"]
                hours[key] = {"STARTMIN": first, "ENDMIN": last, "UACC": 0}
        hours_by_day[day] = hours
    return hours_by_day


def read_bytes(path, size=MAX_BYTES):
    with path.open("rb") as stream:
        return stream.read(size + 1)


def fetch(curl, endpoint, credential):
    try:
        url = urlsplit(endpoint)
        valid = (
            endpoint.isascii() and re.fullmatch(r"https://[!-~]+", endpoint)
            and url.hostname and url.username is None and url.password is None
            and "?" not in endpoint and "#" not in endpoint and "\\" not in endpoint
            and (url.port is None or 1 <= url.port <= 65535)
        )
    except ValueError:
        valid = False
    if not valid:
        raise SyncError("Schedule endpoint must be a plain HTTPS URL.")

    command = [
        curl, "--disable", "--silent", "--fail", "--globoff", "--noproxy", "*",
        "--proto", "=https", "--connect-timeout", "3", "--max-time", "10",
        "--max-filesize", str(MAX_BYTES), "--write-out", "%{http_code}",
    ]
    header = b""
    if credential is not None:
        token = read_bytes(credential, 4096)
        if len(token) > 4096 or not re.fullmatch(rb"[A-Za-z0-9._~+/-]+=*\n?", token):
            raise SyncError("The schedule bearer credential is invalid.")
        header = b"Authorization: Bearer " + token.rstrip(b"\n") + b"\n"
        command.extend(["--header", "@-"])
    command.extend(["--url", endpoint])
    try:
        result = subprocess.run(
            command, input=header, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL,
            timeout=12, check=False,
        )
    except (OSError, subprocess.TimeoutExpired):
        raise SyncError("Schedule fetch failed.") from None
    if result.returncode or result.stdout[-3:] != b"200":
        raise SyncError("Schedule fetch failed or did not return HTTP 200.")
    return result.stdout[:-3]


class Timekpr:
    def __init__(self, user):
        import dbus

        self.user = user
        self.dbus_error = dbus.exceptions.DBusException
        try:
            self.interface = dbus.Interface(
                dbus.SystemBus().get_object(
                    "com.timekpr.server", "/com/timekpr/server", introspect=False,
                ),
                "com.timekpr.server.user.admin",
            )
        except self.dbus_error:
            raise SyncError("Timekpr is unavailable on the system bus.") from None

    def call(self, method, signature, *args):
        try:
            result, _, *values = getattr(self.interface, method)(
                self.user, *args, signature=signature, timeout=3,
            )
        except self.dbus_error:
            raise SyncError("Timekpr D-Bus request failed.") from None
        if result != 0:
            raise SyncError("Timekpr rejected a schedule operation.")
        return values

    def read(self):
        (info,) = self.call("getUserInformation", "ss", "F")
        try:
            days = tuple(info["ALLOWED_WEEKDAYS"])
            mode = info["LOCKOUT_TYPE"]
            hours = {day: info[f"ALLOWED_HOURS_{day}"] for day in WEEKDAYS}
        except KeyError:
            raise SyncError("Timekpr returned incomplete settings.") from None
        # This avoids reassigning existing per-day quotas, which Timekpr indexes
        # by the enabled-days list. Its default already enables every day.
        if days != WEEKDAYS:
            raise SyncError("Enable every weekday for the managed account in Timekpr first.")
        return mode, hours

    def set_lock_mode(self):
        self.call("setLockoutType", "ssss", "lock", "0", "23")

    def set_hours(self, day, hours):
        # The daemon accepts exactly the same per-hour map used by timekpra.
        self.call("setAllowedHours", "ssa{sa{si}}", day, hours)


def reconcile(backend, wanted):
    mode, current = backend.read()
    if mode != "lock":
        backend.set_lock_mode()
        mode, current = backend.read()
        if mode != "lock":
            raise SyncError("Timekpr lock mode could not be confirmed.")
    changed = False
    for day in WEEKDAYS:
        if current[day] != wanted[day]:
            backend.set_hours(day, wanted[day])
            changed = True
    if changed and backend.read() != ("lock", wanted):
        raise SyncError("Timekpr readback did not match the schedule.")


def save_schedule(path, body):
    # The state directory is private to the service. The old file remains in
    # place until the complete, verified replacement is ready.
    stream = tempfile.NamedTemporaryFile(dir=path.parent, delete=False)
    temporary = Path(stream.name)
    try:
        with stream:
            stream.write(body)
            stream.flush()
            os.fsync(stream.fileno())
        temporary.replace(path)
    except OSError:
        temporary.unlink(missing_ok=True)
        raise


def synchronize(backend, baseline, cache, download):
    accepted = baseline
    cache_exists = True
    try:
        cache_body = read_bytes(cache)
    except FileNotFoundError:
        cache_exists = False
    else:
        try:
            accepted = decode_schedule(cache_body)
        except SyncError:
            raise SyncError("The accepted schedule cache is invalid. Administrator action is required.") from None

    # Repair drift and interrupted updates before asking the publisher for a
    # replacement. A missing cache means the declared baseline is authoritative.
    try:
        reconcile(backend, accepted)
    except SyncError as error:
        raise SyncError(f"Could not reconcile the accepted schedule. {error}") from None

    try:
        candidate_body = download()
        candidate = decode_schedule(candidate_body)
    except (SyncError, OSError) as error:
        reason = str(error) if isinstance(error, SyncError) else "Could not read fetch credentials."
        raise SyncError(f"Using the accepted schedule. {reason}") from None

    # Compare effective settings so a formatting-only change needs no writes.
    if candidate == accepted and cache_exists:
        return False
    try:
        reconcile(backend, candidate)
        save_schedule(cache, candidate_body)
    except (SyncError, OSError):
        try:
            reconcile(backend, accepted)
        except SyncError:
            raise SyncError(
                "Schedule apply failed and rollback could not be verified. "
                "The next run will retry the previously accepted schedule."
            ) from None
        raise SyncError("Schedule apply failed. The previously accepted schedule was restored.") from None
    return True


def account_identity(user):
    if not re.fullmatch(r"[a-z_][a-z0-9_-]*", user):
        raise SyncError("The managed account name is invalid.")
    try:
        account = pwd.getpwnam(user)
        groups = {grp.getgrgid(gid).gr_name for gid in os.getgrouplist(user, account.pw_gid)}
    except (KeyError, OSError):
        raise SyncError("The managed account or its groups could not be resolved.") from None
    if account.pw_uid == 0 or groups & {"root", "wheel", "timekpr"}:
        raise SyncError("The managed account must be a regular account without administrator access.")
    return f"{user}-{account.pw_uid}"


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--user", required=True)
    parser.add_argument("--baseline", type=Path, required=True)
    parser.add_argument("--endpoint", required=True)
    parser.add_argument("--curl", required=True)
    parser.add_argument("--bearer-credential", action="store_true")
    args = parser.parse_args()
    try:
        identity = account_identity(args.user)
        baseline = decode_schedule(read_bytes(args.baseline))
        state = Path(os.environ["STATE_DIRECTORY"])
        credential = (
            Path(os.environ["CREDENTIALS_DIRECTORY"]) / "schedule-bearer"
            if args.bearer_credential else None
        )
        with (state / "apply.lock").open("a") as lock:
            fcntl.flock(lock, fcntl.LOCK_EX)
            updated = synchronize(
                Timekpr(args.user), baseline, state / f"{identity}.json",
                lambda: fetch(args.curl, args.endpoint, credential),
            )
    except SyncError as error:
        print(error, file=sys.stderr)
        return 1
    except (KeyError, OSError):
        print("Could not access local bedtime sync state or credentials.", file=sys.stderr)
        return 1
    if updated:
        print("Accepted and verified a new bedtime schedule.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
