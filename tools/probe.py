#!/usr/bin/env python3
"""Talk to a DPS-4005PFC without any third-party modules.

  probe.py monitor [--seconds N] [--raw FILE]   decode the data stream (read-only)
  probe.py key NAME                             press one front panel key
  probe.py up N | down N                        turn the encoder N steps (1..15)

Commands only work after REM was pressed on the front panel.
"""

import argparse
import fcntl
import os
import select
import struct
import sys
import termios
import time

HEADER = b"\xeb\x90"
MIN_FRAME = 15
KEYS = {"U": 0x00, "u": 0x01, "N": 0x02, "I": 0x04, "ENT": 0x05,
        "F": 0x06, "P": 0x08, "CE": 0x09, "IO": 0x0C}


def open_port(path):
    fd = os.open(path, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
    attr = termios.tcgetattr(fd)
    attr[0] = termios.IGNPAR                                  # iflag
    attr[1] = 0                                               # oflag
    attr[2] = termios.CS8 | termios.CLOCAL | termios.CREAD    # cflag
    attr[3] = 0                                               # lflag
    attr[4] = attr[5] = termios.B1200
    termios.tcsetattr(fd, termios.TCSANOW, attr)
    # DTR powers the optocoupler of the supply.
    fcntl.ioctl(fd, termios.TIOCMBIS, struct.pack("I", termios.TIOCM_DTR))
    termios.tcflush(fd, termios.TCIFLUSH)
    return fd


def bcd(hi, lo):
    return (hi >> 4) * 1000 + (hi & 15) * 100 + (lo >> 4) * 10 + (lo & 15)


def decode(f):
    flags = f[14]
    return {
        "U": (f[2] << 8 | f[3]) / 100,
        "I": (f[4] << 8 | f[5]) / 1000,
        "P": bcd(f[6], f[7]) / 10,
        "Ulim": (f[8] << 8 | f[9]) / 100,
        "Ilim": (f[10] << 8 | f[11]) / 1000,
        "Plim": bcd(f[12], f[13]) / 10,
        "flags": flags,
    }


def describe(v):
    f = v["flags"]
    words = ["REM" if f & 0x02 else "panel", "ON" if f & 0x04 else "off"]
    if f & 0x08:
        words.append("OVERTEMP")
    words += [n for bit, n in ((0x10, "set-P"), (0x20, "set-I"), (0x40, "set-U"))
              if not f & bit]
    words.append("fine" if f & 0x80 else "norm")
    return ("U %5.2f I %5.3f P %5.1f | lim %5.2f %5.3f %5.1f | %02x %s" %
            (v["U"], v["I"], v["P"], v["Ulim"], v["Ilim"], v["Plim"], f,
             " ".join(words)))


def frames(fd, seconds, raw=None):
    """Yield (time, bytes) for each chunk starting with the frame header."""
    buf = b""
    start = time.monotonic()
    while time.monotonic() - start < seconds:
        if not select.select([fd], [], [], 0.2)[0]:
            continue
        data = os.read(fd, 256)
        if raw:
            raw.write(data)
        buf += data
        while True:
            first = buf.find(HEADER)
            if first < 0:
                buf = buf[-1:]
                break
            nxt = buf.find(HEADER, first + MIN_FRAME)
            if nxt < 0:
                buf = buf[first:]
                break
            yield time.monotonic() - start, buf[first:nxt]
            buf = buf[nxt:]


def monitor(fd, seconds, raw_path, every=False):
    raw = open(raw_path, "wb") if raw_path else None
    count, last, lengths = 0, None, {}
    for t, frame in frames(fd, seconds, raw):
        count += 1
        lengths[len(frame)] = lengths.get(len(frame), 0) + 1
        if every or frame != last:
            tail = frame[MIN_FRAME:].hex(" ")
            print("%6.2f %s%s" % (t, describe(decode(frame)),
                                  " | extra " + tail if tail else ""))
        last = frame
    print("%d frames in %.1f s, lengths %s" % (count, seconds, lengths))
    if last:
        print("last frame:", last.hex(" "))
    return count


def send(fd, cmd, arg):
    os.write(fd, HEADER + bytes((cmd, arg)))
    termios.tcdrain(fd)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", default="/dev/ttyUSB0")
    ap.add_argument("--seconds", type=float, default=3)
    ap.add_argument("--raw")
    ap.add_argument("--all", action="store_true", help="print repeated frames")
    ap.add_argument("action", choices=["monitor", "key", "up", "down"])
    ap.add_argument("value", nargs="?")
    args = ap.parse_args()

    fd = open_port(args.port)
    if args.action == "key":
        send(fd, 0xAA, KEYS[args.value])
    elif args.action in ("up", "down"):
        steps = int(args.value)
        if not 1 <= steps <= 15:
            sys.exit("steps must be 1..15")
        send(fd, 0x55 if args.action == "up" else 0xCC, steps)
    if not monitor(fd, args.seconds, args.raw, args.all):
        sys.exit("no frames received")


if __name__ == "__main__":
    main()
