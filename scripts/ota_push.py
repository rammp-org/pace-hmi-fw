#!/usr/bin/env python3
"""Firmware updates over Ethernet, through the HMI's service link (components/service_link).

    python scripts/ota_push.py find                              # HMIs (and RACERs) on the LAN
    python scripts/ota_push.py info  --host 192.168.4.2          # what is running, and where
    python scripts/ota_push.py flash build/rammp-hmi-p4.bin      # write, restart, board confirms
    python scripts/ota_push.py rollback --host 192.168.4.2       # back to the previous image

Without --host, `info`, `flash` and `rollback` use the one HMI that answers `find`.

The wire protocol is the MIB's and the PACE RACERs': espp stream_frame frames on tcp :5555
(OTA is module 0, system is module 0x20), and a "PACE?" broadcast on udp :5556 that every
board answers with one JSON line. Standard library only.

The board refuses an update while the MIB reports the chair being driven. A board on the
old single-app partition table has to be flashed over USB once first (README).
"""

import argparse
import json
import socket
import struct
import sys
import time
import zlib

SERVICE_PORT = 5555
DISCOVERY_PORT = 5556
PROJECT = "rammp-hmi-p4"

MAGIC = 0x4F54
OTA, SYSTEM = 0x00, 0x20
# OTA module (espp detail/ota_stream_protocol.hpp)
BEGIN, DATA, FINISH, OK, ERROR, MARK_VALID, MARK_INVALID = 1, 2, 3, 5, 6, 9, 10
# system module (service_link.hpp)
INFO, INFO_REPLY = 0x02, 0x82
CHUNK = 4096


def frame(module, kind, payload=b""):
    head = struct.pack("<HBBBI", MAGIC, 0x10, module, kind, len(payload)) + payload
    return head + struct.pack("<I", zlib.crc32(head) & 0xFFFFFFFF)


def local_address_for(host):
    """This machine's address on the board's subnet, so Wi-Fi or a VPN cannot take the traffic."""
    probe = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    try:
        probe.connect((host, 9))
        return probe.getsockname()[0]
    finally:
        probe.close()


class Link:
    def __init__(self, host, port=SERVICE_PORT, timeout=3.0):
        self.sock = socket.socket()
        self.sock.bind((local_address_for(host), 0))
        self.sock.settimeout(timeout)
        self.sock.connect((host, port))
        self.buf = b""

    def close(self):
        self.sock.close()

    def request(self, module, kind, payload=b"", want=(), timeout=5.0):
        """Send one frame; the first reply on `module` whose type is in `want`, or (None, b"")."""
        self.sock.sendall(frame(module, kind, payload))
        end = time.monotonic() + timeout
        while time.monotonic() < end:
            while len(self.buf) >= 9:
                magic, _, mod, typ, n = struct.unpack("<HBBBI", self.buf[:9])
                if magic != MAGIC:
                    raise ValueError("not a service-link frame")
                if len(self.buf) < 9 + n + 4:
                    break
                packet, self.buf = self.buf[: 13 + n], self.buf[13 + n :]
                if zlib.crc32(packet[:-4]) != int.from_bytes(packet[-4:], "little"):
                    raise ValueError("service-link CRC mismatch")
                if mod == module and typ in want:
                    return typ, packet[9:-4]
            self.sock.settimeout(max(0.05, end - time.monotonic()))
            try:
                data = self.sock.recv(65536)
            except socket.timeout:
                break
            if not data:
                break
            self.buf += data
        return None, b""

    def ota(self, kind, payload=b"", timeout=5.0):
        typ, reply = self.request(OTA, kind, payload, want=(OK, ERROR), timeout=timeout)
        if typ is None:
            raise SystemExit(f"no reply to OTA request {kind}")
        if typ == ERROR:
            raise SystemExit(f"the board refused: {reply[4:].decode(errors='replace')}")
        return reply

    def info(self):
        typ, reply = self.request(SYSTEM, INFO, want=(INFO_REPLY,))
        if typ is None:
            raise SystemExit("no reply to the info request")
        return json.loads(reply)


def discover(timeout=1.5):
    """Broadcast "PACE?"; every board's JSON reply, with the address it came from."""
    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    sock.setsockopt(socket.SOL_SOCKET, socket.SO_BROADCAST, 1)
    sock.settimeout(0.1)
    sock.sendto(b"PACE?", ("255.255.255.255", DISCOVERY_PORT))
    boards, end = {}, time.monotonic() + timeout
    while time.monotonic() < end:
        try:
            data, (ip, _) = sock.recvfrom(2048)
            board = json.loads(data.decode())
        except (socket.timeout, ValueError):
            continue
        board["ip"] = ip
        boards[ip] = board
    sock.close()
    return list(boards.values())


def describe(board):
    pending = ", pending verify" if board.get("pending_verify") else ""
    return (f"{board.get('ip', '?'):15}  {board.get('product', '?')}  "
            f"{board.get('project', '?')} {board.get('version', '?')}  "
            f"in {board.get('partition', '?')}{pending}  up {board.get('uptime_s', '?')} s")


def the_hmi(host):
    if host:
        return host
    found = [b for b in discover() if b.get("project") == PROJECT]
    if len(found) != 1:
        raise SystemExit(f"{len(found)} HMIs answered the discovery: name one with --host")
    return found[0]["ip"]


def image_names(image):
    """(project, version) from the app description inside an ESP app image."""
    def cstr(start, end):
        return image[start:end].split(b"\0")[0].decode(errors="replace")
    return cstr(80, 112), cstr(48, 80)


def flash(host, path, force, mark_valid=False, confirm_timeout=120):
    with open(path, "rb") as f:
        image = f.read()
    if not image or image[0] != 0xE9:
        raise SystemExit(f"{path} is not an ESP app image")
    project, version = image_names(image)
    if project != PROJECT and not force:
        raise SystemExit(f"{path} is '{project}', not {PROJECT}: --force to flash it anyway")
    link = Link(host)
    before = link.info()
    print(f"running: {describe({**before, 'ip': host})}")
    print(f"sending: {project} {version}, {len(image) / 1024:.0f} KiB")
    link.ota(BEGIN, struct.pack("<I", len(image)), timeout=60)  # erases the other slot
    start = time.monotonic()
    for offset in range(0, len(image), CHUNK):
        link.ota(DATA, image[offset : offset + CHUNK])
        done = min(offset + CHUNK, len(image))
        print(f"\r  {100 * done // len(image):3d}%  {done / 1024:.0f} KiB", end="", flush=True)
    print(f"\n  written in {time.monotonic() - start:.0f} s; checking the image")
    link.ota(FINISH, timeout=60)
    link.close()
    print("  restarting into it")
    time.sleep(5)
    link = None
    for _ in range(45):
        try:
            link = Link(host)
            break
        except OSError:
            time.sleep(2)
    if link is None:
        raise SystemExit("the board did not come back: at its next reset the bootloader "
                         "returns to the previous image")
    after = link.info()
    print(f"running: {describe({**after, 'ip': host})}")
    if after.get("partition") == before.get("partition"):
        raise SystemExit("still in the same slot: the new image was not booted")
    if after.get("pending_verify") and mark_valid:
        link.ota(MARK_VALID)
        print("  marked valid (--mark-valid: the board's own check was skipped)")
    link.close()
    if after.get("pending_verify") and not mark_valid:
        wait_for_board_confirm(host, confirm_timeout)


def wait_for_board_confirm(host, timeout):
    """Leave the verdict to the board: it confirms a new image once its own health check
    has held (hmi_service_link.cpp: RTPS up for 20 s). Until then it is on probation, and
    the bootloader returns to the previous image at the next reset."""
    print(f"  waiting for the board to confirm it (up to {timeout} s)", end="", flush=True)
    start = time.monotonic()
    while time.monotonic() - start < timeout:
        time.sleep(2)
        try:
            link = Link(host)
            board = link.info()
            link.close()
        except (OSError, SystemExit):
            print("?", end="", flush=True)  # a moment without an answer: keep asking
            continue
        if not board.get("pending_verify"):
            print(f"\n  confirmed by the board {time.monotonic() - start:.0f} s later, "
                  f"up {board.get('uptime_s', '?')} s")
            return
        print(".", end="", flush=True)
    raise SystemExit(f"\n  not confirmed within {timeout} s: the image is still on probation, "
                     "and the board returns to the previous one at its next reset "
                     "(--mark-valid accepts it without the board's check)")


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("action", choices=["find", "info", "flash", "rollback"])
    parser.add_argument("image", nargs="?", help="flash: the app image (build/rammp-hmi-p4.bin)")
    parser.add_argument("--host", help="the HMI's address (default: the one that answers find)")
    parser.add_argument("--force", action="store_true", help="flash an image of another project")
    parser.add_argument("--mark-valid", action="store_true",
                        help="flash: accept the new image as soon as it answers, without waiting "
                        "for the board's own health check")
    parser.add_argument("--confirm-timeout", type=int, default=120, metavar="S",
                        help="flash: how long to wait for the board to confirm (default 120)")
    args = parser.parse_args()

    if args.action == "find":
        boards = discover()
        for board in boards:
            print(describe(board))
        if not boards:
            print("nothing answered on udp :%d" % DISCOVERY_PORT, file=sys.stderr)
        return 0 if boards else 1
    host = the_hmi(args.host)
    if args.action == "info":
        print(json.dumps(Link(host).info(), indent=2))
    elif args.action == "flash":
        if not args.image:
            parser.error("flash needs the app image")
        flash(host, args.image, args.force, args.mark_valid, args.confirm_timeout)
    elif args.action == "rollback":
        link = Link(host)
        # No reply on success: the board restarts into the previous image.
        typ, reply = link.request(OTA, MARK_INVALID, want=(OK, ERROR), timeout=3)
        if typ == ERROR:
            raise SystemExit(f"the board refused: {reply[4:].decode(errors='replace')}")
        print("rolling back: the board is restarting into the previous image")
    return 0


if __name__ == "__main__":
    sys.exit(main())
