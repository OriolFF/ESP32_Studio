#!/usr/bin/env python3
"""Opens a pseudo-terminal, prints the slave path, then echoes what arrives on the master as 'pty:<data>'."""
import os, pty, select, sys, time
master, slave = pty.openpty()
print(os.ttyname(slave), flush=True)
while True:
    r, _, _ = select.select([master, sys.stdin], [], [], 0.2)
    if sys.stdin in r and not os.read(sys.stdin.fileno(), 100):
        break
    if master in r:
        try:
            data = os.read(master, 1024)
        except OSError:
            continue
        os.write(master, b"pty:" + data)
