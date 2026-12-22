import copy
import json
from pathlib import Path
import subprocess
import tempfile
import unittest
from unittest.mock import Mock, patch

import sync


EXAMPLE = Path(__file__).with_name("example-schedule.json").read_bytes()


class Backend:
    def __init__(self, hours):
        self.mode = "lock"
        self.hours = copy.deepcopy(hours)
        self.writes = []
        self.failure = None

    def read(self):
        return self.mode, copy.deepcopy(self.hours)

    def set_lock_mode(self):
        self.mode = "lock"
        self.writes.append("lock")

    def set_hours(self, day, hours):
        self.writes.append(day)
        self.hours[day] = copy.deepcopy(hours)
        if self.failure is not None:
            self.failure(day)


class ScheduleTest(unittest.TestCase):
    def test_day_boundaries_and_minute_precision(self):
        hours = sync.decode_schedule(EXAMPLE)
        self.assertNotIn("6", hours["1"])
        self.assertEqual(hours["1"]["7"], {"STARTMIN": 0, "ENDMIN": 60, "UACC": 0})
        self.assertEqual(hours["1"]["22"]["ENDMIN"], 30)
        self.assertNotIn("23", hours["1"])
        self.assertEqual(hours["5"]["23"]["ENDMIN"], 60)
        self.assertEqual(hours["6"]["0"]["ENDMIN"], 30)
        self.assertNotIn("1", hours["6"])
        self.assertNotIn("0", hours["7"])

    def test_missing_day(self):
        payload = json.loads(EXAMPLE)
        del payload["days"]["sun"]
        with self.assertRaisesRegex(sync.SyncError, "all seven days"):
            sync.decode_schedule(json.dumps(payload).encode())

    def test_invalid_day(self):
        invalid_windows = [
            [],
            [{"start": "22:30", "end": "06:00"}],
            [{"start": "24:00", "end": "24:00"}],
            [{"start": "07:00", "end": "07:00"}],
            [{"start": "07:10", "end": "07:50"}, {"start": "07:30", "end": "08:00"}],
            [{"start": "07:10", "end": "07:30"}, {"start": "07:40", "end": "08:00"}],
            [{"start": "07:00", "end": "22:5"}],
        ]
        for windows in invalid_windows:
            with self.subTest(windows=windows), self.assertRaises(sync.SyncError):
                payload = json.loads(EXAMPLE)
                payload["days"]["mon"] = windows
                sync.decode_schedule(json.dumps(payload).encode())

    def test_invalid_json_and_versions(self):
        for body in (
            b"{", b"\xff", b" " * 8193,
            EXAMPLE.replace(b'"version": 1', b'"version": 1, "version": 1'),
            EXAMPLE.replace(b'"version": 1', b'"version": true'),
            EXAMPLE.replace(b'"version": 1', b'"version": 2'),
        ):
            with self.subTest(body=body[:30]), self.assertRaises(sync.SyncError):
                sync.decode_schedule(body)


class TransactionTest(unittest.TestCase):
    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.cache = Path(directory.name, "accepted.json")
        self.baseline = sync.decode_schedule(EXAMPLE)
        self.backend = Backend(self.baseline)
        self.changed = EXAMPLE.replace(b'"22:30"', b'"22:00"')

    def run_sync(self, download):
        return sync.synchronize(self.backend, self.baseline, self.cache, download)

    def test_changed_and_repeated_config(self):
        self.assertTrue(self.run_sync(lambda: self.changed))
        self.assertEqual(self.cache.read_bytes(), self.changed)
        self.assertEqual(self.cache.stat().st_mode & 0o777, 0o600)
        self.assertEqual(self.backend.read(), ("lock", sync.decode_schedule(self.changed)))
        writes = self.backend.writes.copy()
        self.assertFalse(self.run_sync(lambda: json.dumps(json.loads(self.changed)).encode()))
        self.assertEqual(self.backend.writes, writes)
        self.assertEqual(self.cache.read_bytes(), self.changed)

    def test_first_matching_response_is_cached(self):
        self.assertTrue(self.run_sync(lambda: EXAMPLE))
        self.assertEqual(self.cache.read_bytes(), EXAMPLE)
        self.assertEqual(self.backend.writes, [])

    def test_local_baseline_and_lock_mode_before_fetch(self):
        self.backend.mode = "terminate"
        self.backend.hours = sync.decode_schedule(self.changed)

        def offline():
            self.assertEqual(self.backend.read(), ("lock", self.baseline))
            raise sync.SyncError("Schedule fetch failed.")

        with self.assertRaisesRegex(sync.SyncError, "Using the accepted schedule"):
            self.run_sync(offline)
        self.assertEqual(self.backend.writes[0], "lock")
        self.assertFalse(self.cache.exists())

    def test_offline_malformed_and_incomplete_retain_last_good(self):
        self.run_sync(lambda: self.changed)
        self.backend.writes.clear()
        missing_day = json.loads(EXAMPLE)
        del missing_day["days"]["mon"]
        downloads = [
            Mock(side_effect=sync.SyncError("Schedule fetch failed.")),
            lambda: b'{"version"',
            lambda: json.dumps(missing_day).encode(),
        ]
        for download in downloads:
            with self.subTest(download=download), self.assertRaisesRegex(
                sync.SyncError, "Using the accepted schedule",
            ):
                self.run_sync(download)
            self.assertEqual(self.backend.writes, [])
            self.assertEqual(self.cache.read_bytes(), self.changed)
            self.assertEqual(self.backend.read(), ("lock", sync.decode_schedule(self.changed)))

    def test_mid_apply_failure_rolls_back_even_if_failing_call_mutated(self):
        self.run_sync(lambda: self.changed)

        def fail_after_write(day):
            if day == "2":
                self.backend.failure = None
                raise sync.SyncError("request failed after the daemon wrote the day")

        self.backend.failure = fail_after_write
        self.backend.writes.clear()
        with self.assertRaisesRegex(sync.SyncError, "previously accepted schedule was restored"):
            self.run_sync(lambda: EXAMPLE)
        self.assertEqual(self.backend.writes, ["1", "2", "1", "2"])
        self.assertEqual(self.cache.read_bytes(), self.changed)
        self.assertEqual(self.backend.read(), ("lock", sync.decode_schedule(self.changed)))

    def test_failed_rollback_is_reported_and_next_poll_repairs_drift(self):
        self.run_sync(lambda: self.changed)

        def fail_after_write(day):
            if day in ("1", "2"):
                raise sync.SyncError("D-Bus failure")

        self.backend.failure = fail_after_write
        with self.assertRaisesRegex(sync.SyncError, "rollback could not be verified"):
            self.run_sync(lambda: EXAMPLE)
        self.assertEqual(self.cache.read_bytes(), self.changed)

        # Simulate a process killed during an apply, followed by an offline boot.
        self.backend.failure = None
        self.backend.hours["2"] = copy.deepcopy(self.baseline["2"])
        with self.assertRaisesRegex(sync.SyncError, "Using the accepted schedule"):
            self.run_sync(Mock(side_effect=sync.SyncError("Schedule fetch failed.")))
        self.assertEqual(self.backend.read(), ("lock", sync.decode_schedule(self.changed)))

    def test_cache_write_failure_restores_accepted(self):
        self.run_sync(lambda: self.changed)
        with patch.object(sync, "save_schedule", side_effect=OSError), self.assertRaisesRegex(
            sync.SyncError, "previously accepted schedule was restored",
        ):
            self.run_sync(lambda: EXAMPLE)
        self.assertEqual(self.cache.read_bytes(), self.changed)
        self.assertEqual(self.backend.read(), ("lock", sync.decode_schedule(self.changed)))

    def test_verification_mismatch_is_not_accepted(self):
        self.run_sync(lambda: self.changed)
        with patch.object(self.backend, "set_hours"), self.assertRaisesRegex(
            sync.SyncError, "previously accepted schedule was restored",
        ):
            self.run_sync(lambda: EXAMPLE)
        self.assertEqual(self.cache.read_bytes(), self.changed)

    def test_corrupt_cache_never_writes_the_daemon(self):
        self.cache.write_bytes(b"{")
        download = Mock()
        with self.assertRaisesRegex(sync.SyncError, "cache is invalid"):
            self.run_sync(download)
        self.assertEqual(self.backend.writes, [])
        download.assert_not_called()


class FetchTest(unittest.TestCase):
    endpoint = "https://schedule.invalid/bedtime.json"

    def test_credentials_are_sent_on_stdin_and_timeout_and_size_are_bounded(self):
        with tempfile.TemporaryDirectory() as directory:
            token = Path(directory, "bearer")
            token.write_text("fixture-token\n", encoding="utf-8")
            result = subprocess.CompletedProcess([], 0, EXAMPLE + b"200")
            with patch.object(sync.subprocess, "run", return_value=result) as run:
                self.assertEqual(sync.fetch("curl", self.endpoint, token), EXAMPLE)
            command = run.call_args.args[0]
            self.assertNotIn("fixture-token", " ".join(command))
            self.assertEqual(run.call_args.kwargs["input"], b"Authorization: Bearer fixture-token\n")
            self.assertEqual(run.call_args.kwargs["timeout"], 12)
            self.assertEqual(command[command.index("--max-filesize") + 1], "8192")

    def test_invalid_or_missing_bearer_does_not_make_a_request(self):
        with tempfile.TemporaryDirectory() as directory:
            credential = Path(directory, "bearer")
            for contents in (b"!", b"token\r\nX-Header: example"):
                credential.write_bytes(contents)
                with patch.object(sync.subprocess, "run") as run, self.assertRaises(sync.SyncError):
                    sync.fetch("curl", self.endpoint, credential)
                run.assert_not_called()

    def test_network_errors_and_redirects_fail(self):
        for result in (
            subprocess.CompletedProcess([], 7, b"000"),
            subprocess.CompletedProcess([], 0, b"302"),
            subprocess.CompletedProcess([], 63, b"200"),
        ):
            with patch.object(sync.subprocess, "run", return_value=result), self.assertRaises(sync.SyncError):
                sync.fetch("curl", self.endpoint, None)
        with patch.object(sync.subprocess, "run", side_effect=subprocess.TimeoutExpired([], 12)):
            with self.assertRaisesRegex(sync.SyncError, "fetch failed"):
                sync.fetch("curl", self.endpoint, None)

    def test_rejects_insecure_or_credential_bearing_urls(self):
        for url in ("http://schedule.invalid/", "https://secret@schedule.invalid/", self.endpoint + "?secret=1"):
            with patch.object(sync.subprocess, "run") as run, self.assertRaises(sync.SyncError):
                sync.fetch("curl", url, None)
            run.assert_not_called()


if __name__ == "__main__":
    unittest.main()
