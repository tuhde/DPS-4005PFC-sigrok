#!/usr/bin/env python3
"""A fake DPS-4005PFC on a TCP port, behaving like the real one was observed to.

Use it with sigrok's raw TCP transport:
    sigrok-cli -d dps-4005pfc:conn=tcp-raw/127.0.0.1/4005 --show
"""

import argparse
import select
import socket
import threading
import time

FRAME_PERIOD = 0.135
LOAD_OHMS = 47.0
# Commands sent closer together than this get lost.
MIN_SPACING = 0.1


def bcd(value):
    return bytes.fromhex("%04d" % value)


class Supply:
    def __init__(self, remote=True):
        self.remote = remote
        self.output = False
        self.overtemp = False
        self.fine = False
        self.mode = None          # "U", "I" or "P" while setting
        self.saved = None
        self.u_limit = 5          # V
        self.i_limit = 4500       # mA
        self.voltage = 500        # output voltage setting, 10 mV
        self.stuck = False        # ignore encoder steps
        self.log = []             # (command, argument) received
        self.last_command = 0.0

    def measured(self):
        """(10 mV, mA, 100 mW), the load in parallel with the setting."""
        u = self.voltage / 100
        if not self.output:
            return self.voltage, 0, 0
        i = u / LOAD_OHMS
        if i > self.i_limit / 1000:
            i = self.i_limit / 1000
            u = i * LOAD_OHMS
        return round(u * 100), round(i * 1000), round(u * i * 10)

    def frame(self):
        u, i, p = self.measured()
        flags = (self.remote << 1 | self.output << 2 | self.overtemp << 3 |
                 (self.mode != "P") << 4 | (self.mode != "I") << 5 |
                 (self.mode != "U") << 6 | self.fine << 7)
        p_limit = self.u_limit * self.i_limit // 100
        return (b"\xeb\x90" + (u).to_bytes(2, "big") + i.to_bytes(2, "big") +
                bcd(p) + (self.u_limit * 100).to_bytes(2, "big") +
                self.i_limit.to_bytes(2, "big") + bcd(p_limit) +
                bytes((flags, 0)))

    def command(self, cmd, arg):
        now = time.monotonic()
        lost = now - self.last_command < MIN_SPACING
        self.last_command = now
        if lost or not self.remote:
            return
        self.log.append((cmd, arg))
        if cmd == 0xAA:
            self.key(arg)
        elif cmd in (0x55, 0xCC) and 1 <= arg <= 15 and not self.stuck:
            self.turn(arg if cmd == 0x55 else -arg)

    def key(self, key):
        mode = {0x00: "U", 0x04: "I", 0x08: "P"}.get(key)
        if mode and not self.mode:
            self.mode = mode
            self.saved = (self.u_limit, self.i_limit)
        elif key in (0x05, 0x01) and self.mode:       # ENT, u
            if key == 0x01:
                self.u_limit, self.i_limit = self.saved
            if self.mode == "U":
                self.voltage = self.u_limit * 100
            self.mode = None
        elif key == 0x09 and self.mode:               # CE
            self.u_limit, self.i_limit = self.saved
        elif key in (0x02, 0x06):
            self.fine = key == 0x06
        elif key == 0x0C:
            self.output = not self.output

    def turn(self, steps):
        if self.mode == "U":
            self.u_limit = min(max(self.u_limit + steps, 0), 40)
            self.voltage = min(self.voltage, self.u_limit * 100)
        elif self.mode == "I":
            step = 10 if self.fine else 100
            self.i_limit = min(max(self.i_limit + steps * step, 0), 5100)
        elif self.mode == "P" and self.u_limit:
            power = self.u_limit * self.i_limit / 1000 + steps
            self.i_limit = min(max(int(power / self.u_limit * 100) * 10, 0), 5100)
        else:
            step = 1 if self.fine else 100
            self.voltage = min(max(self.voltage + steps * step, 0),
                               self.u_limit * 100)


class Server(threading.Thread):
    """Serves one connection at a time, keeping the supply state in between."""

    def __init__(self, supply, port=0, replay=None):
        super().__init__(daemon=True)
        self.supply = supply
        self.replay = replay          # bytes to send over and over instead
        self.sock = socket.create_server(("127.0.0.1", port))
        self.port = self.sock.getsockname()[1]

    def run(self):
        while True:
            conn, _ = self.sock.accept()
            with conn:
                try:
                    self.serve(conn)
                except OSError:
                    pass

    def serve(self, conn):
        buf = b""
        next_frame = time.monotonic()
        while True:
            wait = max(0, next_frame - time.monotonic())
            if select.select([conn], [], [], wait)[0]:
                data = conn.recv(256)
                if not data:
                    return
                buf += data
                while len(buf) >= 4:
                    if buf[:2] != b"\xeb\x90":
                        buf = buf[1:]
                        continue
                    self.supply.command(buf[2], buf[3])
                    buf = buf[4:]
            if time.monotonic() >= next_frame:
                conn.sendall(self.replay or self.supply.frame())
                next_frame = time.monotonic() + FRAME_PERIOD


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", type=int, default=4005)
    ap.add_argument("--no-rem", action="store_true", help="REM not pressed")
    args = ap.parse_args()
    server = Server(Supply(remote=not args.no_rem), args.port)
    server.start()
    print("listening on tcp-raw/127.0.0.1/%d" % server.port)
    last = None
    while True:
        s = server.supply
        state = (s.output, s.u_limit, s.voltage, s.i_limit, s.mode, s.fine)
        if state != last:
            print("output %d  Ulim %d V  Uset %.2f V  Ilim %.3f A  mode %s  fine %d"
                  % (s.output, s.u_limit, s.voltage / 100, s.i_limit / 1000,
                     s.mode, s.fine))
            last = state
        time.sleep(0.1)


if __name__ == "__main__":
    main()
