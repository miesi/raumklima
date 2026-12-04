#!/usr/bin/env python3
"""Compare the hub clock with the clock of this computer, after a boot.

For each run: reset the board (EN via RTS), wait for the first "event=synced" line, wait
--after seconds, then send "show time" --samples times. The hub prints its UTC with ms first
in the line; this script notes its own time when the line arrives. diff = hub - here, in ms.
The serial path adds some ms (UART, USB latency of the CH340), so the hub value is a little
early: a diff of -5 to -30 ms is "same time" (the line has about 110 characters, 10 ms).

The clock of this computer must be correct (macOS: "sntp <server>" shows its offset).
Run with the ESP-IDF python env (needs pyserial):
  clock_check.py --runs 5 --after 3
"""
import argparse
import datetime
import glob
import re
import statistics
import sys
import time

import serial


def find_port():
    """The one CH340 port (/dev/cu.usbserial-*). Its number changes with the USB socket."""
    ports = sorted(glob.glob("/dev/cu.usbserial-*"))
    if len(ports) != 1:
        sys.exit("give -p: found %d serial ports %s" % (len(ports), ports))
    return ports[0]

UTC = re.compile(rb"utc=(\d{4}-\d\d-\d\dT\d\d:\d\d:\d\d\.\d{3})Z")


def read_until(s, pattern, timeout, log):
    """Read lines until one matches; returns (match, time of arrival) or (None, None)."""
    end = time.time() + timeout
    buf = b""
    while time.time() < end:
        data = s.read(256)
        if not data:
            continue
        now = time.time()
        buf += data
        while b"\n" in buf:
            line, buf = buf.split(b"\n", 1)
            if log and (b"timesync" in line or b"clock_step" in line):
                print("    hub: " + line.decode("utf-8", "replace").strip())
            m = pattern.search(line)
            if m:
                return m, now
    return None, None


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("-p", "--port", help="default: the one /dev/cu.usbserial-*")
    ap.add_argument("--runs", type=int, default=3)
    ap.add_argument("--after", type=float, default=3.0, help="seconds after the first sync")
    ap.add_argument("--samples", type=int, default=3)
    a = ap.parse_args()
    a.port = a.port or find_port()

    s = serial.Serial()
    s.port, s.baudrate, s.timeout = a.port, 115200, 0.005
    s.dtr = False   # DTR drives IO0: keep it inactive, or the chip boots into download mode
    s.rts = False
    s.open()
    results = []
    for run in range(1, a.runs + 1):
        s.rts = True   # EN low
        time.sleep(0.1)
        s.rts = False
        t0 = time.time()
        m, t = read_until(s, re.compile(rb"timesync: event=synced"), 90, True)
        if not m:
            print("run %d: no sync in 90 s" % run)
            continue
        print("run %d: first sync %.1f s after the reset" % (run, t - t0))
        # read (and print) the log for --after seconds, then ask
        read_until(s, re.compile(rb"(?!)"), a.after, True)
        diffs = []
        for _ in range(a.samples):
            s.reset_input_buffer()
            s.write(b"show time\r\n")
            m, t = read_until(s, UTC, 5, False)
            if not m:
                continue
            hub = datetime.datetime.strptime(m.group(1).decode(), "%Y-%m-%dT%H:%M:%S.%f")
            hub = hub.replace(tzinfo=datetime.timezone.utc).timestamp()
            diffs.append((hub - t) * 1000.0)
            time.sleep(1.0)
        if diffs:
            med = statistics.median(diffs)
            results.append(med)
            print("run %d: diff hub - here: %s ms, median %.0f ms" % (run, " ".join("%.0f" % d for d in diffs), med))
    s.close()
    if results:
        print("all runs, median diff in ms: %s" % " ".join("%.0f" % r for r in results))


if __name__ == "__main__":
    main()
