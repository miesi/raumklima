#!/usr/bin/env python3
"""Non-interactive serial helper (for scripts and agents; idf.py monitor is interactive).

Reads the console for a fixed time, optionally resets the board first and sends
console commands. Run with the ESP-IDF python env (needs pyserial).

  serial_run.py [-p PORT] [--reset] [-t SECONDS] [-c "show status" -c ...]

"-c '@sleep 60'" waits 60 s inside the session (reads the console meanwhile). Opening the
port can reset the CH340 board, so a test with several steps runs in one session.
"""
import argparse
import glob
import sys
import time

import serial


def find_port():
    """The one CH340 port (/dev/cu.usbserial-*). Its number changes with the USB socket."""
    ports = sorted(glob.glob("/dev/cu.usbserial-*"))
    if len(ports) != 1:
        sys.exit("give -p: found %d serial ports %s" % (len(ports), ports))
    return ports[0]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("-p", "--port", help="default: the one /dev/cu.usbserial-*")
    ap.add_argument("-b", "--baud", type=int, default=115200)
    ap.add_argument("-t", "--time", type=float, default=10.0, help="seconds to read after the last command")
    ap.add_argument("--reset", action="store_true", help="pulse EN via RTS before reading")
    ap.add_argument("-c", "--cmd", action="append", default=[], help="console command, repeatable")
    ap.add_argument("--cmd-delay", type=float, default=1.5, help="seconds before each command")
    ap.add_argument("--repeat", type=int, default=1, help="send the command list this many times")
    ap.add_argument("--dtr", action="store_true",
                    help="set DTR (XIAO nRF54L15: its SAMD11 sends console data only with DTR)")
    a = ap.parse_args()
    a.port = a.port or find_port()

    # CrowPanel: DTR drives IO0 through the auto-reset transistor: keep it inactive, or the
    # chip boots into the ROM download mode. XIAO nRF54L15: --dtr.
    s = serial.Serial()
    s.port, s.baudrate, s.timeout = a.port, a.baud, 0.1
    s.dtr = a.dtr
    s.rts = False
    s.open()
    if a.reset:
        s.rts = True    # EN low
        time.sleep(0.1)
        s.rts = False
    out = sys.stdout

    def pump(seconds):
        end = time.time() + seconds
        while time.time() < end:
            data = s.read(4096)
            if data:
                out.write(data.decode("utf-8", "replace"))
                out.flush()

    for c in a.cmd * a.repeat:
        pump(a.cmd_delay)
        if c.startswith("@sleep "):   # pause inside one session: no new port open, no reset
            pump(float(c.split()[1]))
            continue
        s.write((c + "\r\n").encode())
    pump(a.time)
    s.close()


if __name__ == "__main__":
    main()
