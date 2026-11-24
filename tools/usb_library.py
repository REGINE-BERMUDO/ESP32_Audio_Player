"""Serve Pocket Player's seven track slots over the ESP32-S3 native USB port."""

import argparse
from contextlib import ExitStack, redirect_stderr, redirect_stdout
from pathlib import Path
import struct
import time
import zlib


REQUEST = struct.Struct("<4sIII")
REPLY = struct.Struct("<4sIHHI")
BLOCK_SIZE = 4096
TRACK_COUNT = 7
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


def serve(port, files):
    inventory = sum(1 << (slot - 1) for slot in files)
    announced = False
    backlog = bytearray()
    while True:
        backlog.extend(port.read(max(1, min(256, port.in_waiting))))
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
                if slot == 0 and offset == 0:
                    payload = bytes([inventory])
                    if not announced:
                        print(f"S3 found {len(files)} track(s).", flush=True)
                        announced = True
                elif slot in files:
                    stream, start, length = files[slot]
                    if offset > length:
                        raise ValueError("Track offset out of range")
                    stream.seek(start + offset)
                    expected = min(BLOCK_SIZE, length - offset)
                    payload = stream.read(expected)
                    if len(payload) != expected:
                        raise OSError("Track changed while the library was running")
                else:
                    status = 1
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


def wait_for_bridge(serial, list_ports, requested, files):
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
                    serve(port, files)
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
        with ExitStack() as stack:
            files = {}
            for slot in range(1, TRACK_COUNT + 1):
                path = args.folder / f"track{slot:02}.mp3"
                if path.is_file() and path.stat().st_size > 0:
                    stream = stack.enter_context(path.open("rb"))
                    files[slot] = stream, *audio_bounds(stream)
            print(f"USB library: {len(files)} track(s) in {args.folder}. Press Ctrl+C to stop.", flush=True)
            wait_for_bridge(serial, list_ports, args.port, files)
    except KeyboardInterrupt:
        return
    except (OSError, ValueError) as error:
        parser.exit(1, f"USB library: {error}\n")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("port", nargs="?", default="auto", help="Native USB COM port or auto (default)")
    parser.add_argument("folder", nargs="?", type=Path, default=DEFAULT_LIBRARY,
                        help=f"Folder with track01.mp3 through track{TRACK_COUNT:02}.mp3 (default: usb-music)")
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
