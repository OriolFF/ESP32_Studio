#!/usr/bin/env python3
"""
serial_helper.py <port> <baud> - relay a serial port to stdin/stdout for the esp32_dev server.

Port bytes go to stdout as they arrive; stdin bytes go to the port. Exits when stdin closes
or the port goes away. The port is set up like retro/tools/sdcard.py does it: raw mode,
CLOCAL|CREAD, and HUPCL cleared so closing the port does not drop DTR (which would reset
the board). No extra packages needed.
"""
import errno
import os
import select
import signal
import sys
import termios
import tty


def main():
    if len(sys.argv) != 3:
        sys.exit("usage: serial_helper.py <port> <baud>")
    port, baud = sys.argv[1], int(sys.argv[2])
    speed = getattr(termios, f"B{baud}", baud)  # macOS accepts plain integers too
    try:
        fd = os.open(port, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
    except OSError as e:
        sys.exit(f"cannot open {port}: {e.strerror}")
    try:
        tty.setraw(fd)
        attrs = termios.tcgetattr(fd)
        attrs[4] = attrs[5] = speed
        attrs[2] &= ~termios.HUPCL
        attrs[2] |= termios.CLOCAL | termios.CREAD
        termios.tcsetattr(fd, termios.TCSANOW, attrs)
    except termios.error as e:
        os.close(fd)
        sys.exit(f"cannot configure {port}: {e}")

    signal.signal(signal.SIGTERM, lambda *_: (os.close(fd), sys.exit(0)))
    out = sys.stdout.buffer
    stdin = sys.stdin.fileno()
    pending = b""
    stdin_open = True
    while True:
        rl = [fd] + ([stdin] if stdin_open else [])
        wl = [fd] if pending else []
        r, w, _ = select.select(rl, wl, [], 1.0)
        if fd in r:
            try:
                data = os.read(fd, 4096)
            except OSError as e:
                if e.errno in (errno.EAGAIN, errno.EWOULDBLOCK):
                    data = None
                else:
                    sys.exit(f"read error: {e.strerror}")
            if data == b"":
                sys.exit("port closed")
            if data:
                out.write(data)
                out.flush()
        if stdin_open and stdin in r:
            data = os.read(stdin, 4096)
            if not data:
                stdin_open = False
                if not pending:
                    break
            pending += data
        if pending and (fd in w or not wl):
            try:
                n = os.write(fd, pending)
                pending = pending[n:]
            except OSError as e:
                if e.errno not in (errno.EAGAIN, errno.EWOULDBLOCK):
                    sys.exit(f"write error: {e.strerror}")
        if not stdin_open and not pending:
            break
    os.close(fd)


if __name__ == "__main__":
    main()
