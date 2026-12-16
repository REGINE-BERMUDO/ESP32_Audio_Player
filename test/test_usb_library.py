"""Host tests for Pocket Player's USB bridge and MP3 metadata."""

from io import BytesIO
from pathlib import Path
from tempfile import TemporaryDirectory
import struct
import unittest

from tools import usb_library as usb


class MetadataTests(unittest.TestCase):
    def test_syncsafe_size_uses_seven_bits_per_byte(self):
        self.assertEqual(usb.syncsafe_size(bytes([0, 0, 1, 2])), 130)

    def test_syncsafe_size_rejects_high_bit(self):
        self.assertIsNone(usb.syncsafe_size(bytes([0, 0, 0, 128])))

    def test_audio_bounds_keep_untagged_file(self):
        self.assertEqual(usb.audio_bounds(BytesIO(b"bare MP3 bytes")), (0, 14))

    def test_audio_bounds_skip_tag_and_footer(self):
        data = b"ID3\x04\x00\x10\x00\x00\x00\x04" + b"tag!" + bytes(10) + b"audio"
        self.assertEqual(usb.audio_bounds(BytesIO(data)), (24, 5))

    def test_audio_bounds_keep_file_with_truncated_tag(self):
        data = b"ID3\x04\x00\x00\x00\x00\x00\x20" + b"short"
        self.assertEqual(usb.audio_bounds(BytesIO(data)), (0, len(data)))

    def test_title_reads_id3v23_frame(self):
        title = b"\x00Pocket Player"
        frame = b"TIT2" + len(title).to_bytes(4, "big") + bytes(2) + title
        data = b"ID3\x03\x00\x00" + bytes([0, 0, 0, len(frame)]) + frame
        self.assertEqual(usb.id3_title(BytesIO(data), len(data)), "Pocket Player")

    def test_title_falls_back_to_id3v1(self):
        data = b"TAG" + b"Legacy title".ljust(30) + bytes(95)
        self.assertEqual(usb.id3_title(BytesIO(data), len(data)), "Legacy title")

    def test_frame_rejects_non_mp3_header(self):
        self.assertIsNone(usb.mp3_frame(b"\x00\x00\x00\x00", 0))

    def test_duration_estimates_unindexed_cbr_track(self):
        frame = bytes.fromhex("fffb9000") + bytes(413)
        duration, bounds = usb.duration_hint(BytesIO(frame * 10))
        self.assertEqual(duration, 10 * 1152 * 1000 // 44100)
        self.assertEqual(bounds, (0, 4170, 44100))


class CatalogTests(unittest.TestCase):
    def setUp(self):
        temp = TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.folder = Path(temp.name)

    def add_file(self, name, data=b"mp3 payload"):
        path = self.folder / name
        path.write_bytes(data)
        return path

    def test_scan_preserves_reserved_slot_and_sorts_normal_names(self):
        first = self.add_file("Alpha.mp3")
        second = self.add_file("zulu.mp3")
        reserved = self.add_file("TRACK03.MP3")
        self.add_file("empty.mp3", b"")
        self.add_file("notes.txt")
        self.assertEqual(usb.scan_folder(self.folder, {}), {3: reserved, 8: first, 9: second})

    def test_rescan_preserves_slot_when_song_added(self):
        original = self.add_file("Zulu.mp3")
        before = usb.scan_folder(self.folder, {})
        added = self.add_file("Alpha.mp3")
        self.assertEqual(usb.scan_folder(self.folder, before), {8: original, 9: added})

    def test_catalog_encodes_title_mask_and_duration(self):
        track = self.add_file("track.mp3")
        packet = usb.catalog_packet({8: track}, {track: (None, "Song", 3123)}, True)
        self.assertEqual(struct.unpack_from("<H", packet)[0], 1 << 7)
        self.assertEqual(packet[2:7], b"Song\x00")
        durations = struct.unpack("<16I", packet[-64:])
        self.assertEqual(durations[7], 3123)
        self.assertEqual(sum(durations), 3123)

    def test_catalog_truncates_titles_on_utf8_boundary(self):
        track = self.add_file("track.mp3")
        packet = usb.catalog_packet({8: track}, {track: (None, "あ" * 40, 0)}, False)
        encoded = packet[2:2 + usb.TITLE_BYTES].rstrip(b"\x00")
        self.assertEqual(encoded.decode("utf-8"), "あ" * 21)


if __name__ == "__main__":
    unittest.main()
