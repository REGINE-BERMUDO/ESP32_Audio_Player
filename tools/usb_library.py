"""Serve a folder of MP3s over Pocket Player's ESP32-S3 native USB port."""

import argparse
from concurrent.futures import ThreadPoolExecutor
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
CATALOG_WITH_LENGTH = (3, 4)
NATIVE_USB_ID = (0x303A, 0x1001)
DEFAULT_LIBRARY = Path(__file__).resolve().parents[1] / "usb-music"


def syncsafe_size(data):
    size = 0
    for byte in data:
        if byte & 0x80:
            return None
        size = (size << 7) | byte
    return size


def audio_bounds(stream):
    """Skip a valid leading ID3v2 tag so cover art stays on the laptop."""
    end = stream.seek(0, 2)
    stream.seek(0)
    header = stream.read(10)
    if len(header) < 10 or header[:3] != b"ID3" or header[3] not in (2, 3, 4):
        return 0, end
    size = syncsafe_size(header[6:10])
    if size is None:
        return 0, end
    start = 10 + size + (10 if header[3] == 4 and header[5] & 0x10 else 0)
    return (start, end - start) if start < end else (0, end)


def id3_title(stream, file_size):
    """Read a title without loading cover art or altering the audio stream."""
    header = stream.read(10)
    if len(header) == 10 and header[:3] == b"ID3" and header[3] in (2, 3, 4):
        version, flags = header[3], header[5]
        tag_size = syncsafe_size(header[6:10])
        # Older whole-tag unsynchronisation and compressed v2.2 tags need a separate parser.
        supported = not (version < 4 and flags & 0x80) and not (version == 2 and flags & 0x40)
        if supported and tag_size and tag_size <= file_size - 10:
            end = 10 + tag_size
            if version >= 3 and flags & 0x40:
                size_bytes = stream.read(4)
                extra = syncsafe_size(size_bytes) if version == 4 else 4 + int.from_bytes(size_bytes, "big")
                if len(size_bytes) != 4 or extra is None or not 4 <= extra <= tag_size:
                    end = 0
                else:
                    stream.seek(10 + extra)
            id_bytes = 3 if version == 2 else 4
            header_bytes = 6 if version == 2 else 10
            while stream.tell() + header_bytes <= end:
                frame = stream.read(header_bytes)
                if len(frame) != header_bytes or not frame[0]:
                    break
                size_bytes = frame[id_bytes:6 if version == 2 else 8]
                size = syncsafe_size(size_bytes) if version == 4 else int.from_bytes(size_bytes, "big")
                if not size or stream.tell() + size > end:
                    break
                if frame[:id_bytes] in (b"TT2", b"TIT2"):
                    format_flags = frame[9] if version >= 3 else 0
                    if format_flags & ~(0x02 if version == 4 else 0):
                        break
                    value = stream.read(min(size, 4096))
                    if version == 4 and (flags & 0x80 or format_flags & 0x02):
                        value = value.replace(b"\xff\x00", b"\xff")
                    encodings = ("latin-1", "utf-16", "utf-16-be", "utf-8")
                    if value and value[0] < len(encodings):
                        title = value[1:].decode(encodings[value[0]], errors="replace").split("\0", 1)[0]
                        if title.strip():
                            return title
                    break
                stream.seek(size, 1)
    if file_size >= 128:
        stream.seek(-128, 2)
        tag = stream.read(33)
        if tag[:3] == b"TAG":
            return tag[3:].decode("latin-1").rstrip("\0 ")
    return ""


def mp3_frame(data, offset):
    header = int.from_bytes(data[offset:offset + 4], "big")
    version = (header >> 19) & 3
    layer = (header >> 17) & 3
    bitrate_index = (header >> 12) & 15
    rate_index = (header >> 10) & 3
    if header >> 21 != 0x7ff or version == 1 or layer != 1 or not 1 <= bitrate_index <= 14 or rate_index == 3:
        return None
    mpeg1 = version == 3
    rates = (44100, 48000, 32000)
    rate = rates[rate_index] >> {3: 0, 2: 1, 0: 2}[version]
    bitrates = (32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320) if mpeg1 else (
                8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160)
    samples = 1152 if mpeg1 else 576
    size = (samples // 8) * bitrates[bitrate_index - 1] * 1000 // rate + ((header >> 9) & 1)
    mono = ((header >> 6) & 3) == 3
    side_info = (17 if mono else 32) if mpeg1 else (9 if mono else 17)
    return size, samples, rate, 4 + side_info, 2 if not (header & (1 << 16)) else 0


def duration_hint(stream):
    """Use the MP3 frame count when available and estimate unindexed tracks immediately."""
    start, length = audio_bounds(stream)
    end = start + length
    if length >= 128:
        stream.seek(end - 128)
        if stream.read(3) == b"TAG":
            end -= 128
    stream.seek(start)
    probe = stream.read(min(16384, end - start))
    offset = probe.find(b"\xff")
    while 0 <= offset <= len(probe) - 4:
        frame = mp3_frame(probe, offset)
        if not frame:
            offset = probe.find(b"\xff", offset + 1)
            continue
        size, samples, rate, xing_offset, crc_bytes = frame
        next_offset = offset + size
        after = mp3_frame(probe, next_offset) if next_offset + 4 <= len(probe) else None
        if (not after or after[2] != rate) and start + next_offset != end:
            offset = probe.find(b"\xff", offset + 1)
            continue
        for marker_offset in {xing_offset, xing_offset + crc_bytes}:
            marker = offset + marker_offset
            if marker + 12 <= next_offset and probe[marker:marker + 4] in (b"Xing", b"Info"):
                flags = int.from_bytes(probe[marker + 4:marker + 8], "big")
                count = int.from_bytes(probe[marker + 8:marker + 12], "big")
                if flags & 1 and 0 < count <= length // 24:
                    return count * samples * 1000 // rate, None
        marker = offset + 36
        if marker + 18 <= next_offset and probe[marker:marker + 4] == b"VBRI":
            count = int.from_bytes(probe[marker + 14:marker + 18], "big")
            if 0 < count <= length // 24:
                return count * samples * 1000 // rate, None
        bytes_scanned = size
        frame_count = 1
        position = next_offset
        while position + 4 <= len(probe):
            after = mp3_frame(probe, position)
            if not after or after[2] != rate:
                break
            position += after[0]
            bytes_scanned += after[0]
            frame_count += 1
        playing_bytes = end - start - offset
        estimate = playing_bytes * frame_count * samples * 1000 // (bytes_scanned * rate)
        return estimate, (start + offset, end, rate)
    return 0, None


def count_duration(path, bounds):
    """Refine an unindexed duration off the bridge's serial request path."""
    position, end, rate = bounds
    samples = 0
    try:
        with path.open("rb") as stream:
            while position + 4 <= end:
                stream.seek(position)
                frame = mp3_frame(stream.read(4), 0)
                if not frame or frame[2] != rate or position + frame[0] > end:
                    return None
                position += frame[0]
                samples += frame[1]
    except OSError:
        return None
    return samples * 1000 // rate if position == end else None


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


def catalog_packet(files, metadata, with_length):
    inventory = sum(1 << (slot - 1) for slot in files)
    titles = bytearray((TRACK_COUNT - NUMBERED_TRACKS) * TITLE_BYTES)
    for slot, path in files.items():
        if slot > NUMBERED_TRACKS:
            cached = metadata.get(path)
            title = cached[1] if cached else path.stem
            title = title.encode("utf-8")[:TITLE_BYTES - 1].decode("utf-8", "ignore").encode("utf-8")
            start = (slot - NUMBERED_TRACKS - 1) * TITLE_BYTES
            titles[start:start + len(title)] = title
    packet = struct.pack("<H", inventory) + titles
    if with_length:
        durations = [0] * TRACK_COUNT
        for slot, path in files.items():
            cached = metadata.get(path)
            if cached:
                durations[slot - 1] = min(cached[2], 0xffffffff)
        packet += struct.pack("<16I", *durations)
    return packet


class MusicSession:
    """Keep one open file for sequential reads and refresh only at catalog requests."""

    def __init__(self, folder):
        self.folder = folder
        self.files = {}
        self.metadata = {}
        self.duration_worker = ThreadPoolExecutor(max_workers=1, thread_name_prefix="usb-duration")
        self.stream = None
        self.slot = None

    def __enter__(self):
        return self

    def __exit__(self, *exception):
        self.close_stream()
        self.duration_worker.shutdown(wait=False, cancel_futures=True)

    def close_stream(self):
        if self.stream is not None:
            self.stream.close()
            self.stream = None
        self.slot = None

    def catalog(self, offset):
        if offset not in (0, 1, 2, *CATALOG_WITH_LENGTH):
            raise ValueError("Unknown catalog format")
        if offset not in (2, 4):
            self.close_stream()
        try:
            files = scan_folder(self.folder, self.files, active_slot=self.slot)
        except FileNotFoundError:
            files = {self.slot: self.files[self.slot]} if self.slot in self.files else {}
        if files != self.files:
            print(f"S3 found {len(files)} track(s).", flush=True)
        self.files = files
        if offset == 0:
            return bytes([sum(1 << (slot - 1) for slot in files if slot <= NUMBERED_TRACKS)])
        with_length = offset in CATALOG_WITH_LENGTH
        metadata = {}
        for slot, path in files.items():
            if not with_length and slot <= NUMBERED_TRACKS:
                continue
            try:
                info = path.stat()
                stamp = (info.st_size, info.st_mtime_ns)
                cached = self.metadata.get(path)
                if cached and cached[0] == stamp:
                    _, title, length, pending = cached
                    if pending and pending.done():
                        length = pending.result() or length
                        pending = None
                    metadata[path] = (stamp, title, length, pending)
                    continue
                if cached and cached[3]:
                    cached[3].cancel()
                with path.open("rb") as stream:
                    title = id3_title(stream, info.st_size)
                    length, bounds = duration_hint(stream)
                pending = self.duration_worker.submit(count_duration, path, bounds) if bounds else None
                metadata[path] = (stamp, " ".join(title.split()) or path.stem, length, pending)
            except OSError:
                pass
        for path, cached in self.metadata.items():
            if path not in metadata and cached[3]:
                cached[3].cancel()
        self.metadata = metadata
        return catalog_packet(files, metadata, with_length)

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
