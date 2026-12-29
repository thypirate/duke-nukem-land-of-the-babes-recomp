import importlib.util
import json
import struct
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path


PROJECT = Path(__file__).resolve().parents[1]
SCRIPT = PROJECT / "tools" / "make_overlay_list.py"
PYTHON = sys.executable

spec = importlib.util.spec_from_file_location("make_overlay_list", SCRIPT)
maker = importlib.util.module_from_spec(spec)
spec.loader.exec_module(maker)

EXE_BASE = 0x80010000
EXE_OFFSET = 0x800
EXE_TEXT_SIZE = 0x67800
SLOT0_BASE = 0x800771F8
SLOT1_BASE = 0x800F4878

LEVEL_NUMBERS = (0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14,
                 23, 24, 28, 29, 30, 31)


def put_u32(data, base, address, value, offset=0):
    at = offset + address - base
    struct.pack_into("<I", data, at, value)


def level_entry(number):
    return SLOT1_BASE + 0x104 + 4 * number


class OverlayFixture:
    def __init__(self, root):
        self.root = root
        self.files = {}
        self.build()

    def build(self):
        exe = bytearray(EXE_OFFSET + EXE_TEXT_SIZE)
        exe[:8] = b"PS-X EXE"
        struct.pack_into("<II", exe, 0x18, EXE_BASE, EXE_TEXT_SIZE)
        slot_words = [
            (0x80015D8C, 0x800771F8),
            (0x80015D90, 0x800F4878),
            (0x80044904, 0x3C028001),
            (0x80044908, 0x3C038001),
            (0x80044914, 0x8C425D8C),
            (0x80044918, 0x8C635D90),
            (0x80044954, 0x00111080),
            (0x80044958, 0x02021021),
            (0x8004495C, 0x8C500000),
            (0x80044970, 0x0C0192B9),
            (0x80044974, 0x02002021),
            (0x800449CC, 0x3C028007),
            (0x800449D0, 0x244203B0),
            (0x800449D4, 0x001280C0),
            (0x80044A04, 0x0C01123C),
            (0x80044A7C, 0x3C058001),
            (0x80044A80, 0x24A55608),
            (0x80044AA4, 0x3C058001),
            (0x80044AA8, 0x24A55618),
            (0x80044AEC, 0x0C01123C),
            (0x80017150, 0x8C420004),
            (0x80017158, 0x0040F809),
            (0x800703B4, 0x80077AB8),
            (0x800703BC, 0x800E7344),
            # The start-up routine that patches two words, and the two words.
            (0x80017040, 0x0C005C95), (0x80017258, 0x3C038006), (0x8001725C, 0x2464F104),
            (0x80017260, 0x8C62F104), (0x80017264, 0x24840004), (0x8001726C, 0x34420001),
            (0x80017270, 0xAC62F104), (0x80017274, 0x8C820000), (0x8001727C, 0x34420001),
            (0x80017284, 0xAC820000),
            (0x8005F104, 0x016C5820), (0x8005F108, 0x016D1020),
        ]
        for address, word in slot_words:
            put_u32(exe, EXE_BASE, address, word, EXE_OFFSET)

        string_addresses = [0x80070400, 0x80070420, 0x80070440]
        for index, (address, text) in enumerate(zip(string_addresses, (b"MENU.OVR", b"GAME.OVR", b"MOVIE.OVR"))):
            for i, byte in enumerate(text):
                exe[EXE_OFFSET + address - EXE_BASE + i] = byte
            exe[EXE_OFFSET + address - EXE_BASE + len(text)] = 0
            put_u32(exe, EXE_BASE, 0x800703B0 + index * 8, address, EXE_OFFSET)

        level_sizes = {}
        for number in range(15):
            # Levels 7 and up end above 0x800F8000, where the low half of lui/addiu is negative.
            level_sizes[number] = 1024 + number if number < 7 else 0x4000 + 4 * number
        for number in (23, 24, 28, 29, 30, 31):
            level_sizes[number] = 1024 + number

        for index in range(16):
            table_address = 0x80013F4C + index * 4
            if index == 0:
                put_u32(exe, EXE_BASE, table_address, 0, EXE_OFFSET)
                continue
            level = index - 1
            code_address = 0x80014000 + level * 16
            put_u32(exe, EXE_BASE, table_address, code_address, EXE_OFFSET)
            size = level_sizes[level]
            end_address = SLOT1_BASE + size + (4 if level == 5 else 0)
            put_u32(exe, EXE_BASE, code_address, 0x3C030000, EXE_OFFSET)
            put_u32(exe, EXE_BASE, code_address + 4, 0x3C020000 | ((end_address + 0x8000) >> 16), EXE_OFFSET)
            low_word = 0x24420000 | (end_address & 0xFFFF)
            if level == 14:  # the last case falls through: no j
                put_u32(exe, EXE_BASE, code_address + 8, low_word, EXE_OFFSET)
                continue
            put_u32(exe, EXE_BASE, code_address + 8, 0x08000000 | ((0x80014000 >> 2) & 0x03FFFFFF),
                    EXE_OFFSET)
            put_u32(exe, EXE_BASE, code_address + 12, low_word, EXE_OFFSET)

        entry_words = [
            (0x800A62AC, 0x3C03800E), (0x800A62B4, 0x24637534),
            (0x800A62C8, 0x0040F809), (0x800A7184, 0x3C03800E),
            (0x800A718C, 0x24637534), (0x800B097C, 0x3C07800E),
            (0x800B0980, 0x24E775B4), (0x800B099C, 0x0040F809),
            (0x800CA850, 0x3C02800E), (0x800CA854, 0x245275B4),
            (0x800CAD74, 0x3C03800E), (0x800CAD80, 0x24637638),
        ]
        game = bytearray(513660)
        for address, word in entry_words:
            put_u32(game, SLOT0_BASE, address, word)

        game_entry_addresses = [0x800A100C, 0x8009D578, 0x800E7344]
        for address in game_entry_addresses:
            put_u32(game, SLOT0_BASE, address, 0x27BDFFD0)
        put_u32(game, SLOT0_BASE, SLOT0_BASE + 0x100, 0x27BDFFD0)

        menu = bytearray(8892)
        put_u32(menu, SLOT0_BASE, SLOT0_BASE + 0x200, 0x27BDFFD0)
        put_u32(menu, SLOT0_BASE, 0x80077AB8, 0x27BDFFD0)
        movie = bytearray(4376)
        put_u32(movie, SLOT0_BASE, SLOT0_BASE + 0x300, 0x27BDFFD0)

        tables = (
            (0x800E7534, 32),
            (0x800E75B4, 33),
            (0x800E7638, 33),
        )
        for table_address, count in tables:
            for index in range(count):
                if index in LEVEL_NUMBERS:
                    value = level_entry(index)
                elif index < 32:
                    value = SLOT1_BASE + 0x100
                else:
                    value = 0x800A100C
                put_u32(game, SLOT0_BASE, table_address + index * 4, value)

        base = bytearray(1616)
        put_u32(base, SLOT1_BASE, SLOT1_BASE + 0x100, 0x27BDFFD0)

        for number in LEVEL_NUMBERS:
            size = level_sizes[number]
            level = bytearray(size)
            put_u32(level, SLOT1_BASE, level_entry(number), 0x27BDFFD0)
            self.files[f"ZOVR/LEVEL{number:02d}.OVR"] = level

        exe_words = (
            (0x80010100, 0x0C000000 | (((SLOT0_BASE + 0x100) >> 2) & 0x03FFFFFF)),
            (0x80010104, 0x0C000000 | (((SLOT0_BASE + 0x200) >> 2) & 0x03FFFFFF)),
            (0x80010108, 0x0C000000 | (((SLOT0_BASE + 0x300) >> 2) & 0x03FFFFFF)),
        )
        for address, word in exe_words:
            put_u32(exe, EXE_BASE, address, word, EXE_OFFSET)

        self.files["SLUS_010.02"] = exe
        self.files["ZOVR/GAME.OVR"] = game
        self.files["ZOVR/MENU.OVR"] = menu
        self.files["ZOVR/MOVIE.OVR"] = movie
        self.files["ZOVR/BASEOVR.OVR"] = base

    def write(self):
        for name, body in self.files.items():
            path = self.root / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(bytes(body))

    def mutation(self, name, address, word, base, offset=0):
        body = bytearray(self.files[name])
        put_u32(body, base, address, word, offset)
        self.files[name] = body
        path = self.root / name
        path.write_bytes(bytes(body))


class MakeOverlayListTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.root = Path(self.temp.name)
        self.fixture = OverlayFixture(self.root)
        self.fixture.write()
        self.out = self.root / "overlays.json"

    def tearDown(self):
        self.temp.cleanup()

    def run_cli(self, out=None, check=False):
        target = out or self.out
        command = [PYTHON, str(SCRIPT), "--files", str(self.root), "--out", str(target)]
        if check:
            command.append("--check")
        return subprocess.run(command, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                              text=True, check=False)

    def test_good_profile_entries_and_determinism(self):
        first = self.run_cli()
        self.assertEqual(first.returncode, 0, first.stderr)
        profile = json.loads(self.out.read_text(encoding="utf-8"))
        self.assertEqual(len(profile["images"]), 26)
        by_name = {image["files"][0]: image for image in profile["images"] if "files" in image}
        self.assertEqual(len(by_name), 25)
        self.assertIn(hex(SLOT1_BASE + 0x100), by_name["ZOVR/BASEOVR.OVR"]["entries"])
        for number in LEVEL_NUMBERS:
            name = f"ZOVR/LEVEL{number:02d}.OVR"
            self.assertEqual(by_name[name]["entries"], [hex(level_entry(number))])
        self.assertIn("0x80077ab8", by_name["ZOVR/MENU.OVR"]["entries"])
        self.assertIn("0x800e7344", by_name["ZOVR/GAME.OVR"]["entries"])

        bytes1 = self.out.read_bytes()
        second = self.run_cli()
        self.assertEqual(second.returncode, 0, second.stderr)
        self.assertEqual(bytes1, self.out.read_bytes())
        checked = self.run_cli(check=True)
        self.assertEqual(checked.returncode, 0, checked.stderr)

        self.out.write_bytes(bytes1 + b"x")
        changed = self.run_cli(check=True)
        self.assertEqual(changed.returncode, 1)
        self.assertTrue(changed.stderr)

        self.assertEqual(self.out.read_bytes(), bytes1 + b"x")

    def test_check_does_not_create_output(self):
        self.assertEqual(self.run_cli(check=True).returncode, 1)
        self.assertFalse(self.out.exists())

    def test_header(self):
        for offset in (0, 0x18, 0x1C):
            with self.subTest(offset=offset):
                self.fixture.write()
                path = self.root / "SLUS_010.02"
                data = bytearray(path.read_bytes())
                data[offset] ^= 1
                path.write_bytes(data)
                self.assertEqual(self.run_cli().returncode, 1)

    def test_signed_level_end(self):
        for level in (6, 7):
            for offset in (4, 12):
                with self.subTest(level=level, offset=offset):
                    self.fixture.write()
                    path = self.root / "SLUS_010.02"
                    data = bytearray(path.read_bytes())
                    data[EXE_OFFSET + 0x4000 + 16 * level + offset] ^= 1
                    path.write_bytes(data)
                    result = self.run_cli()
                    self.assertEqual(result.returncode, 1)
                    self.assertIn(f"LEVEL{level:02d}.OVR", result.stderr)

    def test_level_routing(self):
        _, overlays = maker.load_inputs(self.root)
        self.assertEqual(maker.level_file_for(25, overlays), "ZOVR/BASEOVR.OVR")
        self.assertEqual(maker.level_file_for(29, overlays), "ZOVR/LEVEL29.OVR")

    def test_scan_stops_at_slot_zero(self):
        exe, overlays = maker.load_inputs(self.root)
        data = bytearray(exe)
        put_u32(data, EXE_BASE, SLOT0_BASE, 0x0C000000 | ((SLOT0_BASE >> 2) & 0x03FFFFFF), EXE_OFFSET)
        self.assertEqual(maker.scan_exe_calls(data, overlays), maker.scan_exe_calls(exe, overlays))

    def test_patch_word_checks(self):
        exe = self.fixture.files["SLUS_010.02"]
        for address in (0x80017040, 0x80017258, 0x8001725C, 0x80017260, 0x80017264,
                        0x8001726C, 0x80017270, 0x80017274, 0x8001727C, 0x80017284,
                        0x8005F104, 0x8005F108):
            with self.subTest(address=hex(address)):
                changed = bytearray(exe)
                changed[EXE_OFFSET + address - EXE_BASE] ^= 1
                with self.assertRaisesRegex(maker.OverlayError, hex(address)):
                    maker.patched_image(changed, [])

    def test_patch_extent(self):
        exe = self.fixture.files["SLUS_010.02"]
        end = EXE_OFFSET + 0x8005F1A4 - EXE_BASE
        with self.assertRaisesRegex(maker.OverlayError, "truncated"):
            maker.patched_image(exe[:end - 1], [])
        extent, = maker.patched_image(exe[:end], [])["extents"]
        self.assertEqual(extent["address"], "0x8005f0e4")
        self.assertEqual(extent["size"], "0x000000c0")
        self.assertEqual(extent["entries"], ["0x8005f0e4"])
        self.assertEqual([(p["address"], p["value"]) for p in extent["runtime_patches"]],
                         [("0x8005f104", "0x016c5821"), ("0x8005f108", "0x016d1021")])

    def test_framework_agrees(self):
        first = self.run_cli()
        self.assertEqual(first.returncode, 0, first.stderr)
        pipeline_dir = PROJECT / "psxrecomp" / "tools"
        if not pipeline_dir.is_dir():
            self.skipTest("psxrecomp/tools not present")
        sys.path.insert(0, str(pipeline_dir))
        try:
            import aot_overlay_pipeline as pipeline
        finally:
            sys.path.pop(0)

        class FakeDisc:
            def __init__(self, files):
                self.data = {name.upper(): bytes(body) for name, body in files.items()}
                self.files = {name.upper(): (10, len(body)) for name, body in files.items()}

            def read(self, name):
                return self.data[name.upper()]

        profile = json.loads(self.out.read_text(encoding="utf-8"))
        disc = FakeDisc(self.fixture.files)
        pipeline.verify_evidence(disc, profile["checks"])
        sources = pipeline.positioned_sources(disc, profile["images"], None,
                                              pipeline.main_ram_bytes(profile))
        self.assertEqual(len(sources), 26)
        patched = sources[-1]
        self.assertEqual(patched["base"], 0x8005F0E4)
        self.assertEqual(len(patched["body"]), 0xC0)
        self.assertEqual(struct.unpack_from("<2I", patched["body"], 0x20), (0x016C5821, 0x016D1021))
        self.assertEqual(pipeline.declared_dispatch_entries(patched), {0x8005F104})
        for source in sources:
            for entry in pipeline.declared_entries(source, disc):
                self.assertGreaterEqual(entry, source["base"])
                self.assertLess(entry, source["base"] + len(source["body"]))

    def test_check_failure_and_failed_run_preserve_output(self):
        good = self.run_cli()
        self.assertEqual(good.returncode, 0, good.stderr)
        original = self.out.read_bytes()
        self.fixture.mutation("SLUS_010.02", 0x80044904, 0, EXE_BASE, EXE_OFFSET)
        result = self.run_cli()
        self.assertEqual(result.returncode, 1)
        self.assertIn("0x80044904", result.stderr)
        self.assertEqual(self.out.read_bytes(), original)

    def test_missing_extra_and_cutoff(self):
        for setup, needle in (
            ("missing", "missing overlay"),
            ("extra", "extra overlay"),
            ("cutoff", "cut-off file"),
        ):
            with self.subTest(setup=setup):
                with tempfile.TemporaryDirectory() as directory:
                    root = Path(directory)
                    fixture = OverlayFixture(root)
                    fixture.write()
                    if setup == "missing":
                        (root / "ZOVR/GAME.OVR").unlink()
                    elif setup == "extra":
                        (root / "ZOVR/EXTRA.OVR").write_bytes(b"x")
                    else:
                        (root / "ZOVR/MENU.OVR").write_bytes(b"x")
                    out = root / "out.json"
                    result = subprocess.run(
                        [PYTHON, str(SCRIPT), "--files", str(root), "--out", str(out)],
                        stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, check=False)
                    self.assertEqual(result.returncode, 1)
                    self.assertIn(needle, result.stderr)

    def test_wrong_slot_table_level_end_and_bad_entries(self):
        cases = (
            ("slot", "SLUS_010.02", 0x80015D8C, 0, EXE_BASE, EXE_OFFSET, "0x80015d8c"),
            ("patch_writer", "SLUS_010.02", 0x80017270, 0, EXE_BASE, EXE_OFFSET, "0x80017270"),
            ("patch_stock", "SLUS_010.02", 0x8005F108, 0, EXE_BASE, EXE_OFFSET, "0x8005f108"),
            ("level_end", "ZOVR/LEVEL05.OVR", 0, 0, SLOT1_BASE, 0, "ZOVR/LEVEL05.OVR"),
            ("bad_main", "ZOVR/MENU.OVR", 0x80077AB8, 0, SLOT0_BASE, 0, "main entry"),
            ("bad_table", "ZOVR/GAME.OVR", 0x800E7534, 0, SLOT0_BASE, 0,
             "ZOVR/LEVEL00.OVR"),
        )
        for name, file_name, address, word, base, offset, needle in cases:
            with self.subTest(name=name):
                with tempfile.TemporaryDirectory() as directory:
                    root = Path(directory)
                    fixture = OverlayFixture(root)
                    fixture.write()
                    fixture.root = root
                    if name == "level_end":
                        exe = bytearray((root / "SLUS_010.02").read_bytes())
                        code_address = 0x80014050
                        put_u32(exe, EXE_BASE, code_address + 12, 0x24420001, EXE_OFFSET)
                        (root / "SLUS_010.02").write_bytes(exe)
                    else:
                        body = bytearray((root / file_name).read_bytes())
                        put_u32(body, base, address, word, offset)
                        (root / file_name).write_bytes(body)
                    out = root / "out.json"
                    result = subprocess.run(
                        [PYTHON, str(SCRIPT), "--files", str(root), "--out", str(out)],
                        stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, check=False)
                    self.assertEqual(result.returncode, 1)
                    self.assertIn(needle, result.stderr)

    def test_exe_call_ambiguity_and_no_match(self):
        for mode in ("none", "two"):
            with self.subTest(mode=mode):
                with tempfile.TemporaryDirectory() as directory:
                    root = Path(directory)
                    fixture = OverlayFixture(root)
                    fixture.write()
                    exe = bytearray(fixture.files["SLUS_010.02"])
                    target = (SLOT0_BASE + 0x100)
                    if mode == "none":
                        target = SLOT0_BASE + 0x800
                    if mode == "two":
                        game = bytearray(fixture.files["ZOVR/GAME.OVR"])
                        menu = bytearray(fixture.files["ZOVR/MENU.OVR"])
                        put_u32(game, SLOT0_BASE, target, 0x27BDFFD0)
                        put_u32(menu, SLOT0_BASE, target, 0x27BDFFD0)
                        fixture.files["ZOVR/GAME.OVR"] = game
                        fixture.files["ZOVR/MENU.OVR"] = menu
                    put_u32(exe, EXE_BASE, 0x80010110,
                            0x0C000000 | ((target >> 2) & 0x03FFFFFF), EXE_OFFSET)
                    fixture.files["SLUS_010.02"] = exe
                    fixture.write()
                    out = root / "out.json"
                    result = subprocess.run(
                        [PYTHON, str(SCRIPT), "--files", str(root), "--out", str(out)],
                        stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, check=False)
                    self.assertEqual(result.returncode, 1)
                    self.assertIn("EXE call", result.stderr)


if __name__ == "__main__":
    unittest.main()
