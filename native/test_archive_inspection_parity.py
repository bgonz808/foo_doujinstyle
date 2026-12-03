"""Compiled C++ archive-inspection parity against the source-only Python ZIP reference."""
import io
import json
import os
from pathlib import Path
import random
import subprocess
import tempfile
import unittest
import zlib
from io import BytesIO
from zipfile import ZipFile, ZipInfo, ZIP_STORED, ZIP_DEFLATED

from native.zip_inventory_reference import project


class ArchiveInspectionNativeParity(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        path = os.getenv('DOUJINSTYLE_TEST_ARCHIVE_INSPECTION')
        if not path or not Path(path).is_file():
            raise unittest.SkipTest('Compile native/test_archive_inspection.cpp with -lz first')
        cls.executable = path

    def native(self, contents):
        with tempfile.TemporaryDirectory() as folder:
            path = Path(folder) / 'archive.zip'
            path.write_bytes(contents)
            completed = subprocess.run([self.executable, str(path)], capture_output=True, timeout=10)
            self.assertEqual(completed.returncode, 0, completed.stderr.decode(errors='replace'))
            return json.loads(completed.stdout)

    def test_native_projection_matches_reference(self):
        rnd = random.Random(86013)
        for trial in range(45):
            data = io.BytesIO()
            with ZipFile(data, 'w') as archive:
                entries = rnd.randrange(1, 22)
                for index in range(entries):
                    extension = rnd.choice(('.flac', '.wav', '.ogg', '.mp3', '.jpg', '.nfo', '.txt', '.bin'))
                    folder = 'Album/' if rnd.random() > 0.3 else ''
                    name = f'{folder}{index:02}{extension}'
                    archive.writestr(name, rnd.randbytes(rnd.randrange(1, 7000)),
                                     compress_type=rnd.choice((ZIP_STORED, ZIP_DEFLATED)))
            with self.subTest(trial=trial):
                native = self.native(data.getvalue())
                with ZipFile(io.BytesIO(data.getvalue())) as archive:
                    expected = project(archive.infolist())
                for key in ('members', 'audio_members', 'audio', 'inventory', 'member_types',
                            'unknown_suffixes', 'sidecar_candidates', 'artwork'):
                    if key == 'sidecar_candidates':
                        names = [item.filename for item in ZipFile(io.BytesIO(data.getvalue())).infolist()]
                        expected_value = [names[i] for i in expected[key]]
                    else:
                        expected_value = expected[key]
                    self.assertEqual(native[key], expected_value, key)
                self.assertGreaterEqual(native['archive_http']['requests'], 1)

    def test_cover_choice_and_audio_prefix(self):
        raw = io.BytesIO()
        with ZipFile(raw, 'w') as archive:
            archive.writestr('cover.jpg', b'\xff\xd8\xff' + bytes(10))
            archive.writestr('Disc/03.wav', b'RIFF' + bytes(200))
        result = self.native(raw.getvalue())
        self.assertEqual(result['cached_front_cover'], 'cover.jpg')
        self.assertEqual(bytes.fromhex(result['cover_payload']), b'\xff\xd8\xff' + bytes(10))
        self.assertIn('prefix_status', result['audio_probes']['Disc/03.wav'])

    def test_rejects_corrupt_central_directory(self):
        raw = io.BytesIO()
        with ZipFile(raw, 'w') as archive:
            archive.writestr('a.flac', b'abc' * 100, compress_type=ZIP_DEFLATED)
        original = raw.getvalue()
        self.assertEqual(self.native(original)['audio_members'], 1)
        self.assertIn(self.native(original[:-10])['format'], ('zip_invalid_or_incomplete', 'unknown'))
        self.assertIn(self.native(original.replace(b'PK\x01\x02', b'PK\xff\xff'))['format'],
                      ('zip_invalid_or_incomplete', 'unknown'))


def flac_image(seconds, rate=44100):
    samples = rate * seconds
    packed = (rate << 44) | (1 << 41) | (15 << 36) | samples
    info = (4096).to_bytes(2, 'big') * 2 + bytes(6) + packed.to_bytes(8, 'big') + bytes(16)
    return b'fLaC' + b'\x80' + len(info).to_bytes(3, 'big') + info + bytes(256)


DISC1_CUE = ('REM DATE 2017\r\nPERFORMER "ROMZ RECORD"\r\nTITLE "夏"\r\nFILE "Disc-1.wav" WAVE\r\n'
             '  TRACK 01 AUDIO\r\n    TITLE "One"\r\n    INDEX 01 00:00:00\r\n'
             '  TRACK 02 AUDIO\r\n    TITLE "二"\r\n    PERFORMER "B"\r\n    INDEX 00 03:10:00\r\n'
             '    INDEX 01 03:12:30\r\n').encode('cp932')
DISC2_CUE = (b'\xef\xbb\xbfFILE "Disc-2.flac" WAVE\nTRACK 01 AUDIO\nTITLE "Three"\nINDEX 01 00:00:00\n'
             b'TRACK 02 AUDIO\nTITLE "Four"\nINDEX 01 01:00:00\n')


class ArchiveCueSheets(unittest.TestCase):
    """CUE sheets are indexed as bounded, parsed tracks resolved to archive members."""
    setUpClass = classmethod(ArchiveInspectionNativeParity.setUpClass.__func__)
    native = ArchiveInspectionNativeParity.native

    def test_zip_cue_sheets_parsed_and_resolved(self):
        raw = BytesIO()
        with ZipFile(raw, 'w') as archive:
            archive.writestr(ZipInfo('Album/Disc-1.flac'), flac_image(600), compress_type=ZIP_STORED)
            archive.writestr(ZipInfo('Album/Disc-1.cue'), DISC1_CUE, compress_type=ZIP_DEFLATED)
            archive.writestr(ZipInfo('Album/Disc-2.flac'), flac_image(300), compress_type=ZIP_STORED)
            archive.writestr(ZipInfo('Album/Disc-2.cue'), DISC2_CUE, compress_type=ZIP_DEFLATED)
            archive.writestr(ZipInfo('Album/broken.cue'), b'TRACK 01 AUDIO\n', compress_type=ZIP_STORED)
        sheets = self.native(raw.getvalue())['cue_sheets']
        self.assertEqual(sheets['Album/Disc-1.cue'], {
            'status': 'parsed', 'encoding': 'cp932', 'title': '夏', 'performer': 'ROMZ RECORD', 'date': '2017',
            'files': [{'name': 'Disc-1.wav', 'member': 'Album/Disc-1.flac', 'tracks': [
                {'number': 1, 'start': 0, 'end': 14430, 'title': 'One'},
                {'number': 2, 'start': 14430, 'title': '二', 'performer': 'B'}]}]})
        self.assertEqual((sheets['Album/Disc-2.cue']['encoding'], sheets['Album/Disc-2.cue']['files'][0]['member']),
                         ('utf-8', 'Album/Disc-2.flac'))
        self.assertEqual(sheets['Album/broken.cue'], {'status': 'malformed', 'encoding': 'utf-8'})


def rar4_block(kind, flags, body=b''):
    tail = bytes([kind]) + flags.to_bytes(2, 'little') + (7 + len(body)).to_bytes(2, 'little') + body
    return (zlib.crc32(tail) & 0xffff).to_bytes(2, 'little') + tail


def rar4_file(name, flags, method, data, unpacked):
    body = (len(data).to_bytes(4, 'little') + unpacked.to_bytes(4, 'little') + b'\x02' +
            zlib.crc32(data).to_bytes(4, 'little') + bytes(4) + b'\x1d' + bytes([method]) +
            len(name).to_bytes(2, 'little') + (0x20).to_bytes(4, 'little') + name)
    return rar4_block(0x74, flags | 0x8000, body) + data


RAR4 = b'Rar!\x1a\x07\x00'


class ArchiveHeadProbe(unittest.TestCase):
    """Non-ZIP archives are classified by head bytes (magic), never by the file name."""
    setUpClass = classmethod(ArchiveInspectionNativeParity.setUpClass.__func__)
    native = ArchiveInspectionNativeParity.native

    def test_rar4_inventory_by_magic_despite_zip_name(self):
        raw = (RAR4 + rar4_block(0x73, 0, bytes(6)) +
               rar4_file(b'Album\\01.flac', 0, 0x30, b'fLaC' + bytes(60), 64) +
               rar4_file(b'Album\\disc.cue', 0, 0x33, b'packed', 1939) +
               rar4_file(b'secret.flac', 0x0004, 0x30, b'X', 1) + rar4_block(0x7b, 0x4000))
        result = self.native(raw)  # written as archive.zip by the harness
        self.assertEqual(result['format'], 'rar')
        self.assertEqual(result['container'], {'kind': 'rar4', 'evidence': 'magic',
                                               'extension': 'zip', 'extension_mismatch': True})
        rar = result['rar']
        self.assertEqual((rar['version'], rar['complete'], rar['encrypted_headers'], rar['solid_archive']),
                         ('rar4', True, False, False))
        self.assertEqual((rar['members'], rar['stored'], rar['compressed'], rar['encrypted_members']), (3, 2, 1, 1))
        self.assertEqual((rar['audio_candidates'], rar['stored_audio_candidates']), (2, 2))
        first = rar['inventory'][0]
        self.assertEqual((first['path'], first['kind'], first['stored']), ('Album/01.flac', 'audio_candidate', True))
        self.assertEqual(raw[first['data_offset']:first['data_offset'] + 4], b'fLaC')

    def test_rar4_report_carries_inventory_probes_and_cover_like_zip(self):
        # The worker's indexing report for a RAR must be as complete as for a ZIP:
        # shared inventory, per-member header probes of stored audio, and a stored cover.
        samples = 441000
        packed = (44100 << 44) | (1 << 41) | (15 << 36) | samples
        info = (4096).to_bytes(2, 'big') * 2 + bytes(6) + packed.to_bytes(8, 'big') + bytes(16)
        flac = b'fLaC' + b'\x80' + len(info).to_bytes(3, 'big') + info + bytes(64)
        jpeg = b'\xff\xd8\xff\xe0' + bytes(60) + b'\xff\xd9'
        raw = (RAR4 + rar4_block(0x73, 0, bytes(6)) +
               rar4_file(b'Album\\01.flac', 0, 0x30, flac, len(flac)) +
               rar4_file(b'Album\\cover.jpg', 0, 0x30, jpeg, len(jpeg)) +
               rar4_file(b'Album\\disc.cue', 0, 0x33, b'packed', 1939) + rar4_block(0x7b, 0x4000))
        result = self.native(raw)
        self.assertEqual((result['format'], result['audio_members']), ('rar', 1))
        self.assertEqual([item['path'] for item in result['inventory']],
                         ['Album/01.flac', 'Album/cover.jpg', 'Album/disc.cue'])
        self.assertEqual(result['audio_probes']['Album/01.flac']['metadata']['sample_rate_hz'], 44100)
        self.assertIs(result['header_probe_pass_complete'], True)
        self.assertEqual(result['cached_front_cover'], 'Album/cover.jpg')
        self.assertEqual(bytes.fromhex(result['cover_payload']), jpeg)
        self.assertGreaterEqual(result['archive_http']['requests'], 1)

    def test_rar4_header_encryption_is_reported_not_guessed(self):
        result = self.native(RAR4 + rar4_block(0x73, 0x0080, bytes(6)))
        self.assertTrue(result['rar']['encrypted_headers'])
        self.assertEqual(result['rar']['members'], 0)

    def test_7z_signature_by_magic(self):
        result = self.native(b'7z\xbc\xaf\x27\x1c' + bytes(64))
        self.assertEqual((result['format'], result['container']['kind']), ('7z', '7z'))
        self.assertNotIn('rar', result)


if __name__ == '__main__': unittest.main()
