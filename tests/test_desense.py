"""Host-side unit tests for desense.py (no hardware required).

Run with: python3 -m unittest discover -v tests
"""

import csv
import math
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent.parent))
import desense  # noqa: E402


def linear_receiver(threshold_dbm: float):
    """Idealized RX curve: 0% at threshold-3 dB, 50% at threshold, 100% at threshold+3 dB."""

    def rx_percent_at(dbm: int) -> float:
        return min(100.0, max(0.0, 50.0 + (dbm - threshold_dbm) * 100.0 / 6.0))

    return rx_percent_at


class FakeBoard:
    """In-memory mock matching firmware/ console responses."""

    LOSS_DB = {"": 0.0, "read random": 12.0, "read zeros": 9.0}

    def __init__(self) -> None:
        self.traffic = ""
        self.channel = 0
        self.dbm = 0
        self.drive = 0
        self.resets = 0
        self.drive_changes: list[int] = []

    def command(self, cmd: str, timeout_s: float = 5.0) -> dict[str, int | str]:
        word, *rest = cmd.split()
        if word == "traffic":
            self.traffic = "" if rest == ["off"] else " ".join(rest)
            return {"klines_s": 1400, "text": cmd}
        if word == "send" and rest != ["off"]:
            self.channel, self.dbm = map(int, rest)
        if word == "receive":
            loss = self.LOSS_DB.get(self.traffic, 0.0)
            pct = linear_receiver(-17.0 + loss)(self.dbm)
            return {"packets": round(pct * 2.4), "us": 150000, "text": "receive"}
        return {"text": cmd}

    def set_drive(self, strength: int) -> None:
        self.drive = strength
        self.drive_changes.append(strength)

    def reset(self) -> None:
        self.resets += 1
        self.drive = 0


class ParseResponseTests(unittest.TestCase):
    def test_parses_ok_fields_and_ignores_unrelated_lines(self) -> None:
        buf = "desense> traffic off\r\nI (123) log: noise\r\nOK traffic off klines_s=1420\r\n"
        parsed = desense.parse_response(buf, "traffic")
        self.assertIsNotNone(parsed)
        status, body, fields = parsed
        self.assertEqual(status, "OK")
        self.assertEqual(body, "traffic off klines_s=1420")
        self.assertEqual(fields, {"klines_s": 1420})

    def test_parses_fail_and_negative_values(self) -> None:
        buf = "OK send channel=0 dbm=-24\nFAIL receive: error -2\n"
        self.assertEqual(desense.parse_response(buf, "send")[2], {"channel": 0, "dbm": -24})
        self.assertEqual(desense.parse_response(buf, "receive")[0], "FAIL")


class FindThresholdTests(unittest.TestCase):
    def test_finds_interior_thresholds(self) -> None:
        for target in (-17.0, -10.5, 0.0, 6.0):
            self.assertAlmostEqual(
                desense.find_threshold(linear_receiver(target)), target, delta=0.1
            )

    def test_rejects_single_disturbed_window(self) -> None:
        for spoiled_call in range(8):
            calls: list[int] = []

            def rx_percent_at(dbm: int, idx: int = spoiled_call) -> float:
                calls.append(dbm)
                return 0.0 if len(calls) == idx + 1 else linear_receiver(-17.0)(dbm)

            self.assertAlmostEqual(desense.find_threshold(rx_percent_at), -17.0, delta=0.1)
            self.assertLessEqual(len(calls), 9)

    def test_handles_floor_and_ceiling(self) -> None:
        self.assertIsNone(desense.find_threshold(linear_receiver(-40.0)))
        self.assertEqual(desense.find_threshold(linear_receiver(40.0)), math.inf)


class ExperimentTests(unittest.TestCase):
    def test_measure_compare_and_write_csv(self) -> None:
        board = FakeBoard()
        cases = [
            desense.IDLE,
            desense.Case("all 8 DQ (random)", "read random"),
            desense.Case("zeros (DQS only)", "read zeros"),
        ]
        measurements = [desense.measure_case(board, board, case) for case in cases]
        desense.compute_desense(measurements)

        for m, expected_loss in zip(measurements, (0.0, 12.0, 9.0)):
            for db in m.desense:
                self.assertAlmostEqual(db, expected_loss, delta=0.3)

        with tempfile.TemporaryDirectory() as tmp:
            csv_path = Path(tmp) / "wires.csv"
            desense.write_csv(csv_path, "wires", measurements)
            with open(csv_path, encoding="utf-8") as f:
                rows = list(csv.DictReader(f))
            self.assertEqual(len(rows), len(cases) * len(desense.CHANNELS))
            self.assertEqual(rows[0]["mhz"], "2402")
            self.assertEqual(rows[0]["klines_per_s"], "0")
            self.assertEqual(rows[len(desense.CHANNELS)]["klines_per_s"], "1400")

    def test_compute_desense_and_csv_handle_floor_and_inf(self) -> None:
        measurements = [
            desense.Measurement(desense.IDLE, [None, -20.0, math.inf, -18.0], 0),
            desense.Measurement(
                desense.Case("busy", "read random"), [-12.0, math.inf, math.inf, None], 900
            ),
        ]
        desense.compute_desense(measurements)
        self.assertAlmostEqual(measurements[1].desense[0], 12.0)  # -12 - (-24)
        self.assertEqual(measurements[1].desense[1], math.inf)
        self.assertTrue(math.isnan(measurements[1].desense[2]))  # inf - inf -> nan

        with tempfile.TemporaryDirectory() as tmp:
            csv_path = Path(tmp) / "edge.csv"
            desense.write_csv(csv_path, "edge", measurements)
            with open(csv_path, encoding="utf-8") as f:
                rows = list(csv.DictReader(f))
            self.assertEqual(rows[0]["threshold_dbm"], "<-24")
            self.assertEqual(rows[2]["threshold_dbm"], ">18")

    def test_flags_frequencies_where_idle_rows_disagree(self) -> None:
        # Measured on hardware: the first idle row was disturbed at 2440 MHz.
        measurements = [
            desense.Measurement(desense.IDLE, [-16.5, -20.5, -13.8, None], 0),
            desense.Measurement(
                desense.Case("busy", "read random"), [-6.1, -15.4, -18.3, -20.4], 932
            ),
            desense.Measurement(desense.IDLE, [-16.6, -22.0, -21.8, None], 0),
        ]
        desense.compute_desense(measurements)
        self.assertEqual(desense.disturbed_mhz(measurements), [2440])

    def test_aborts_if_first_case_fails(self) -> None:
        class FailingTransmitter(FakeBoard):
            def command(self, cmd: str, timeout_s: float = 5.0) -> dict[str, int | str]:
                if cmd.startswith("send"):
                    raise RuntimeError("transmitter: send: error -1")
                return super().command(cmd, timeout_s)

        rx = FakeBoard()
        tx = FailingTransmitter()
        with tempfile.TemporaryDirectory() as tmp, self.assertRaises(SystemExit):
            desense.run_experiment("wires", rx, tx, Path(tmp))
        self.assertEqual(rx.resets, 1)
        self.assertEqual(tx.resets, 1)

    def test_strength_experiment_switches_drive_and_resets_after(self) -> None:
        board = FakeBoard()
        with tempfile.TemporaryDirectory() as tmp:
            desense.run_experiment("strength", board, board, Path(tmp))
            csv_path = Path(tmp) / "strength.csv"
            self.assertTrue(csv_path.exists())
            with open(csv_path, encoding="utf-8") as f:
                rows = list(csv.DictReader(f))
            random_full = [r for r in rows if r["case"] == "random (full drive)"]
            self.assertAlmostEqual(float(random_full[0]["desense_db"]), 12.0, delta=0.3)
        self.assertEqual(board.drive_changes, [0, 1, 2])
        self.assertEqual(board.resets, 1)  # Restores default drive strength after experiment.


if __name__ == "__main__":
    unittest.main()
