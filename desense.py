#!/usr/bin/env python3
"""How much worse does an ESP32-S3R8 hear Bluetooth while it reads its own PSRAM?

    python3 desense.py --hearer PORT --sender PORT --out FOLDER
    python3 desense.py --hearer PORT --sender PORT --out FOLDER --only wires,strength

Both boards run the program in firmware/. The sender sends Bluetooth's own test packets, the hearer
counts them while its PSRAM is busy. For each row the script finds the sender's strength at which half
of the packets arrive. How many dB more that takes than with an idle PSRAM is the result.

Everything takes about 3 minutes. Swap the two ports to measure the other board.
"""
import argparse
import csv
import re
import sys
import time
from dataclasses import dataclass, field
from pathlib import Path

CHANNELS = (0, 12, 19, 39)  # 2402, 2426, 2440 and 2480 MHz. All but 2440 carry advertisements.
POWERS = tuple(range(18, -25, -3))  # What the sender can do, dBm.
PACKET_US = 625
LISTEN_MS = 150


@dataclass
class Row:
    title: str
    traffic: str = ""  # A `traffic` command of the firmware, without the word itself.
    drive: int | None = None  # The PSRAM's output strength, if the row needs its own.


NOTHING = Row("nothing")
EXPERIMENTS = {
    # DQ0 to DQ3 also leave the chip's package if the board has a flash chip outside. DQ4 to DQ7 join
    # only the processor and the PSRAM inside the package.
    "wires": (
        NOTHING,
        Row("all 8 wires", "read random"),
        Row("no data wire (zeros)", "read zeros"),
        Row("DQ0-3", "read dq0-3"),
        Row("DQ4-7", "read dq4-7"),
        NOTHING,
        Row("all 8, all the same way", "read together"),
        Row("all 8, half against half", "read balanced"),
        Row("DQ0-3, all the same way", "read dq0-3-together"),
        Row("DQ0-3, half against half", "read dq0-3-balanced"),
        Row("DQ4-7, all the same way", "read dq4-7-together"),
        Row("DQ4-7, half against half", "read dq4-7-balanced"),
        NOTHING,
    ),
    "single": (
        NOTHING,
        *(Row(f"DQ{i} alone", f"read dq{i}") for i in range(8)),
        NOTHING,
    ),
    "direction": (
        NOTHING,
        Row("PSRAM is read, cores asleep", "dma-read random"),
        Row("PSRAM is written, cores asleep", "dma-write random"),
        NOTHING,
    ),
    "strength": tuple(
        row
        for drive, name in enumerate(("full", "half", "quarter"))
        for row in (
            Row("nothing", drive=drive),
            Row(f"random data, {name} strength", "read random", drive),
            Row(f"zeros, {name} strength", "read zeros", drive),
        )
    ),
    "amount": (
        NOTHING,
        Row("as fast as it goes", "read random"),
        *(Row(f"{rate} thousand lines a second", f"read random {rate}")
          for rate in (1000, 700, 500, 300, 150, 80)),
        NOTHING,
    ),
}


class Board:
    """One board with the program in firmware/, over its USB port."""

    def __init__(self, port, name, folder):
        import serial  # Only needed with boards, not by the tests.

        self.failure = serial.SerialException
        self.name = name
        self.log = open(Path(folder) / f"{name}.log", "w", encoding="utf-8")
        self.port = serial.Serial(port, 115200, timeout=0.1)
        self.buffer = ""
        self.restart()

    def restart(self):
        self.port.dtr = False
        self.port.rts = True
        time.sleep(0.2)
        self.port.rts = False
        self.wait_until_up()

    def wait_until_up(self):
        for _ in range(15):
            try:
                if self.ask("hello", 1)["psram"] == 0:
                    raise SystemExit(f"{self.name} has no PSRAM with 8 data wires")
                return
            except TimeoutError:
                pass
        raise SystemExit(f"{self.name} doesn't answer. Does it run the program in firmware/?")

    def read(self):
        try:
            text = self.port.read(self.port.in_waiting or 1).decode("utf-8", "replace")
        except (self.failure, OSError):  # USB goes away while the board restarts.
            time.sleep(0.3)
            try:
                self.port.close()
                self.port.open()
            except (self.failure, OSError):
                pass
            return
        self.log.write(text)
        self.buffer += text

    def ask(self, command, seconds=5):
        """Sends a command. Returns the numbers in its answer by name."""
        self.buffer = ""
        try:
            self.port.write((command + "\n").encode())
        except (self.failure, OSError):
            self.read()  # Reopens the port.
            raise TimeoutError(f"{self.name} is away") from None
        word = command.split()[0]
        until = time.monotonic() + seconds
        while time.monotonic() < until:
            self.read()
            answer = re.search(rf"^(OK|FAIL) ({word}\b[^\r\n]*)\r?\n", self.buffer, re.MULTILINE)
            if answer and answer[1] == "FAIL":
                raise RuntimeError(f"{self.name}: {answer[2]}")
            if answer:
                self.log.flush()
                return {key: int(value) for key, value in re.findall(r"(\w+)=(-?\d+)", answer[2])} \
                    | {"text": answer[2]}
        self.log.flush()
        raise TimeoutError(f"{self.name} didn't answer {command!r} within {seconds} s")

    def set_drive(self, strength):
        """Also says whether the PSRAM still works at this strength."""
        self.ask(f"drive {strength}")
        time.sleep(1.5)
        self.wait_until_up()
        if self.ask("drive")["text"] != f"drive {strength}":
            raise RuntimeError(f"{self.name} didn't take strength {strength}")
        if wrong := self.ask("check", 60)["wrong"]:
            print(f"  {wrong} words came back wrong at strength {strength}", flush=True)


def threshold(share_at):
    """The sender's strength, in dBm, at which half of the packets arrive.

    share_at(dbm) measures the percentage that arrives. Halves the scale until two neighboring levels
    are left. Somebody else's transmission can spoil a level, so one below half is measured twice.
    Returns None if half still arrives at the weakest level, and infinity if it doesn't even at the
    strongest.
    """
    arrives, lost = -1, len(POWERS)  # Places in POWERS, still beyond both of its ends.
    shares = {}
    while lost - arrives > 1:
        middle = (arrives + lost) // 2
        shares[middle] = share_at(POWERS[middle])
        if shares[middle] < 50:
            shares[middle] = max(shares[middle], share_at(POWERS[middle]))
        if shares[middle] < 50:
            lost = middle
        else:
            arrives = middle
    if lost == len(POWERS):
        return None
    if arrives == -1:
        return float("inf")
    return POWERS[lost] + 3 * (50 - shares[lost]) / (shares[arrives] - shares[lost])


@dataclass
class Measured:
    row: Row
    needs: list
    pace: int  # Thousand lines a second.
    worse: list = field(default_factory=list)


def measure(hearer, sender, row):
    if row.traffic:
        hearer.ask(f"traffic {row.traffic}")
    needs = []
    for channel in CHANNELS:
        def share_at(dbm):
            sender.ask(f"send {channel} {dbm}")
            got = hearer.ask(f"receive {channel} {LISTEN_MS}")
            return 100 * got["packets"] / (got["us"] / PACKET_US)

        needs.append(threshold(share_at))
    sender.ask("send off")
    pace = hearer.ask("traffic off", 10)["second"] if row.traffic else 0
    return Measured(row, needs, pace)


def compare(measured):
    """dB worse than the average of the rows with nothing busy. At the end of the scale the quiet
    board may hear even better than we can tell, so there the result is "at least"."""
    weakest = POWERS[-1]
    quiet = [[weakest if need is None else need for need in m.needs]
             for m in measured if not m.row.traffic]
    usual = [sum(column) / len(column) for column in zip(*quiet)]
    for m in measured:
        m.worse = [(weakest if need is None else need) - then for need, then in zip(m.needs, usual)]


def disturbed(measured):
    """Frequencies at which the rows with nothing busy disagree, so something else was on the air."""
    quiet = [m.worse for m in measured if not m.row.traffic]
    return [2402 + 2 * channel for channel, column in zip(CHANNELS, zip(*quiet))
            if max(column) - min(column) > 3]


def show(measured):
    print(f"\n  {'dB worse than with an idle PSRAM, at':36}"
          + "".join(f"{2402 + 2 * channel:8}" for channel in CHANNELS) + " MHz")
    for m in measured:
        print(f"  {m.row.title:36}" + "".join(f"{worse:8.1f}" for worse in m.worse)
              + (f"   {m.pace:5} thousand lines/s" if m.pace else ""), flush=True)
    for mhz in disturbed(measured):
        print(f"  Don't trust {mhz} MHz here: the idle rows differ by more than 3 dB. Repeat this.")


def save(path, name, measured):
    with open(path, "w", newline="", encoding="utf-8") as file:
        table = csv.writer(file)
        table.writerow(("experiment", "row", "thousand_lines_per_s", "mhz", "needs_dbm", "worse_db"))
        for m in measured:
            for channel, need, worse in zip(CHANNELS, m.needs, m.worse):
                table.writerow((name, m.row.title, m.pace, 2402 + 2 * channel,
                                f"<{POWERS[-1]}" if need is None else f"{need:.1f}", f"{worse:.1f}"))


def run(name, hearer, sender, folder):
    print(f"\n{name}", flush=True)
    measured, drive = [], None
    for row in EXPERIMENTS[name]:
        try:
            if row.drive is not None and row.drive != drive:
                hearer.set_drive(row.drive)
                drive = row.drive
            measured.append(measure(hearer, sender, row))
            print("  " + row.title, flush=True)
        except (TimeoutError, RuntimeError) as problem:
            print(f"  {row.title}: NO RESULT, {problem}", flush=True)
            hearer.restart()
            sender.restart()
            drive = None
            if not measured:
                raise SystemExit("Not even the first row could be measured, so this stops here.")
    if any(not m.row.traffic for m in measured):
        compare(measured)
        show(measured)
        save(folder / f"{name}.csv", name, measured)
    if drive is not None:
        hearer.restart()  # Back to ESP-IDF's own strength.


def main():
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--hearer", required=True, help="port of the board whose PSRAM is busy")
    parser.add_argument("--sender", required=True, help="port of the other board")
    parser.add_argument("--out", required=True, type=Path, help="folder for the results and logs")
    parser.add_argument("--only", default=",".join(EXPERIMENTS), help="default: %(default)s")
    args = parser.parse_args()
    names = args.only.split(",")
    if unknown := set(names) - set(EXPERIMENTS):
        parser.error(f"no such experiment: {', '.join(sorted(unknown))}")
    args.out.mkdir(parents=True, exist_ok=True)
    hearer = Board(args.hearer, "hearer", args.out)
    sender = Board(args.sender, "sender", args.out)
    for name in names:
        run(name, hearer, sender, args.out)


if __name__ == "__main__":
    sys.exit(main())
