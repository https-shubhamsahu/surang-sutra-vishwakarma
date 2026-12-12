#!/usr/bin/env python3
"""Read the SUTRA base over serial, save a CSV, print a live one-line summary.

Run:  python3 -I tools/base_logger.py /dev/ttyACM0
Stop with Ctrl-C. Output: runs/run-<timestamp>.csv (next to this tools/ folder).
"""
import csv
import os
import re
import sys
import time
from datetime import datetime

import serial  # pyserial

HEADER = ["base_ms", "src", "seq", "hops", "path", "rssi_last_hop_dbm"]
STAT_RE = re.compile(r"#STAT rx=(\d+) exp=(\d+) delivery=(\d+)%")


def main():
    port = sys.argv[1] if len(sys.argv) > 1 else "/dev/ttyACM0"
    runs = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "runs")
    os.makedirs(runs, exist_ok=True)
    path = os.path.join(runs, "run-%s.csv" % datetime.now().strftime("%Y%m%d-%H%M%S"))

    hops_sum = n = 0
    last_rssi = None
    delivery = None  # from the base's own #STAT line (last 30 s)

    with serial.Serial(port, 115200, timeout=1) as ser, open(path, "w", newline="") as f:
        out = csv.writer(f)
        out.writerow(HEADER)
        print("logging %s -> %s" % (port, os.path.normpath(path)))
        try:
            while True:
                line = ser.readline().decode("ascii", errors="ignore").strip()
                if not line:
                    continue
                m = STAT_RE.match(line)
                if m:
                    delivery = int(m.group(3))
                elif not line.startswith("#"):
                    cols = line.split(",")
                    if len(cols) != len(HEADER):
                        continue
                    try:
                        hops, rssi = int(cols[3]), int(cols[5])
                    except ValueError:
                        continue
                    out.writerow(cols)
                    f.flush()
                    n += 1
                    hops_sum += hops
                    last_rssi = rssi
                else:
                    continue
                print("\rdelivery(30s) %s | packets %d | mean hops %.2f | last RSSI %s dBm   " % (
                    "--" if delivery is None else "%d%%" % delivery,
                    n, hops_sum / n if n else 0.0,
                    "--" if last_rssi is None else last_rssi), end="", flush=True)
        except KeyboardInterrupt:
            print("\nsaved %s (%d packets)" % (os.path.normpath(path), n))


if __name__ == "__main__":
    main()
