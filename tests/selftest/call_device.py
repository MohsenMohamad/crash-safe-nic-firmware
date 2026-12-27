"""Stands for the device process in test_process_rows.py: a back-end that only knows enables
and call descriptors. Its last argument is a defect of VHU-09, or `none`."""

import json
import os
import signal
import socket
import struct
import sys
from pathlib import Path

HEADER = struct.Struct("<III")
OFFERED = {1: (1 << 30) | (1 << 32), 15: 1 << 3}
SET_CALL, SET_ENABLE = 13, 18


def serve(connection, defect):
    calls: dict[int, int] = {}
    enabled: set[int] = set()

    def set_call(queue, call):
        old = calls.get(queue)
        calls[queue] = call
        if defect == "off" or (queue in enabled and defect != "never"):
            for _ in range(2 if defect == "twice" else 1):
                os.eventfd_write(old if defect == "old" and old is not None else call, 1)

    while True:
        header, files, _, _ = socket.recv_fds(connection, HEADER.size, 8)
        if len(header) < HEADER.size:
            return
        request, flags, size = HEADER.unpack(header)
        payload = connection.recv(size) if size else b""
        if request == SET_CALL:
            set_call(payload[0], files[0])
        elif request == SET_ENABLE:
            enabled.add(payload[0])
        if request in OFFERED or flags & 8:
            answer = OFFERED.get(request, 0)
            connection.sendall(HEADER.pack(request, 5, 8) + struct.pack("<Q", answer))


def main():
    name, record, defect = sys.argv[1:]
    signal.signal(signal.SIGTERM, lambda *_: sys.exit(0))
    with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as listener:
        listener.bind(name)
        listener.listen(1)
        Path(record).write_text(json.dumps({"event": "listening"}) + "\n")
        connection, _ = listener.accept()
        with connection:
            serve(connection, defect)
        # `signal.pause` would miss a signal that comes right before it.
        signal.pthread_sigmask(signal.SIG_BLOCK, {signal.SIGTERM})
        signal.sigwait({signal.SIGTERM})


if __name__ == "__main__":
    main()
