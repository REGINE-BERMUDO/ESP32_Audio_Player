"""Serve a folder of MP3s over Pocket Player's ESP32-S3 native USB port."""

import argparse
from contextlib import redirect_stderr, redirect_stdout
from pathlib import Path
import struct
import time
import zlib


REQUEST = struct.Struct("<4sIII")
REPLY = struct.Struct("<4sIHHI")
BLOCK_SIZE = 4096
NUMBERED_TRACKS = 7
TRACK_COUNT = 16
TITLE_BYTES = 64
NATIVE_USB_ID = (0x303A, 0x1001)
DEFAULT_LIBRARY = Path(__file__).resolve().parents[1] / "usb-music"


def audio_bounds(stream):
    """Skip a valid leading ID3v2 tag so cover art stays on the laptop."""
    end = stream.seek(0, 2)
    stream.seek(0)
    header = stream.read(10)
    if len(header) < 10 or header[:3] != b"ID3" or header[3] not in (2, 3, 4):
        return 0, end
    if any(byte & 0x80 for byte in header[6:10]):
        return 0, end
    size = 0
    for byte in header[6:10]:
        size = (size << 7) | byte
    start = 10 + size + (10 if header[3] == 4 and header[5] & 0x10 else 0)
    return (start, end - start) if start < end else (0, end)


def scan_folder(folder, previous, active_slot=None):
    paths = []
    for path in folder.iterdir():
        try:
            if path.suffix.lower() == ".mp3" and path.is_file() and path.stat().st_size:
                paths.append(path)
        except FileNotFoundError:
            continue
    paths.sort(key=lambda path: (path.name.casefold(), path.name))
    numbered = {f"track{slot:02}.mp3": slot for slot in range(1, NUMBERED_TRACKS + 1)}
    files = {active_slot: previous[active_slot]} if active_slot in previous else {}
    extra = []
    for path in paths:
        slot = numbered.get(path.name.lower())
        if slot is not None:
            files.setdefault(slot, path)
        else:
            extra.append(path)
    remaining = set(extra)
    for slot, path in previous.items():
        if slot > NUMBERED_TRACKS and path in remaining:
            files.setdefault(slot, path)
            remaining.remove(path)
    free = (slot for slot in range(NUMBERED_TRACKS + 1, TRACK_COUNT + 1) if slot not in files)
    files.update(zip(free, (path for path in extra if path in remaining)))
    return files


def catalog_packet(files):
    inventory = sum(1 << (slot - 1) for slot in files)
    titles = bytearray((TRACK_COUNT - NUMBERED_TRACKS) * TITLE_BYTES)
    for slot, path in files.items():
        if slot > NUMBERED_TRACKS:
            title = path.stem.encode("utf-8")[:TITLE_BYTES - 1].decode("utf-8", "ignore").encode("utf-8")
            start = (slot - NUMBERED_TRACKS - 1) * TITLE_BYTES
            titles[start:start + len(title)] = title
    return struct.pack("<H", inventory) + titles


class MusicSession:
    """Keep one open file for sequential reads and refresh only at catalog requests."""

    def __init__(self, folder):
        self.folder = folder
        self.files = {}
        self.stream = None
        self.slot = None

    def __enter__(self):
        return self

    def __exit__(self, *exception):
        self.close_stream()

    def close_stream(self):
        if self.stream is not None:
            self.stream.close()
            self.stream = None
        self.slot = None

    def catalog(self, offset):
        if offset not in (0, 1, 2):
            raise ValueError("Unknown catalog format")
        if offset != 2:
            self.close_stream()
        try:
            files = scan_folder(self.folder, self.files, active_slot=self.slot)
        except FileNotFoundError:
            files = {self.slot: self.files[self.slot]} if self.slot in self.files else {}
        if files != self.files:
            print(f"S3 found {len(files)} track(s).", flush=True)
        self.files = files
        packet = catalog_packet(files)
        return packet[:1] if offset == 0 else packet

    def read(self, slot, offset):
        if slot not in self.files:
            raise ValueError("Track slot is empty")
        if slot != self.slot or offset == 0:
            self.close_stream()
            self.stream = self.files[slot].open("rb")
            self.start, self.length = audio_bounds(self.stream)
            self.slot = slot
        if offset > self.length:
            raise ValueError("Track offset out of range")
        self.stream.seek(self.start + offset)
        expected = min(BLOCK_SIZE, self.length - offset)
        payload = self.stream.read(expected)
        if len(payload) != expected:
            raise OSError("Track ended while being read")
        return payload


def exchange_requests(port, library):
    backlog = bytearray()
    while True:
        backlog.extend(port.read(REQUEST.size - len(backlog)))
        while len(backlog) >= REQUEST.size:
            start = backlog.find(b"PPLQ")
            if start < 0:
                del backlog[:-3]
                break
            if start:
                del backlog[:start]
            if len(backlog) < REQUEST.size:
                break
            _, sequence, slot, offset = REQUEST.unpack_from(backlog)
            del backlog[:REQUEST.size]
            status = 0
            payload = b""
            try:
                payload = library.catalog(offset) if slot == 0 else library.read(slot, offset)
            except (OSError, ValueError):
                status, payload = 1, b""
            header = REPLY.pack(b"PPLR", sequence, status, len(payload), zlib.crc32(payload))
            port.write(header + payload)


def find_port(requested, ports):
    native_ports = [port.device for port in ports if (port.vid, port.pid) == NATIVE_USB_ID]
    if requested.lower() == "auto":
        if len(native_ports) > 1:
            raise ValueError(f"Multiple native USB ports: {', '.join(native_ports)}. Specify one by name.")
        return native_ports[0] if native_ports else None
    for port in ports:
        if port.device.upper() == requested.upper():
            if port.vid is not None and (port.vid, port.pid) != NATIVE_USB_ID:
                raise ValueError(f"{port.device} is {port.description}. Connect the S3's native USB socket.")
            return port.device
    return None


def wait_for_bridge(serial, list_ports, requested, library):
    last_message = None
    while True:
        name = find_port(requested, list_ports.comports())
        if name is None:
            target = "the S3's native USB socket" if requested.lower() == "auto" else requested
            message = f"Waiting for {target}. Connect a USB data cable."
        else:
            try:
                port = serial.Serial(port=None, baudrate=115200, timeout=0.2, write_timeout=1)
                port.port = name
                port.dtr = False
                port.rts = False
                with port:
                    print(f"Connected to {name}. Select USB on Pocket Player.", flush=True)
                    last_message = None
                    exchange_requests(port, library)
            except OSError as error:
                message = f"USB connection interrupted on {name}: {error}. Retrying."
        if message != last_message:
            print(message, flush=True)
            last_message = message
        time.sleep(1)


def run_library(args, parser):
    try:
        import serial
        from serial.tools import list_ports
    except ImportError:
        parser.error("PySerial is required. Run this script with your PlatformIO Python interpreter.")

    try:
        print(f"USB library folder: {args.folder}. Press Ctrl+C to stop.", flush=True)
        with MusicSession(args.folder) as library:
            wait_for_bridge(serial, list_ports, args.port, library)
    except KeyboardInterrupt:
        return
    except (OSError, ValueError) as error:
        parser.exit(1, f"USB library: {error}\n")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("port", nargs="?", default="auto", help="Native USB COM port or auto (default)")
    parser.add_argument("folder", nargs="?", type=Path, default=DEFAULT_LIBRARY,
                        help="Folder of MP3 files (default: usb-music)")
    parser.add_argument("--log", type=Path, help="Write status here when running without a terminal")
    args = parser.parse_args()
    if args.log is None:
        run_library(args, parser)
        return
    args.log.parent.mkdir(parents=True, exist_ok=True)
    with args.log.open("a", encoding="utf-8", buffering=1) as log:
        with redirect_stdout(log), redirect_stderr(log):
            run_library(args, parser)


if __name__ == "__main__":
    main()
