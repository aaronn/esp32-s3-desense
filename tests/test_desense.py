"""Without boards: python3 -m unittest discover tests"""
import math
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent.parent))
import desense  # noqa: E402


def receiver(edge):
    """Loses everything 3 dB below its edge and nothing 3 dB above it."""
    def share_at(dbm):
        return min(100, max(0, 50 + (dbm - edge) * 100 / 6))
    return share_at


class Simulated:
    """A board that answers like the firmware. What the PSRAM does decides how well it hears."""
    LOSS = {"": 0, "read random": 12, "read zeros": 9}

    def __init__(self):
        self.busy, self.channel, self.dbm = "", 0, 0

    def ask(self, command, seconds=5):
        word, *rest = command.split()
        if word == "traffic":
            self.busy = "" if rest == ["off"] else " ".join(rest)
            return {"second": 1400}
        if word == "send" and rest != ["off"]:
            self.channel, self.dbm = map(int, rest)
        if word == "receive":
            share = receiver(-17 + self.LOSS[self.busy])(self.dbm)
            return {"packets": round(share * 2.4), "us": 150000}
        return {}


class Threshold(unittest.TestCase):
    def test_finds_the_edge(self):
        for edge in (-17, -10.5, 0, 6):
            self.assertAlmostEqual(desense.threshold(receiver(edge)), edge, delta=0.1)

    def test_one_disturbed_measurement_is_not_the_edge(self):
        for spoiled in range(8):
            seen = []

            def share_at(dbm):
                seen.append(dbm)
                return 0 if len(seen) == spoiled + 1 else receiver(-17)(dbm)

            self.assertAlmostEqual(desense.threshold(share_at), -17, delta=0.1)
            self.assertLessEqual(len(seen), 9)

    def test_ends_of_the_scale(self):
        self.assertIsNone(desense.threshold(receiver(-40)))
        self.assertEqual(desense.threshold(receiver(40)), math.inf)


class Results(unittest.TestCase):
    def test_a_whole_experiment(self):
        board = Simulated()
        rows = [desense.Row("nothing"), desense.Row("all", "read random"),
                desense.Row("zeros", "read zeros")]
        measured = [desense.measure(board, board, row) for row in rows]
        desense.compare(measured)
        for m, loss in zip(measured, (0, 12, 9)):
            for worse in m.worse:
                self.assertAlmostEqual(worse, loss, delta=0.3)
        with tempfile.TemporaryDirectory() as folder:
            path = Path(folder) / "all.csv"
            desense.save(path, "all", measured)
            self.assertEqual(len(path.read_text().splitlines()), 1 + 3 * len(desense.CHANNELS))

    def test_says_where_the_idle_rows_disagree(self):
        idle, busy = desense.Row("nothing"), desense.Row("all", "read random")
        measured = [desense.Measured(row, list(needs), 0) for row, needs in (
            (idle, (-16.5, -18.5, -13.8, None)), (busy, (-6.1, -15.4, -18.3, -20.4)),
            (idle, (-16.6, -21.0, -21.8, None)))]
        desense.compare(measured)
        self.assertEqual(desense.disturbed(measured), [2440])

    def test_stops_if_the_first_row_fails(self):
        class Refuses(Simulated):
            restarts = 0

            def ask(self, command, seconds=5):
                if command.startswith("send"):
                    raise RuntimeError("sender: send: error -1")
                return super().ask(command, seconds)

            def restart(self):
                self.restarts += 1

        board = Refuses()
        with tempfile.TemporaryDirectory() as folder, self.assertRaises(SystemExit):
            desense.run("wires", board, board, Path(folder))
        self.assertEqual(board.restarts, 2)  # Hearer and sender, once each.


if __name__ == "__main__":
    unittest.main()
