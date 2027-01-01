#!/usr/bin/env python3
"""Measure ESP32-S3R8 BLE receiver desense caused by octal PSRAM traffic.

    python3 desense.py --receiver PORT_A --transmitter PORT_B --out results-a
    python3 desense.py --receiver PORT_A --transmitter PORT_B --out results-a --only wires,strength

Both boards run the firmware in firmware/. The transmitter sends BLE Direct Test
Mode (DTM) packets on four channels while the receiver counts CRC-valid packets
under each PSRAM workload. For every case, binary search finds the TX power
(dBm) at which 50% of packets arrive; desense (dB) is the increase over the idle
baseline.

A full run takes about 3 minutes. Swap --receiver and --transmitter to measure
the other board.
"""

from __future__ import annotations

import argparse
import csv
import math
import re
import sys
import time
from collections.abc import Callable
from dataclasses import dataclass, field
from pathlib import Path

# BLE RF channels 0, 12, 19, 39 -> 2402, 2426, 2440, 2480 MHz.
# Channels 0, 12, and 39 correspond to BLE advertising channels 37, 38, and 39.
CHANNELS = (0, 12, 19, 39)
MAX_IDLE_SPREAD_DB = 3.0  # Idle rows further apart than this mean outside interference.
TX_POWERS_DBM = tuple(range(18, -25, -3))  # ESP32-S3 BLE TX levels (+18 to -24 dBm, 3 dB steps).
DTM_PACKET_US = 625  # BLE 1M PHY DTM slot period (1,600 packets/s).
LISTEN_MS = 150


@dataclass(frozen=True)
class Case:
    """One PSRAM workload row within an experiment."""

    label: str
    traffic: str = ""  # Arguments for the firmware `traffic` command; empty means idle.
    drive: int | None = None  # PSRAM MR0 drive strength (0=full, 1=half, 2=quarter).


@dataclass
class Measurement:
    """Measured 50%-reception thresholds and derived desense for one Case."""

    case: Case
    thresholds: list[float | None]  # dBm per channel; None = below -24 dBm floor, inf = above +18.
    klines_per_s: int  # Achieved PSRAM throughput in thousand 64-byte lines/s (0 when idle).
    desense: list[float] = field(default_factory=list)


IDLE = Case("idle")

# Drive strength 3 (1/8) is excluded from `strength` because our boards fail to boot at 1/8.
EXPERIMENTS: dict[str, tuple[Case, ...]] = {
    # DQ0-DQ3 also run across the board to external flash. DQ4-DQ7 need no connection there.
    "wires": (
        IDLE,
        Case("all 8 DQ (random)", "read random"),
        Case("zeros (DQS only)", "read zeros"),
        Case("DQ0-3 (random)", "read dq0-3"),
        Case("DQ4-7 (random)", "read dq4-7"),
        IDLE,
        Case("all 8 DQ (in-phase)", "read together"),
        Case("all 8 DQ (balanced)", "read balanced"),
        Case("DQ0-3 (in-phase)", "read dq0-3-together"),
        Case("DQ0-3 (balanced)", "read dq0-3-balanced"),
        Case("DQ4-7 (in-phase)", "read dq4-7-together"),
        Case("DQ4-7 (balanced)", "read dq4-7-balanced"),
        IDLE,
    ),
    "single": (
        IDLE,
        *(Case(f"DQ{i} only", f"read dq{i}") for i in range(8)),
        IDLE,
    ),
    "direction": (
        IDLE,
        Case("GDMA read (CPUs idle)", "dma-read random"),
        Case("GDMA write (CPUs idle)", "dma-write random"),
        IDLE,
    ),
    "strength": tuple(
        case
        for drive, name in enumerate(("full", "half", "quarter"))
        for case in (
            Case(f"idle ({name} drive)", drive=drive),
            Case(f"random ({name} drive)", "read random", drive),
            Case(f"zeros ({name} drive)", "read zeros", drive),
        )
    ),
    "amount": (
        IDLE,
        Case("unthrottled", "read random"),
        *(
            Case(f"{rate} klines/s", f"read random {rate}")
            for rate in (1000, 700, 500, 300, 150, 80)
        ),
        IDLE,
    ),
}


def channel_mhz(channel: int) -> int:
    """Convert a BLE RF channel index (0..39) to its center frequency in MHz."""
    return 2402 + 2 * channel


def parse_response(buffer: str, command_word: str) -> tuple[str, str, dict[str, int]] | None:
    """Extract the first `OK`/`FAIL` line matching `command_word` from console output."""
    match = re.search(rf"^(OK|FAIL) ({re.escape(command_word)}\b[^\r\n]*)\r?\n", buffer, re.M)
    if not match:
        return None
    status, body = match[1], match[2]
    fields = {key: int(val) for key, val in re.findall(r"(\w+)=(-?\d+)", body)}
    return status, body, fields


class Board:
    """Serial console client for a single board running firmware/."""

    def __init__(self, port: str, name: str, out_dir: Path) -> None:
        import serial  # Imported lazily so unit tests run without pyserial.

        self._serial_error = serial.SerialException
        self.name = name
        self._log = open(out_dir / f"{name}.log", "w", encoding="utf-8")
        try:
            self._port = serial.Serial(port, 115200, timeout=0.1)
        except Exception:
            self._log.close()
            raise
        self._buffer = ""
        self.reset()

    def __enter__(self) -> Board:
        return self

    def __exit__(self, *_: object) -> None:
        self.close()

    def close(self) -> None:
        """Close the serial port and log file."""
        try:
            self._port.close()
        finally:
            self._log.close()

    def reset(self) -> None:
        """Pulse RTS to reset the board via USB-Serial/JTAG and wait until responsive."""
        self._port.dtr = False
        self._port.rts = True
        time.sleep(0.2)
        self._port.rts = False
        self.wait_ready()

    def wait_ready(self) -> None:
        """Poll `hello` until the console answers and verify octal PSRAM is present."""
        for _ in range(15):
            try:
                reply = self.command("hello", timeout_s=1.0)
                if reply.get("psram", 0) == 0:
                    raise SystemExit(f"{self.name}: no octal PSRAM detected")
                return
            except TimeoutError:
                pass
        raise SystemExit(f"{self.name}: no response; is firmware/ flashed?")

    def _read_chunk(self) -> None:
        try:
            text = self._port.read(self._port.in_waiting or 1).decode("utf-8", "replace")
        except (self._serial_error, OSError):
            # USB-Serial/JTAG disconnects briefly across a reset; reopen until it returns.
            time.sleep(0.3)
            try:
                self._port.close()
                self._port.open()
            except (self._serial_error, OSError):
                pass
            return
        self._log.write(text)
        self._buffer += text

    def command(self, cmd: str, timeout_s: float = 5.0) -> dict[str, int | str]:
        """Send one console command and return parsed `key=int` fields plus `text`."""
        self._buffer = ""
        try:
            if self._port.in_waiting:
                self._log.write(self._port.read(self._port.in_waiting).decode("utf-8", "replace"))
            self._port.write((cmd + "\n").encode())
        except (self._serial_error, OSError):
            self._read_chunk()
            raise TimeoutError(f"{self.name}: serial port disconnected") from None

        word = cmd.split()[0]
        deadline = time.monotonic() + timeout_s
        while time.monotonic() < deadline:
            self._read_chunk()
            parsed = parse_response(self._buffer, word)
            if parsed is None:
                continue
            status, body, fields = parsed
            self._log.flush()
            if status == "FAIL":
                raise RuntimeError(f"{self.name}: {body}")
            return {**fields, "text": body}

        self._log.flush()
        raise TimeoutError(f"{self.name}: timed out waiting for {cmd!r} ({timeout_s:g} s)")

    def set_drive(self, strength: int) -> None:
        """Reboot with MR0 drive strength `strength` (0..3) and run PSRAM integrity check."""
        self.command(f"drive {strength}")
        time.sleep(1.5)
        self.wait_ready()
        if self.command("drive")["text"] != f"drive {strength}":
            raise RuntimeError(f"{self.name}: failed to apply drive strength {strength}")
        wrong = int(self.command("check", timeout_s=60.0)["wrong"])
        if wrong:
            print(f"  warning: {wrong} PSRAM word mismatches at drive {strength}", flush=True)


def find_threshold(
    rx_percent_at: Callable[[int], float],
    powers_dbm: tuple[int, ...] = TX_POWERS_DBM,
) -> float | None:
    """Binary-search TX power (dBm) for the 50% packet-reception threshold.

    `rx_percent_at(dbm)` returns the percentage of DTM packets received at `dbm`.
    Because transient 2.4 GHz interference can spoil a single window, any reading
    below 50% is retried once and the higher value is kept.

    Returns `None` if >=50% still arrive at the lowest TX power, `math.inf` if
    <50% arrive even at the highest, or the linearly interpolated dBm threshold.
    """
    passed, failed = -1, len(powers_dbm)
    samples: dict[int, float] = {}

    while failed - passed > 1:
        mid = (passed + failed) // 2
        pct = rx_percent_at(powers_dbm[mid])
        if pct < 50.0:
            pct = max(pct, rx_percent_at(powers_dbm[mid]))
        samples[mid] = pct
        if pct < 50.0:
            failed = mid
        else:
            passed = mid

    if failed == len(powers_dbm):
        return None
    if passed == -1:
        return math.inf

    step_db = powers_dbm[passed] - powers_dbm[failed]
    return powers_dbm[failed] + step_db * (50.0 - samples[failed]) / (
        samples[passed] - samples[failed]
    )


def measure_case(receiver: Board, transmitter: Board, case: Case) -> Measurement:
    """Run one test case across all channels and return its 50% thresholds."""
    if case.traffic:
        receiver.command(f"traffic {case.traffic}")

    thresholds: list[float | None] = []
    for channel in CHANNELS:

        def rx_percent_at(dbm: int, ch: int = channel) -> float:
            transmitter.command(f"send {ch} {dbm}")
            reply = receiver.command(f"receive {ch} {LISTEN_MS}")
            expected = int(reply["us"]) / DTM_PACKET_US
            return 100.0 * int(reply["packets"]) / expected

        thresholds.append(find_threshold(rx_percent_at))

    transmitter.command("send off")
    klines_per_s = (
        int(receiver.command("traffic off", timeout_s=10.0)["klines_s"]) if case.traffic else 0
    )
    return Measurement(case=case, thresholds=thresholds, klines_per_s=klines_per_s)


def compute_desense(measurements: list[Measurement]) -> None:
    """Populate `m.desense` (dB above the mean idle threshold) on each measurement.

    Thresholds below the -24 dBm floor are clamped to -24 dBm, so desense
    referenced against a floored baseline is a lower bound ("at least").
    """
    floor_dbm = float(TX_POWERS_DBM[-1])

    def numeric(value: float | None) -> float:
        return floor_dbm if value is None else value

    idle_rows = [[numeric(t) for t in m.thresholds] for m in measurements if not m.case.traffic]
    if not idle_rows:
        return
    baseline = [sum(col) / len(col) for col in zip(*idle_rows)]
    for m in measurements:
        m.desense = [
            math.nan if (math.isinf(numeric(t)) and math.isinf(base)) else numeric(t) - base
            for t, base in zip(m.thresholds, baseline)
        ]


def disturbed_mhz(measurements: list[Measurement]) -> list[int]:
    """Frequencies at which the idle rows disagree, which spoils the baseline."""
    idle = [m.desense for m in measurements if not m.case.traffic]
    return [
        channel_mhz(ch)
        for ch, column in zip(CHANNELS, zip(*idle))
        if max(column) - min(column) > MAX_IDLE_SPREAD_DB
    ]


def print_table(measurements: list[Measurement]) -> None:
    """Print a compact summary table of desense (dB) per frequency."""
    header = "".join(f"{channel_mhz(ch):8d}" for ch in CHANNELS)
    print(f"\n  {'Desense vs. idle PSRAM (dB)':36}{header} MHz")
    for m in measurements:
        values = "".join(f"{db:8.1f}" for db in m.desense)
        rate = f"   {m.klines_per_s:5d} klines/s" if m.klines_per_s else ""
        print(f"  {m.case.label:36}{values}{rate}", flush=True)
    for mhz in disturbed_mhz(measurements):
        print(
            f"  warning: idle rows differ by more than {MAX_IDLE_SPREAD_DB:g} dB at {mhz} MHz; "
            "repeat this experiment",
            flush=True,
        )


def write_csv(path: Path, experiment: str, measurements: list[Measurement]) -> None:
    """Write long-format per-channel measurements to `path`."""
    floor_dbm = TX_POWERS_DBM[-1]
    with open(path, "w", newline="", encoding="utf-8") as file:
        writer = csv.writer(file)
        writer.writerow((
            "experiment",
            "case",
            "klines_per_s",
            "mhz",
            "threshold_dbm",
            "desense_db",
        ))
        for m in measurements:
            for ch, threshold, desense in zip(CHANNELS, m.thresholds, m.desense):
                if threshold is None:
                    thresh_str = f"<{floor_dbm}"
                elif math.isinf(threshold):
                    thresh_str = f">{TX_POWERS_DBM[0]}"
                else:
                    thresh_str = f"{threshold:.1f}"
                writer.writerow((
                    experiment,
                    m.case.label,
                    m.klines_per_s,
                    channel_mhz(ch),
                    thresh_str,
                    f"{desense:.1f}",
                ))


def run_experiment(name: str, receiver: Board, transmitter: Board, out_dir: Path) -> None:
    """Execute one named experiment, printing and saving results."""
    print(f"\n{name}", flush=True)
    measurements: list[Measurement] = []
    active_drive: int | None = None

    for case in EXPERIMENTS[name]:
        try:
            if case.drive is not None and case.drive != active_drive:
                receiver.set_drive(case.drive)
                active_drive = case.drive
            measurements.append(measure_case(receiver, transmitter, case))
            print(f"  {case.label}", flush=True)
        except (TimeoutError, RuntimeError) as err:
            print(f"  {case.label}: FAILED ({err})", flush=True)
            receiver.reset()
            transmitter.reset()
            active_drive = None
            if not measurements:
                raise SystemExit("First case failed; aborting run.") from err

    if any(not m.case.traffic for m in measurements):
        compute_desense(measurements)
        print_table(measurements)
        write_csv(out_dir / f"{name}.csv", name, measurements)

    if active_drive is not None:
        receiver.reset()  # Restore ESP-IDF's default full drive strength.


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(
        description=__doc__,
        formatter_class=argparse.RawDescriptionHelpFormatter,
    )
    parser.add_argument(
        "--receiver", required=True, help="serial port of the DUT whose PSRAM is loaded"
    )
    parser.add_argument(
        "--transmitter", required=True, help="serial port of the peer board sending DTM packets"
    )
    parser.add_argument(
        "--out", required=True, type=Path, help="directory for CSVs and serial logs"
    )
    parser.add_argument(
        "--only",
        default=",".join(EXPERIMENTS),
        help="comma-separated experiments to run (default: %(default)s)",
    )
    args = parser.parse_args(argv)

    names = [part.strip() for part in args.only.split(",") if part.strip()]
    if not names:
        parser.error("--only must name at least one experiment")
    if unknown := sorted(set(names) - set(EXPERIMENTS)):
        parser.error(f"unknown experiment(s): {', '.join(unknown)}")

    args.out.mkdir(parents=True, exist_ok=True)
    with (
        Board(args.receiver, "receiver", args.out) as receiver,
        Board(args.transmitter, "transmitter", args.out) as transmitter,
    ):
        for name in names:
            run_experiment(name, receiver, transmitter, args.out)
    return 0


if __name__ == "__main__":
    sys.exit(main())
