#!/usr/bin/env python3
"""Build the overlay list from a folder containing SLUS_010.02 and ZOVR/.
Run python -I tools/make_overlay_list.py --files DIR --out FILE [--check].
Exit 1 indicates a validation or I/O failure, or a mismatch in check mode.
"""
import argparse
import hashlib
import json
import os
import struct
import sys
import tempfile
from pathlib import Path


EXE_NAME = "SLUS_010.02"
EXE_BASE = 0x80010000
EXE_OFFSET = 0x800
EXE_TEXT_SIZE = 0x67800
SLOT0_BASE = 0x800771F8
SLOT1_BASE = 0x800F4878

SLOT0_FILES = (
    ("ZOVR/GAME.OVR", SLOT0_BASE, 513660),
    ("ZOVR/MENU.OVR", SLOT0_BASE, 8892),
    ("ZOVR/MOVIE.OVR", SLOT0_BASE, 4376),
)
BASE_FILE = ("ZOVR/BASEOVR.OVR", SLOT1_BASE, 1616)

LEVEL_FILES = tuple(
    (f"ZOVR/LEVEL{number:02d}.OVR", SLOT1_BASE)
    for number in (0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 23, 24, 28, 29, 30, 31)
)

ENTRY_TABLES = (
    (0x800E7534, 32, ((0x800A62AC, 0x3C03800E), (0x800A62B4, 0x24637534),
                        (0x800A62C8, 0x0040F809), (0x800A7184, 0x3C03800E),
                        (0x800A718C, 0x24637534))),
    (0x800E75B4, 33, ((0x800B097C, 0x3C07800E), (0x800B0980, 0x24E775B4),
                        (0x800B099C, 0x0040F809), (0x800CA850, 0x3C02800E),
                        (0x800CA854, 0x245275B4))),
    (0x800E7638, 33, ((0x800CAD74, 0x3C03800E), (0x800CAD80, 0x24637638))),
)

JR_RA = 0x03E00008
GAME_DEFAULTS = {0x800A100C, 0x8009D578}
# Second word of the name table records: the main loop (0x80017150) calls the loaded file through it.
MAIN_ENTRIES = (
    (0x800703B4, "ZOVR/MENU.OVR", 0x80077AB8),
    (0x800703BC, "ZOVR/GAME.OVR", 0x800E7344),
)

# The start-up routine 0x80017254 sets the low bit of two words of this EXE function: add becomes addu.
# Without the patched image the function fails the runtime's text check and runs interpreted.
PATCHED_START = 0x8005F0E4
PATCHED_END = 0x8005F1A4  # Exclusive
PATCHED_DISPATCH = 0x8005F104
PATCHES = (
    (0x8005F104, 0x016C5820, 0x016C5821, 0x80017270),
    (0x8005F108, 0x016D1020, 0x016D1021, 0x80017284),
)
PATCH_WRITER = (
    (0x80017040, 0x0C005C95), (0x80017258, 0x3C038006), (0x8001725C, 0x2464F104),
    (0x80017260, 0x8C62F104), (0x80017264, 0x24840004), (0x8001726C, 0x34420001),
    (0x80017270, 0xAC62F104), (0x80017274, 0x8C820000), (0x8001727C, 0x34420001),
    (0x80017284, 0xAC820000),
)


class OverlayError(Exception):
    pass


def hex_u32(value):
    return f"0x{value:08x}"


def read_u32(data, offset):
    if offset < 0 or offset + 4 > len(data):
        raise OverlayError("evidence word is outside the source file")
    return struct.unpack_from("<I", data, offset)[0]


def exe_offset(address):
    return EXE_OFFSET + address - EXE_BASE


def is_negative_addiu(word):
    return (word >> 16) == 0x27BD and bool(word & 0x8000)


def is_function_start(data, base, address):
    if address < base or (address - base) % 4:
        return False
    offset = address - base
    if offset + 4 > len(data):
        return False
    if offset == 0:
        return False
    word = read_u32(data, offset)
    if is_negative_addiu(word):
        return True
    if offset >= 8 and read_u32(data, offset - 8) == JR_RA:
        return True
    if offset >= 12 and read_u32(data, offset - 12) == JR_RA:
        if read_u32(data, offset - 4) == 0:
            return True
    return False


def word_in(data, base, address, file_name, file_offset=0):
    offset = file_offset + address - base
    if offset < 0 or offset + 4 > len(data):
        raise OverlayError(f"{file_name} {hex_u32(address)}: evidence word is outside the file")
    return read_u32(data, offset)


def require_word(data, base, address, expected, file_name, file_offset=0):
    found = word_in(data, base, address, file_name, file_offset)
    if found != expected:
        raise OverlayError(
            f"{file_name} {hex_u32(address)}: expected {hex_u32(expected)}, found {hex_u32(found)}"
        )
    return found


def load_inputs(files_dir):
    root = Path(files_dir)
    exe_path = root / EXE_NAME
    if not exe_path.is_file():
        raise OverlayError(f"{EXE_NAME}: missing overlay input file")
    exe = exe_path.read_bytes()
    if len(exe) < EXE_OFFSET + EXE_TEXT_SIZE:
        raise OverlayError(f"{EXE_NAME}: cut-off file")

    if exe[:8] != b"PS-X EXE":
        raise OverlayError(f"{EXE_NAME}: invalid PS-X EXE signature")
    for offset, expected in ((0x18, EXE_BASE), (0x1C, EXE_TEXT_SIZE)):
        require_word(exe, 0, offset, expected, EXE_NAME)

    zovr = root / "ZOVR"
    overlays = {}
    if not zovr.is_dir():
        raise OverlayError("ZOVR: missing overlay directory")
    for path in zovr.iterdir():
        if path.is_file() and path.suffix.upper() == ".OVR":
            overlays[path.name.upper()] = path.read_bytes()

    expected_names = {name.rsplit("/", 1)[1] for name, _base, _size in SLOT0_FILES}
    expected_names.add(BASE_FILE[0].rsplit("/", 1)[1])
    expected_names.update(name.rsplit("/", 1)[1] for name, _base in LEVEL_FILES)
    found_names = set(overlays)
    if found_names != expected_names:
        missing = sorted(expected_names - found_names)
        extra = sorted(found_names - expected_names)
        if missing:
            raise OverlayError(f"{'ZOVR/' + missing[0]}: missing overlay")
        raise OverlayError(f"ZOVR/{extra[0]}: extra overlay")

    named = {f"ZOVR/{name}": body for name, body in overlays.items()}
    return exe, named


def validate_overlay_sizes(overlays):
    for name, _base, expected_size in SLOT0_FILES:
        body = overlays[name]
        if len(body) < 4:
            raise OverlayError(f"{name}: cut-off file")
        if len(body) != expected_size:
            raise OverlayError(
                f"{name} 0x0: expected size {expected_size}, found size {len(body)}"
            )
    name, _base, expected_size = BASE_FILE
    body = overlays[name]
    if len(body) < 4:
        raise OverlayError(f"{name}: cut-off file")
    if len(body) != expected_size:
        raise OverlayError(
            f"{name} 0x0: expected size {expected_size}, found size {len(body)}"
        )

    for name, _base in LEVEL_FILES:
        body = overlays[name]
        if len(body) < 556 or len(body) > 30560:
            raise OverlayError(f"{name}: cut-off file")


def validate_loader(exe, checks):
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
        # The main loop reads the entry from the name table record and calls it.
        (0x80017150, 0x8C420004),
        (0x80017158, 0x0040F809),
    ] + [(address, entry) for address, _name, entry in MAIN_ENTRIES]
    values = {}
    for address, expected in slot_words:
        require_word(exe, EXE_BASE, address, expected, EXE_NAME, EXE_OFFSET)
        values[hex_u32(address)] = hex_u32(expected)
    checks.append({
        "method": "words",
        "file": EXE_NAME,
        "file_offset": hex_u32(EXE_OFFSET),
        "base": hex_u32(EXE_BASE),
        "values": values,
    })

    table_address = 0x800703B0
    strings = ["MENU.OVR", "GAME.OVR", "MOVIE.OVR"]
    for index, expected in enumerate(strings):
        pointer_address = table_address + index * 8
        pointer = word_in(exe, EXE_BASE, pointer_address, EXE_NAME, EXE_OFFSET)
        start = EXE_OFFSET + pointer - EXE_BASE
        if start < 0 or start >= len(exe):
            raise OverlayError(f"{EXE_NAME} {hex_u32(pointer_address)}: filename pointer outside file")
        end = exe.find(b"\0", start)
        if end < start:
            raise OverlayError(
                f"{EXE_NAME} {hex_u32(pointer_address)}: filename has no terminator"
            )
        try:
            found = exe[start:end].decode("ascii")
        except UnicodeDecodeError:
            found = repr(exe[start:end])
        if found != expected:
            raise OverlayError(
                f"{EXE_NAME} {hex_u32(pointer_address)}: expected {expected}, found {found}"
            )

    return {
        "method": "pointer_strings",
        "file": EXE_NAME,
        "file_offset": hex_u32(EXE_OFFSET),
        "base": hex_u32(EXE_BASE),
        "table": hex_u32(table_address),
        "strings": strings,
        "stride": 8,
    }


def validate_jump_table(exe, overlays, checks):
    jump_table_address = 0x80013F4C
    jump_values = {}
    level_check_values = {}
    level_sizes = {}
    for index in range(16):
        table_address = jump_table_address + index * 4
        table_word = word_in(exe, EXE_BASE, table_address, EXE_NAME, EXE_OFFSET)
        jump_values[hex_u32(table_address)] = hex_u32(table_word)
        if index == 0:
            continue
        code_address = table_word
        level = index - 1
        if code_address < EXE_BASE or code_address >= EXE_BASE + EXE_TEXT_SIZE:
            raise OverlayError(
                f"{EXE_NAME} {hex_u32(table_address)}: level {level:02d} code address outside text"
            )
        code_words = [
            word_in(exe, EXE_BASE, code_address + i * 4, EXE_NAME, EXE_OFFSET)
            for i in range(4)
        ]
        if (code_words[0] >> 16) != 0x3C03:
            raise OverlayError(
                f"{EXE_NAME} {hex_u32(code_address)}: level {level:02d} expected lui v1"
            )
        if (code_words[1] >> 16) != 0x3C02:
            raise OverlayError(
                f"{EXE_NAME} {hex_u32(code_address + 4)}: level {level:02d} expected lui v0"
            )
        # The last case (level 14) has no j: it falls through to the shared store.
        if (code_words[2] >> 26) != 0x02:
            code_words.pop()
        low_address = code_address + 4 * (len(code_words) - 1)
        if (code_words[-1] >> 16) != 0x2442:
            raise OverlayError(
                f"{EXE_NAME} {hex_u32(low_address)}: level {level:02d} expected addiu v0,v0"
            )
        for i, word in enumerate(code_words):
            level_check_values[hex_u32(code_address + i * 4)] = hex_u32(word)

        # addiu adds a signed half, so a low half of 0x8000 or more counts down from the lui value.
        low = ((code_words[-1] & 0xFFFF) ^ 0x8000) - 0x8000
        end_address = ((code_words[1] & 0xFFFF) << 16) + low
        level_name = f"ZOVR/LEVEL{level:02d}.OVR"
        if level_name in overlays:
            size = len(overlays[level_name])
            level_sizes[level] = size
        else:
            size = len(overlays[BASE_FILE[0]])
            level_sizes[level] = size
        expected_end = SLOT1_BASE + size + (4 if level == 5 else 0)
        if end_address != expected_end:
            raise OverlayError(
                f"{level_name if level_name in overlays else BASE_FILE[0]} "
                f"{hex_u32(SLOT1_BASE)}: expected end {hex_u32(expected_end)}, "
                f"found {hex_u32(end_address)}"
            )

    jump_values.update(level_check_values)
    checks.append({
        "method": "words",
        "file": EXE_NAME,
        "file_offset": hex_u32(EXE_OFFSET),
        "base": hex_u32(EXE_BASE),
        "values": jump_values,
    })


def validate_game_words(overlays, checks):
    game = overlays["ZOVR/GAME.OVR"]
    values = {}
    for _, _, readers in ENTRY_TABLES:
        for address, expected in readers:
            require_word(game, SLOT0_BASE, address, expected, "ZOVR/GAME.OVR")
            values[hex_u32(address)] = hex_u32(expected)
    checks.append({
        "method": "words",
        "file": "ZOVR/GAME.OVR",
        "base": hex_u32(SLOT0_BASE),
        "values": values,
    })


def patched_image(exe, checks):
    values = {}
    for address, expected in PATCH_WRITER:
        require_word(exe, EXE_BASE, address, expected, EXE_NAME, EXE_OFFSET)
        values[hex_u32(address)] = hex_u32(expected)
    checks.append({
        "method": "words",
        "file": EXE_NAME,
        "file_offset": hex_u32(EXE_OFFSET),
        "base": hex_u32(EXE_BASE),
        "values": values,
    })
    for address, stock, _value, _store in PATCHES:
        require_word(exe, EXE_BASE, address, stock, EXE_NAME, EXE_OFFSET)
    body = exe[exe_offset(PATCHED_START):exe_offset(PATCHED_END)]
    if len(body) != PATCHED_END - PATCHED_START:
        raise OverlayError(f"{EXE_NAME}: truncated patched function")
    return {
        "method": "fixed_address_extents",
        "allow_missing": True,
        "extents": [{
            "file": EXE_NAME,
            "file_offset": hex_u32(EXE_OFFSET),
            "base": hex_u32(EXE_BASE),
            "address": hex_u32(PATCHED_START),
            "size": hex_u32(PATCHED_END - PATCHED_START),
            "sha256": hashlib.sha256(body).hexdigest(),
            "load_addr": hex_u32(PATCHED_START),
            "entries": [hex_u32(PATCHED_START)],
            "dispatch_entries": [hex_u32(PATCHED_DISPATCH)],
            "runtime_patches": [{
                "address": hex_u32(address),
                "stock": hex_u32(stock),
                "value": hex_u32(value),
                "reason": f"start-up routine 0x80017254 sets the low bit (store at {hex_u32(store)})",
            } for address, stock, value, store in PATCHES],
        }],
        "note": "EXE function as the game runs it, after its own start-up patch.",
    }


def level_file_for(index, overlays):
    # The extra table slot at index 32 can only hold a GAME default.
    if not 0 <= index < 32:
        return None
    name = f"ZOVR/LEVEL{index:02d}.OVR"
    return name if name in overlays else BASE_FILE[0]


def collect_table_entries(exe, overlays):
    entries = {name: set() for name, _base, _size in SLOT0_FILES}
    entries[BASE_FILE[0]] = set()
    entries.update({name: set() for name, _base in LEVEL_FILES})

    for _address, name, entry in MAIN_ENTRIES:
        if not is_function_start(overlays[name], SLOT0_BASE, entry):
            raise OverlayError(f"{name} {hex_u32(entry)}: main entry is not a function start")
        entries[name].add(entry)

    for table_address, count, _locations in ENTRY_TABLES:
        for index in range(count):
            value_address = table_address + index * 4
            value = word_in(overlays["ZOVR/GAME.OVR"], SLOT0_BASE, value_address, "ZOVR/GAME.OVR")
            if value in GAME_DEFAULTS:
                if not is_function_start(overlays["ZOVR/GAME.OVR"], SLOT0_BASE, value):
                    raise OverlayError(
                        f"ZOVR/GAME.OVR {hex_u32(value)}: table value is not a function start"
                    )
                entries["ZOVR/GAME.OVR"].add(value)
                continue

            level_file = level_file_for(index, overlays)
            if level_file is None:
                raise OverlayError(
                    f"ZOVR/GAME.OVR {hex_u32(value_address)}: unknown level index {index}"
                )
            level_body = overlays[level_file]
            if not is_function_start(level_body, SLOT1_BASE, value):
                found_word = 0
                if SLOT1_BASE <= value < SLOT1_BASE + len(level_body):
                    found_word = read_u32(level_body, value - SLOT1_BASE)
                raise OverlayError(
                    f"{level_file} {hex_u32(value)}: table value is not a function start "
                    f"(found 0x{found_word:08x})"
                )
            entries[level_file].add(value)
    return entries


def scan_exe_calls(exe, overlays):
    entries = {name: set() for name, _base, _size in SLOT0_FILES}
    start = EXE_OFFSET
    # Slot 0 starts in the zero-filled tail of the EXE.
    end = exe_offset(SLOT0_BASE)
    for offset in range(start, end - 3, 4):
        word = read_u32(exe, offset)
        opcode = word >> 26
        if opcode not in (2, 3):
            continue
        pc = EXE_BASE + offset - EXE_OFFSET
        target = (pc & 0xF0000000) | ((word & 0x03FFFFFF) << 2)
        if not (SLOT0_BASE <= target < SLOT1_BASE):
            continue

        fits = []
        for name, base, _size in SLOT0_FILES:
            body = overlays[name]
            if is_function_start(body, base, target):
                fits.append(name)
        if len(fits) != 1:
            names = ", ".join(sorted(fits)) if fits else "no file"
            raise OverlayError(
                f"{EXE_NAME} {hex_u32(pc)}: EXE call to {hex_u32(target)} fits {names}"
            )
        entries[fits[0]].add(target)
    return entries


def make_profile(files_dir):
    exe, overlays = load_inputs(files_dir)
    validate_overlay_sizes(overlays)

    checks = []
    pointer_check = validate_loader(exe, checks)
    checks.append(pointer_check)
    validate_jump_table(exe, overlays, checks)
    validate_game_words(overlays, checks)

    table_entries = collect_table_entries(exe, overlays)
    exe_entries = scan_exe_calls(exe, overlays)

    images = []
    def add_image(name, base, table_values, exe_values):
        entries = set(table_values) | set(exe_values)
        if name == "ZOVR/GAME.OVR":
            note = "Entries: name table, defaults of the three level tables, direct EXE calls."
        elif name == "ZOVR/MENU.OVR":
            note = "Entries: name table and direct EXE calls."
        elif name == "ZOVR/MOVIE.OVR":
            note = "Entries come from direct EXE calls."
        elif name == BASE_FILE[0]:
            note = "Entries come from the level fallback values in the three tables."
        elif name.startswith("ZOVR/LEVEL"):
            note = "Entries come from the level value in the three tables."
        else:
            note = "Entries come from verified tables."
        images.append({
            "method": "fixed_address_files",
            "files": [name],
            "load_addr": hex_u32(base),
            "allow_missing": True,
            "entries": [hex_u32(value) for value in sorted(entries)],
            "note": note,
        })

    for name, base, _size in SLOT0_FILES:
        add_image(name, base, table_entries.get(name, set()), exe_entries.get(name, set()))
    add_image(BASE_FILE[0], SLOT1_BASE, table_entries.get(BASE_FILE[0], set()), set())
    for name, base in LEVEL_FILES:
        add_image(name, base, table_entries.get(name, set()), set())
    images.append(patched_image(exe, checks))

    profile = {
        "schema": "psxrecomp AOT methods v1",
        "game_id": "SLUS-01002",
        "static_output": "generated/overlays_static.c",
        "disc_hashes": {
            "sha1": "f57c49eac288225fe3602e279bc1379f72f7eea6",
        },
        "cross_image_call_roots": True,
        "bios_resident": True,
        "checks": checks,
        "images": images,
        "expected_records": 27,
        "notes": "Generated from fixed-address overlays and verified loader, table, and function-start evidence.",
    }
    return profile, exe, overlays, table_entries, exe_entries


def profile_bytes(profile):
    return (json.dumps(profile, indent=2, ensure_ascii=False) + "\n").encode("utf-8")


def write_profile(profile, out_path, check=False):
    target = Path(out_path)
    data = profile_bytes(profile)
    if check:
        if not target.is_file():
            raise OverlayError(f"{target}: check output does not exist")
        if target.read_bytes() != data:
            raise OverlayError(f"{target}: output differs")
        return
    target.parent.mkdir(parents=True, exist_ok=True)
    fd, temp_name = tempfile.mkstemp(prefix=".overlays.", suffix=".tmp", dir=str(target.parent))
    try:
        with os.fdopen(fd, "wb") as handle:
            handle.write(data)
            handle.flush()
            os.fsync(handle.fileno())
        os.replace(temp_name, target)
    except Exception:
        try:
            os.unlink(temp_name)
        except FileNotFoundError:
            pass
        raise


def print_table(overlays, table_entries, exe_entries):
    rows = []
    for name, base, expected_size in SLOT0_FILES:
        size = len(overlays[name])
        rows.append((name, base, size, len(table_entries.get(name, set())),
                     len(exe_entries.get(name, set()))))
    rows.append((BASE_FILE[0], SLOT1_BASE, len(overlays[BASE_FILE[0]]),
                 len(table_entries.get(BASE_FILE[0], set())), 0))
    for name, base in LEVEL_FILES:
        rows.append((name, base, len(overlays[name]),
                     len(table_entries.get(name, set())), 0))

    print("file\tload address\tsize\ttable entries\tEXE calls")
    for name, base, size, table_count, exe_count in rows:
        print(f"{name}\t{hex_u32(base)}\t{size}\t{table_count}\t{exe_count}")
    print(
        f"totals\tfiles={len(rows)}\t"
        f"table_entries={sum(row[3] for row in rows)}\t"
        f"exe_calls={sum(row[4] for row in rows)}"
    )


def build_parser():
    parser = argparse.ArgumentParser(description="Build a verified PSXRecomp AOT overlay profile.")
    parser.add_argument("--files", required=True, help="Folder containing SLUS_010.02 and ZOVR/")
    parser.add_argument("--out", required=True, help="Output JSON path")
    parser.add_argument("--check", action="store_true", help="Compare output without writing")
    return parser


def main(argv=None):
    args = build_parser().parse_args(argv)
    try:
        profile, _exe, overlays, table_entries, exe_entries = make_profile(args.files)
        write_profile(profile, args.out, args.check)
        print_table(overlays, table_entries, exe_entries)
        return 0
    except OverlayError as error:
        print(error, file=sys.stderr)
        return 1
    except (OSError, ValueError, struct.error) as error:
        print(f"{error}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
