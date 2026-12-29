"""Tests for scripts/make_level_saves.py using a made-up debug server on 127.0.0.1.

The model follows the real game: movies, title, main menu cursor, DUKEMATCH settings, character
screens, loading (the game writes level 1 itself), opening scene, play and pause. Run with:
  python -I tests/test_make_level_saves.py
"""

import contextlib
import importlib.util
import io
import json
import socket
import sys
import tempfile
import threading
import unittest
from unittest.mock import patch
from pathlib import Path

sys.dont_write_bytecode = True
ROOT = Path(__file__).resolve().parent.parent
SPEC = importlib.util.spec_from_file_location("make_level_saves", ROOT / "scripts" / "make_level_saves.py")
mls = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(mls)

# Addresses in the game (kept literal here, independent of the script).
CODE0, CODE1 = 0x800703C8, 0x800703CA
LEVEL, PLAYERS, IN_PLAY, PAUSE_HALF = 0x8006E1A4, 0x800E7490, 0x80070070, 0x8006FF18
UPDATE, SPLIT = 0x80072986, 0x8010ADA8
CURSOR, ARENA, POS = 0x801FFEDC, 0x80070060, 0x800E9D04
P2_OFFSET = 0x96C
BASE = 0x80000000
LOAD_TICKS = 14
ARENA_LEVELS = (31, 30, 29, 28, 24, 23)

# Active-low button words.
START, UP, RIGHT, DOWN, CROSS = 0xFFF7, 0xFFEF, 0xFFDF, 0xFFBF, 0xBFFF
NOTHING = 0xFFFF
BIT_START, BIT_UP, BIT_RIGHT, BIT_DOWN = 1 << 3, 1 << 4, 1 << 5, 1 << 6
BIT_CROSS = 1 << 14


class Model:
    def __init__(self, server, epoch):
        self.server, self.epoch = server, epoch
        self.ram = bytearray(2 * 1024 * 1024)
        self.frame = 0
        self.phase = "movie"
        self.code0, self.code1 = 2, -1
        self.movie_frames = 60
        self.cursor = 0
        self.arena_index = 0
        self.menu_ticks = 0
        self.pending_down = 0
        self.settings_cursor = 0
        self.split_setting = 3
        self.split_right = 0
        self.players = 1
        self.in_play = 0
        self.pause_half = 0
        self.update = 0
        self.split_byte = 0
        self.paused = False
        self.paused_by_pad = 0
        self.update_frozen = False
        self.load_kind = None
        self.load_tick = 0
        self.target_level = 0
        self.scenes_left = 0
        self.play_ticks = 0
        self.p1 = [100, 200, 300]
        self.p2 = [500, 600, 700]
        self.p1_confirmed = False
        self.p2_confirmed = False
        self.pad1_buttons = NOTHING
        self.pad2_buttons = NOTHING
        self.prev1 = 0
        self.prev2 = 0
        self.pad2_connected = False
        self.press1_frames = 0
        self.press2_frames = 0
        self.level_word = 1
        self.sync()
        self._put(LEVEL, self.level_word, 4)

    # memory helpers
    def _put(self, addr, value, size):
        off = addr - BASE
        mask = (1 << (8 * size)) - 1
        self.ram[off:off + size] = (int(value) & mask).to_bytes(size, "little")

    def _get(self, addr, size, signed=False):
        off = addr - BASE
        return int.from_bytes(self.ram[off:off + size], "little", signed=signed)

    def sync(self):
        self._put(CODE0, self.code0, 2)
        self._put(CODE1, self.code1, 2)
        self._put(PLAYERS, self.players, 4)
        self._put(IN_PLAY, self.in_play, 4)
        self._put(PAUSE_HALF, self.pause_half, 2)
        self._put(UPDATE, self.update, 2)
        self._put(SPLIT, self.split_byte, 1)
        # The cursor word is on the stack: before the menu opens it holds other, changing data.
        in_menu = self.phase not in ("movie", "title", "menu_opening")
        self._put(CURSOR, self.cursor if in_menu else (2624, 0)[self.frame // 40 % 2], 4)
        self._put(ARENA, self.arena_index, 4)
        for i, v in enumerate(self.p1):
            self._put(POS + i * 4, v, 4)
        for i, v in enumerate(self.p2):
            self._put(POS + P2_OFFSET + i * 4, v, 4)

    SNAP = ("phase", "menu_ticks", "code0", "code1", "movie_frames", "cursor", "arena_index", "settings_cursor",
            "split_setting", "split_right", "players", "in_play", "pause_half", "update",
            "split_byte", "paused", "paused_by_pad", "update_frozen", "load_kind", "load_tick",
            "target_level", "scenes_left", "play_ticks", "p1", "p2", "p1_confirmed",
            "p2_confirmed")

    def snapshot(self):
        snap = {k: getattr(self, k) for k in self.SNAP}
        snap["level_word"] = self._get(LEVEL, 4, signed=True)
        return snap

    def restore(self, snap):
        for k in self.SNAP:
            setattr(self, k, snap[k])
        self.ram = bytearray(2 * 1024 * 1024)
        self.level_word = snap.get("level_word", 1)
        self.sync()
        self._put(LEVEL, self.level_word, 4)
        self.frame = 0

    # input and simulation
    def _edges(self, pad):
        if pad == 1:
            pressed = (~self.pad1_buttons) & 0xFFFF
            new = pressed & ~self.prev1
            self.prev1 = pressed
            return new
        if not self.pad2_connected:
            self.prev2 = 0
            return 0
        pressed = (~self.pad2_buttons) & 0xFFFF
        new = pressed & ~self.prev2
        self.prev2 = pressed
        return new

    def pad2_lost(self, reason):
        if self.load_kind == "arena" and self.phase in ("play", "opening_scene"):
            self.phase = "no_controller"
            self.in_play = 0
            self.pause_half = 0
            self.paused = False
            self.scenes_left = 0

    def tick(self):
        self.frame += 1
        new1, new2 = self._edges(1), self._edges(2)
        for pad, new in ((1, new1), (2, new2)):
            bits = new
            while bits:
                bit = bits & -bits
                bits -= bit
                self._button(pad, bit)
        if self.press1_frames > 0:
            self.press1_frames -= 1
            if self.press1_frames == 0:
                self.pad1_buttons = NOTHING
        if self.press2_frames > 0:
            self.press2_frames -= 1
            if self.press2_frames == 0:
                self.pad2_buttons = NOTHING
                self.pad2_connected = False
                self.prev2 = 0
                self.pad2_lost("press time ended")
        if self.pending_down == self.frame:
            self.cursor = (self.cursor + 1) % 5
        if self.phase == "movie":
            self.movie_frames -= 1
            if self.movie_frames <= 0:
                self._enter_title()
        elif self.phase == "menu_opening":
            self.menu_ticks -= 1
            if self.menu_ticks <= 0:
                self.phase = "main_menu"
        elif self.phase == "training_delay":
            self.menu_ticks -= 1
            if not self.menu_ticks:
                self._start_loading("training")
        elif self.phase == "loading":
            self.load_tick += 1
            if self.load_kind == "campaign" and self.load_tick < LOAD_TICKS:
                self._put(LEVEL, 1, 4)  # the game writes the number 1 itself while loading
            if self.load_tick >= LOAD_TICKS:
                self._finish_loading()
        if self.phase == "play" and not self.paused:
            if not self.update_frozen:
                # Exactly 32 updates in any 110 frames, including frames 11 through 120.
                if self.frame * 32 // 110 != (self.frame - 1) * 32 // 110:
                    self.update = (self.update + 1) & 31
            self.play_ticks += 1
            if self.players == 2 and self.play_ticks == 8:
                self.split_byte = self.split_setting
            self.p1 = [100 + self.play_ticks, 200, 300]
            self.p2 = [500 + self.play_ticks, 600, 700]
        self.sync()

    def _enter_title(self):
        self.phase = "title"
        self.code0, self.code1 = 0, -1
        self.in_play, self.pause_half = 0, 0

    def _start_loading(self, kind, target=0):
        self.phase = "loading"
        self.load_kind = kind
        self.load_tick = 0
        self.target_level = target
        self.code0, self.code1 = 1, -1
        self.paused = False
        self.paused_by_pad = 0
        self.in_play, self.pause_half = 0, 0
        self.update = 0
        self.play_ticks = 0
        self.scenes_left = 0

    def _finish_loading(self):
        self.code0 = 1
        self.paused = False
        self.paused_by_pad = 0
        self.update = 0
        self.play_ticks = 0
        self.p1 = [100, 200, 300]
        self.p2 = [500, 600, 700]
        if self.load_kind == "campaign":
            self.code1 = self._get(LEVEL, 4, signed=True)
            self.players, self.split_byte = 1, 0
            self.in_play, self.pause_half = 1, 0
            self.phase, self.scenes_left = "opening_scene", 1
        elif self.load_kind == "training":
            self._put(LEVEL, 0, 4)
            self.code1 = 0
            self.players, self.split_byte = 1, 0
            self.in_play, self.pause_half = 1, 0
            self.phase = "play"
        elif self.load_kind == "arena":
            self._put(LEVEL, self.target_level, 4)
            self.code1 = self.target_level
            self.players, self.split_byte = 2, 0
            if self.pad2_connected:
                self.in_play, self.pause_half = 1, 0
                self.phase, self.scenes_left = "opening_scene", 1
            else:
                self.in_play, self.pause_half = 0, 0
                self.phase, self.scenes_left = "no_controller", 0

    def _button(self, pad, bit):
        srv = self.server
        word = (0xFFFF ^ bit) & 0xFFFF
        ev = {"epoch": self.epoch, "frame": self.frame, "phase": self.phase, "pad": pad,
              "button": word, "main_cursor": self.cursor, "settings_cursor": self.settings_cursor,
              "paused": self.paused, "dropped": False}
        key = (pad, word)
        if key in srv.drop_all:
            ev["dropped"] = True
            srv.events.append(ev)
            return
        if key in srv.drop_first:
            srv.drop_first.discard(key)
            ev["dropped"] = True
            srv.events.append(ev)
            return
        srv.events.append(ev)
        ph = self.phase
        if ph == "movie":
            if pad == 1 and bit == BIT_START:
                self._enter_title()
        elif ph == "title":
            if pad == 1 and bit == BIT_START:
                self.phase, self.menu_ticks = "menu_opening", 130  # the menu opens slowly
                self.cursor = 0
                self.code0, self.code1 = 0, -1
        elif ph == "main_menu":
            if pad == 1 and bit == BIT_DOWN:
                if self.cursor == 4:
                    self.pending_down = self.frame + 50
                else:
                    self.cursor = (self.cursor + 1) % 5
            elif pad == 1 and bit == BIT_UP:
                self.cursor = (self.cursor - 1) % 5
            elif pad == 1 and bit in (BIT_CROSS, BIT_START):
                if bit == BIT_START:
                    srv.start_in_menu_events.append({"epoch": self.epoch, "frame": self.frame})
                if self.cursor == 0:
                    self.phase = "new_game_screen"
                elif self.cursor == 1:
                    self.phase = "training_prompt"
                elif self.cursor == 2:
                    self.phase = "settings"
                    self.settings_cursor = 0
                    self.arena_index = 0
                    self.split_setting = 3
                    self.split_right = 0
                else:
                    self.phase = "new_game_screen" if self.cursor == 3 else "options"
        elif ph == "new_game_screen":
            if pad == 1 and bit == BIT_CROSS:
                self._start_loading("campaign")
        elif ph == "training_prompt":
            if pad == 1 and bit == BIT_CROSS:
                self._put(LEVEL, 0, 4)
                self.phase = "training_delay"
                self.menu_ticks = 280
        elif ph == "settings":
            if pad == 1 and bit == BIT_DOWN:
                self.settings_cursor = min(4, self.settings_cursor + 1)
            elif pad == 1 and bit == BIT_UP:
                self.settings_cursor = max(0, self.settings_cursor - 1)
            elif pad == 1 and bit == BIT_RIGHT:
                if self.settings_cursor == 0:
                    self.arena_index = min(5, self.arena_index + 1)
                elif self.settings_cursor == 3:
                    self.split_right += 1
                    self.split_setting = 2 if self.split_right == 1 else 1
            elif pad == 1 and bit == BIT_CROSS:
                self.phase = "char_select"
                self.p1_confirmed = False
                self.p2_confirmed = False
        elif ph == "char_select":
            if pad == 1 and bit == BIT_CROSS:
                if not self.p1_confirmed:
                    self.p1_confirmed = True
                elif self.p2_confirmed:
                    self._start_loading("arena", ARENA_LEVELS[self.arena_index])
            elif pad == 2 and bit == BIT_CROSS and self.pad2_connected:
                if self.p1_confirmed and not self.p2_confirmed:
                    self.p2_confirmed = True
        elif ph == "opening_scene":
            if pad == 1 and bit == BIT_START:
                self.scenes_left -= 1
                if self.scenes_left <= 0:
                    self.phase = "play"
                    self.paused = False
                    self.paused_by_pad = 0
                    self.in_play, self.pause_half = 1, 0
        elif ph == "play":
            if not self.paused:
                if pad == 1 and bit == BIT_START:
                    self.paused = True
                    self.paused_by_pad = 1
                    self.in_play, self.pause_half = 0, 12
            else:
                if pad == 1 and bit == BIT_CROSS and self.paused_by_pad == 1:
                    self.paused = False
                    self.paused_by_pad = 0
                    self.in_play, self.pause_half = 1, 0


class FakeServer:
    def __init__(self):
        self.sock = socket.socket()
        self.sock.bind(("127.0.0.1", 0))
        self.sock.listen(128)
        self.sock.settimeout(0.03)
        self.port = self.sock.getsockname()[1]
        self.model = None
        self.memcard_dir = None
        self.epoch = 0
        self.generation = 0
        self.last_ok = False
        self.last_slot = -1
        self.last_op = ""
        self.events = []
        self.input_commands = []
        self.ram_writes = []
        self.save_attempts = []
        self.pad2_violations = []
        self.start_in_menu_events = []
        self.drop_first = set()
        self.drop_all = set()
        self.load_override = {}
        self.freeze_update = False
        self.fail_save = False
        self.refuse_save = False
        self.freeze_bad = False
        self.cursor_glitch = None  # 0 to 4: this one of every five cursor reads is wrong
        self.cursor_reads = 0
        self._stop = False
        self.thread = threading.Thread(target=self._serve, daemon=True)
        self.thread.start()

    def stop(self):
        self._stop = True
        try:
            self.sock.close()
        except OSError:
            pass
        self.thread.join(timeout=2)

    def _serve(self):
        while not self._stop:
            try:
                conn, _addr = self.sock.accept()
            except socket.timeout:
                continue
            except OSError:
                break
            try:
                conn.settimeout(5)
                buf = b""
                while b"\n" not in buf:
                    chunk = conn.recv(65536)
                    if not chunk:
                        break
                    buf += chunk
                if b"\n" in buf:
                    req = json.loads(buf.split(b"\n", 1)[0].decode())
                    resp = self._handle(req)
                    conn.sendall((json.dumps(resp) + "\n").encode())
            except (OSError, ValueError, KeyError):
                pass
            finally:
                try:
                    conn.close()
                except OSError:
                    pass

    def _handle(self, req):
        cmd, rid = req.get("cmd"), req.get("id")

        def ok(**kw):
            d = {"id": rid, "ok": True}
            d.update(kw)
            return d

        def err(msg):
            return {"id": rid, "ok": False, "error": msg}

        if cmd == "mock_attach":
            self.memcard_dir = Path(req["memcard_dir"])
            (self.memcard_dir / "scph1001").mkdir(parents=True, exist_ok=True)
            self.epoch += 1
            self.model = Model(self, self.epoch)
            return ok()
        if cmd == "quit":
            return ok()
        if self.model is None:
            return err("no game attached")
        m = self.model
        if cmd == "frame":
            m.tick()
            return ok(frame=m.frame)
        if cmd == "mock_advance":
            for _ in range(int(req.get("frames", 0))):
                m.tick()
            return ok(frame=m.frame)
        if cmd == "read_ram":
            addr = int(str(req["addr"]), 16)
            size = int(req.get("len", 1))
            off = addr - BASE
            if off < 0 or off + size > len(m.ram):
                return err("address out of range")
            if addr == CURSOR and self.cursor_glitch is not None:
                self.cursor_reads += 1
                if self.cursor_reads % 5 == self.cursor_glitch:
                    return ok(hex=(4).to_bytes(size, "little").hex())
            return ok(hex=bytes(m.ram[off:off + size]).hex())
        if cmd == "write_ram":
            addr = int(str(req["addr"]), 16)
            val = int(str(req["val"]), 16) & 0xFF
            off = addr - BASE
            if off < 0 or off >= len(m.ram):
                return err("address out of range")
            m.ram[off] = val
            self.ram_writes.append({"epoch": m.epoch, "frame": m.frame, "addr": addr, "val": val})
            return ok()
        if cmd == "set_input":
            buttons = int(str(req["buttons"]), 16)
            port = int(req.get("port", 1))
            has_conn = "connected" in req
            conn_val = int(req["connected"]) if has_conn else None
            self.input_commands.append({"epoch": m.epoch, "frame": m.frame, "cmd": "set_input",
                                        "port": port, "buttons": buttons, "connected": conn_val})
            if port == 2:
                if not has_conn or conn_val != 1:
                    self.pad2_violations.append(f"set_input port 2 connected={conn_val!r} at frame {m.frame}")
                    m.pad2_connected = False
                    m.pad2_buttons = NOTHING
                    m.prev2 = 0
                    m.pad2_lost("missing or zero connected")
                else:
                    m.pad2_connected = True
                    m.pad2_buttons = buttons
            else:
                m.pad1_buttons = buttons
            return ok()
        if cmd == "press":
            if "buttons" not in req:
                return err("missing buttons")
            buttons = int(req["buttons"])
            frames = int(req.get("frames", 2))
            port = int(req.get("port", 1))
            self.input_commands.append({"epoch": m.epoch, "frame": m.frame, "cmd": "press",
                                        "port": port, "buttons": buttons})
            if port == 2:
                self.pad2_violations.append(f"press port 2 at frame {m.frame}")
                m.pad2_connected = True
                m.pad2_buttons = buttons
                m.press2_frames = frames
            else:
                m.pad1_buttons = buttons
                m.press1_frames = frames
            return ok()
        if cmd == "clear_input":
            self.input_commands.append({"epoch": m.epoch, "frame": m.frame, "cmd": "clear_input",
                                        "port": req.get("port")})
            m.pad1_buttons = NOTHING
            if "port" not in req:
                m.pad2_buttons = NOTHING
            return ok()
        if cmd == "savestate_status":
            return ok(generation=self.generation, pending=False, last_ok=self.last_ok,
                      last_slot=self.last_slot, last_op=self.last_op)
        if cmd == "savestate":
            op = req.get("op")
            slot = int(req.get("slot", -1))
            if op not in ("save", "load") or not 0 <= slot <= 11:
                return err("bad savestate request")
            slot_dir = self.memcard_dir / "scph1001"
            slot_dir.mkdir(parents=True, exist_ok=True)
            stem = f"state_DUKE_slot{slot:02}"
            if op == "save":
                attempt = {"epoch": m.epoch, "frame": m.frame, "phase": m.phase,
                           "paused": m.paused, "slot": slot, "ok": None}
                self.save_attempts.append(attempt)
                if (m.pad1_buttons, m.pad2_buttons) != (NOTHING, NOTHING):
                    return err("button held at save")
                if self.refuse_save:
                    attempt["ok"] = False
                    return err("injected save refusal")
                if self.fail_save:
                    attempt["ok"] = False
                    self.generation += 1
                    self.last_ok, self.last_slot, self.last_op = False, slot, "save"
                    return ok(op="save", slot=slot)
                (slot_dir / f"{stem}.pst").write_text(json.dumps(m.snapshot()))
                (slot_dir / f"{stem}.png").write_bytes(b"\x89PNG\r\n\x1a\n" + b"0" * 80)
                attempt["ok"] = True
                self.generation += 1
                self.last_ok, self.last_slot, self.last_op = True, slot, "save"
                return ok(op="save", slot=slot)
            path = slot_dir / f"{stem}.pst"
            if not path.is_file():
                self.generation += 1
                self.last_ok, self.last_slot, self.last_op = False, slot, "load"
                return ok(op="load", slot=slot)
            snap = json.loads(path.read_text())
            old = m
            nm = Model(self, old.epoch)
            nm.restore(snap)
            nm.pad1_buttons = old.pad1_buttons
            nm.pad2_buttons = old.pad2_buttons
            nm.pad2_connected = old.pad2_connected
            nm.prev1 = (~old.pad1_buttons) & 0xFFFF
            nm.prev2 = ((~old.pad2_buttons) & 0xFFFF) if old.pad2_connected else 0
            ov = self.load_override
            if "level" in ov:
                nm.code1 = ov["level"]
                nm._put(LEVEL, ov["level"], 4)
            if "split" in ov:
                nm.split_byte = ov["split"]
            if "players" in ov:
                nm.players = ov["players"]
            if ov.get("freeze_update") or self.freeze_update:
                nm.update_frozen = True
            if nm.players == 2 and nm.phase in ("play", "opening_scene") and not nm.pad2_connected:
                nm.phase = "no_controller"
                nm.in_play, nm.pause_half, nm.paused = 0, 0, False
            nm.sync()
            self.model = nm
            self.generation += 1
            self.last_ok, self.last_slot, self.last_op = True, slot, "load"
            return ok(op="load", slot=slot)
        if cmd == "screenshot_file":
            path = Path(req["path"])
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(b"\x89PNG\r\n\x1a\n" + b"0" * 80)
            return ok()
        if cmd == "freeze_check":
            return ok(in_exception=1 if self.freeze_bad else 0, exception_reentry_blocks=11,
                      post_exception_cooldown=0, paused=0, frame_count=m.frame,
                      dispatch_count=m.frame, total_checks=m.frame)
        return err(f"unknown cmd {cmd}")


def save_files(library, setname, slot):
    folder = Path(library) / setname / "scph1001"
    return sorted(folder.glob(f"state_*_slot{slot:02}.*"))


def load_info(library, setname, slot):
    files = save_files(library, setname, slot)
    if not files:
        return None
    path = files[0].parent / f"{files[0].stem}_info.json"
    if not path.is_file():
        return None
    return json.loads(path.read_text())


class SaveTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.root = Path(self.tmp.name)
        self.library = self.root / "library"
        self.out = self.root / "runs"
        self.servers = []

    def tearDown(self):
        for srv in self.servers:
            srv.stop()
        self.tmp.cleanup()

    def server(self):
        srv = FakeServer()
        self.servers.append(srv)
        return srv

    def run_script(self, srv, names, verify_only=False):
        args = ["--exe", "mock", "--port", str(srv.port), "--library", str(self.library),
                "--out", str(self.out), "--bios", "bios/SCPH1001.BIN", "--disc", "disc/game.cue"]
        if verify_only:
            args.append("--verify-only")
        args += ["--only"] + list(names)
        out, err = io.StringIO(), io.StringIO()
        # Exercise each route over TCP. Repeated cases can use the same handler directly.
        def direct(client, cmd, timeout=15, **args):
            return srv._handle({"cmd": cmd, **args})

        transport = contextlib.nullcontext()
        if names not in (["menu"], ["0"], ["5"], ["arena-31-vertical"]) or verify_only:
            transport = patch.object(mls.Client, "call", direct)
        with transport, contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
            code = mls.main(args)
        return code, out.getvalue(), err.getvalue()

    def test_list_has_24_entries_and_starts_nothing(self):
        out = io.StringIO()
        with contextlib.redirect_stdout(out):
            code = mls.main(["--list"])
        self.assertEqual(code, 0)
        rows = [l for l in out.getvalue().splitlines() if l.startswith(("set1", "set2"))]
        self.assertEqual(len(rows), 24)
        for name in ("menu", "0", "1", "10", "11", "14", "arena-31", "arena-23",
                     "arena-31-vertical", "arena-31-horizontal"):
            self.assertIn(name, out.getvalue())

    def test_menu_found_from_title_and_start_never_pressed_in_menu(self):
        srv = self.server()
        code, out, err = self.run_script(srv, ["menu"])
        self.assertEqual(code, 0, out + err)
        self.assertIn("menu: verified", out)
        self.assertEqual(srv.start_in_menu_events, [])
        self.assertEqual(srv.pad2_violations, [])
        self.assertTrue(any(e["pad"] == 1 and e["button"] == START and e["phase"] in ("movie", "title")
                            for e in srv.events))
        info = load_info(self.library, "set1", 0)
        self.assertIsNotNone(info)
        self.assertEqual(info["values"]["cursor"], 0)
        self.assertEqual(info["values"]["code0"], 0)
        self.assertEqual(info["values"]["code1"], -1)

    def test_wrong_single_cursor_reads_do_not_fail_the_menu(self):
        for glitch in range(5):
            with self.subTest(glitch=glitch):
                srv = self.server()
                srv.cursor_glitch = glitch
                code, out, err = self.run_script(srv, ["menu"])
                self.assertEqual(code, 0, out + err)
                self.assertIn("menu: verified", out)

    def test_full_ring_turn_is_live(self):
        code, out, err = self.run_script(self.server(), ["2"])
        self.assertEqual(code, 0, out + err)
        log = json.loads(next(self.out.glob("2-*/log.json")).read_text())["verify"]
        self.assertEqual(log["start"]["values"]["update"], log["end"]["values"]["update"])

    def test_level5_written_repeatedly_over_game_level1(self):
        srv = self.server()
        code, out, err = self.run_script(srv, ["5"])
        self.assertEqual(code, 0, out + err)
        info = load_info(self.library, "set1", 6)
        self.assertIsNotNone(info)
        self.assertEqual(info["level"], 5)
        self.assertEqual(info["values"]["code1"], 5)
        self.assertEqual(info["values"]["level"], 5)
        writes = [w for w in srv.ram_writes if w["addr"] == LEVEL]
        self.assertGreaterEqual(len(writes), 2)

    def test_training_needs_no_memory_write(self):
        srv = self.server()
        code, out, err = self.run_script(srv, ["0"])
        self.assertEqual(code, 0, out + err)
        self.assertEqual(srv.ram_writes, [])
        info = load_info(self.library, "set1", 1)
        self.assertIsNotNone(info)
        self.assertEqual(info["level"], 0)
        self.assertEqual(info["values"]["code1"], 0)

    def test_six_arenas_right_presses_and_both_pads_confirm(self):
        for idx, level in enumerate(ARENA_LEVELS):
            name = f"arena-{level}"
            with self.subTest(name=name):
                srv = self.server()
                code, out, err = self.run_script(srv, [name])
                self.assertEqual(code, 0, out + err)
                self.assertEqual(srv.pad2_violations, [])
                for cmd in srv.input_commands:
                    if cmd["cmd"] in ("set_input", "press") and cmd.get("port") == 2:
                        self.assertEqual(cmd["cmd"], "set_input")
                        self.assertEqual(cmd.get("connected"), 1)
                rights = [e for e in srv.events if e["phase"] == "settings" and e["pad"] == 1
                          and e["button"] == RIGHT and e["settings_cursor"] == 0]
                self.assertEqual(len(rights), idx)
                self.assertTrue(any(e["phase"] == "settings" and e["pad"] == 1 and
                                    e["button"] == CROSS for e in srv.events))
                p2_confirms = [e for e in srv.events if e["phase"] == "char_select" and e["pad"] == 2
                               and e["button"] == CROSS]
                self.assertEqual(len(p2_confirms), 1)
                p1_events = [e for e in srv.events if e["phase"] == "char_select" and e["pad"] == 1
                             and e["button"] == CROSS]
                self.assertEqual(len(p1_events), 2)
                slot = 4 + idx
                info = load_info(self.library, "set2", slot)
                self.assertIsNotNone(info)
                self.assertEqual(info["level"], level)
                self.assertEqual(info["values"]["code1"], level)
                self.assertEqual(info["values"]["players"], 2)
                self.assertEqual(info["values"]["split"], 3)

    def test_vertical_and_horizontal_split(self):
        for name, slot, want_split, split_rights in (
                ("arena-31-vertical", 10, 1, 2), ("arena-31-horizontal", 11, 2, 1)):
            with self.subTest(name=name):
                srv = self.server()
                code, out, err = self.run_script(srv, [name])
                self.assertEqual(code, 0, out + err)
                info = load_info(self.library, "set2", slot)
                self.assertIsNotNone(info)
                self.assertEqual(info["values"]["split"], want_split)
                self.assertEqual(info["values"]["level"], 31)
                downs = [e for e in srv.events if e["phase"] == "settings" and e["pad"] == 1
                         and e["button"] == DOWN]
                self.assertEqual(len(downs), 3)
                split_right = [e for e in srv.events if e["phase"] == "settings" and e["pad"] == 1
                               and e["button"] == RIGHT and e["settings_cursor"] == 3]
                self.assertEqual(len(split_right), split_rights)
                level_right = [e for e in srv.events if e["phase"] == "settings" and e["pad"] == 1
                               and e["button"] == RIGHT and e["settings_cursor"] == 0]
                self.assertEqual(len(level_right), 0)

    def test_pad2_model_unplugs_after_press_or_missing_connected(self):
        srv = self.server()
        client = mls.Client(srv.port, mock=True)
        mem = self.root / "probe"
        client.ok("mock_attach", memcard_dir=str(mem))
        client.ok("frame")
        client.ok("set_input", port=2, buttons="FFFF", connected=1)
        self.assertTrue(srv.model.pad2_connected)
        client.ok("press", port=2, buttons=CROSS, frames=2)
        for _ in range(3):
            client.call("frame")
        self.assertFalse(srv.model.pad2_connected)
        self.assertTrue(srv.pad2_violations)
        srv2 = self.server()
        c2 = mls.Client(srv2.port, mock=True)
        c2.ok("mock_attach", memcard_dir=str(self.root / "probe2"))
        c2.ok("set_input", port=2, buttons="FFFF")
        self.assertFalse(srv2.model.pad2_connected)
        self.assertTrue(srv2.pad2_violations)

    def test_save_after_pause_and_resume_never_during_scene(self):
        srv = self.server()
        code, out, err = self.run_script(srv, ["3"])
        self.assertEqual(code, 0, out + err)
        attempts = [a for a in srv.save_attempts if a["ok"]]
        self.assertTrue(attempts)
        for a in attempts:
            self.assertEqual(a["phase"], "play")
            self.assertFalse(a["paused"])
        self.assertTrue(any(e["phase"] == "opening_scene" and e["pad"] == 1 and
                            e["button"] == START for e in srv.events))
        self.assertTrue(any(e["phase"] == "play" and e["pad"] == 1 and e["button"] == START
                            for e in srv.events))
        resumes = [e for e in srv.events if e["phase"] == "play" and e["pad"] == 1 and
                   e["button"] == CROSS and e["paused"]]
        self.assertTrue(resumes)
        capture_attempt = attempts[0]
        self.assertTrue(any(r["epoch"] == capture_attempt["epoch"] and r["frame"] < capture_attempt["frame"]
                            for r in resumes))

    def test_input_without_effect_first_time_is_repeated(self):
        srv = self.server()
        srv.drop_first.add((1, DOWN))
        code, out, err = self.run_script(srv, ["menu"])
        self.assertEqual(code, 0, out + err)
        downs = [e for e in srv.events if e["phase"] in ("menu_opening", "main_menu") and e["pad"] == 1 and
                 e["button"] == DOWN]
        self.assertGreaterEqual(len(downs), 2)
        self.assertTrue(downs[0]["dropped"])
        self.assertFalse(any(e["dropped"] for e in downs[1:]))

    def test_input_that_never_works_fails_with_clear_reason(self):
        srv = self.server()
        srv.drop_all.add((1, RIGHT))
        code, out, err = self.run_script(srv, ["arena-30"])
        self.assertNotEqual(code, 0)
        self.assertIn("arena-30: failed:", out)
        self.assertIn("expected arena number 1", out)
        self.assertIn("found 0", out)
        self.assertIsNone(load_info(self.library, "set2", 5))
        rights = [e for e in srv.events if e["phase"] == "settings" and e["pad"] == 1 and
                  e["button"] == RIGHT]
        self.assertEqual(len(rights), 5)

    def test_failed_save_command_leaves_old_save_unchanged(self):
        srv = self.server()
        folder = self.library / "set1" / "scph1001"
        folder.mkdir(parents=True, exist_ok=True)
        old_pst = folder / "state_DUKE_slot02.pst"
        old_png = folder / "state_DUKE_slot02.png"
        old_pst.write_bytes(b"OLD-STATE")
        old_png.write_bytes(b"OLD-PICTURE")
        srv.fail_save = True
        code, out, err = self.run_script(srv, ["1"])
        self.assertNotEqual(code, 0)
        self.assertIn("1: failed:", out)
        self.assertIn("savestate save slot 2", out)
        self.assertEqual(old_pst.read_bytes(), b"OLD-STATE")
        self.assertEqual(old_png.read_bytes(), b"OLD-PICTURE")
        self.assertEqual(sorted(p.name for p in folder.iterdir()),
                         ["state_DUKE_slot02.png", "state_DUKE_slot02.pst"])

    def test_verify_fails_for_wrong_level_split_players_and_frozen_update(self):
        srv = self.server()
        code, out, err = self.run_script(srv, ["5", "arena-31"])
        self.assertEqual(code, 0, out + err)
        level_files = save_files(self.library, "set1", 6)
        before = {f.name: f.read_bytes() for f in level_files}
        cases = (
            ("5", {"level": 4}, ("expected code1 5", "found 4")),
            ("arena-31", {"split": 2}, ("expected split 3", "found 2")),
            ("arena-31", {"players": 1}, ("expected players 2", "found 1")),
            ("5", {"freeze_update": True}, ("ring index did not change", "stayed")),
        )
        for name, override, needles in cases:
            with self.subTest(name=name, override=override):
                srv2 = self.server()
                srv2.load_override = dict(override)
                code, out, err = self.run_script(srv2, [name], verify_only=True)
                self.assertNotEqual(code, 0, out + err)
                self.assertIn(f"{name}: failed:", out)
                for needle in needles:
                    self.assertIn(needle, out)
        srv_ok = self.server()
        code, out, err = self.run_script(srv_ok, ["5"], verify_only=True)
        self.assertEqual(code, 0, out + err)
        self.assertIn("5: verified", out)
        srv_freeze = self.server()
        srv_freeze.freeze_bad = True
        code, out, err = self.run_script(srv_freeze, ["5"], verify_only=True)
        self.assertNotEqual(code, 0)
        self.assertIn("freeze_check reports a freeze", out)
        self.assertIn("in_exception both times", out)
        after = {f.name: f.read_bytes() for f in save_files(self.library, "set1", 6)}
        self.assertEqual(before, after)

    def test_failed_verification_preserves_library(self):
        srv = self.server()
        srv.freeze_update = True
        folder = self.library / "set1" / "scph1001"
        folder.mkdir(parents=True)
        old = folder / "state_DUKE_slot06.pst"
        old.write_bytes(b"old")
        code, out, err = self.run_script(srv, ["5"])
        self.assertEqual(code, 1, out + err)
        self.assertIn("ring index did not change", out)
        self.assertEqual(list(folder.iterdir()), [old])
        self.assertEqual(old.read_bytes(), b"old")

    def test_second_replace_failure_restores_slot(self):
        folder = self.library / "set1" / "scph1001"
        folder.mkdir(parents=True)
        made = [self.root / ("state_DUKE_slot02." + ext) for ext in ("png", "pst")]
        for src in made:
            src.write_bytes(b"new")
            (folder / src.name).write_bytes(b"old")
        replace = mls.os.replace

        def fail_second(src, dst):
            if dst.name == made[1].name:
                raise PermissionError("locked")
            replace(src, dst)

        with patch.object(mls.os, "replace", fail_second), self.assertRaises(PermissionError):
            mls.commit_capture(self.library, mls.BY_NAME["1"], made, {}, None)
        self.assertEqual({p.name: p.read_bytes() for p in folder.iterdir()}, {p.name: b"old" for p in made})

    def test_startup_timeout_reaps_child(self):
        with patch.object(mls, "check_port_free"), patch.object(mls.subprocess, "Popen") as launch, \
                patch.object(mls, "wait_for", side_effect=TimeoutError), self.assertRaises(TimeoutError):
            launch.return_value.poll.return_value = None
            mls.Game("stub", self.root, 0, "", "")
        launch.return_value.kill.assert_called_once()
        launch.return_value.wait.assert_called_once()

    def test_close_asks_the_game_to_quit_and_kills_only_when_it_hangs(self):
        for hangs in (False, True):
            with self.subTest(hangs=hangs), patch.object(mls, "check_port_free"), \
                    patch.object(mls.subprocess, "Popen") as launch, patch.object(mls, "wait_for"), \
                    patch.object(mls.Client, "call", return_value={"ok": True}) as call:
                child = launch.return_value
                child.poll.return_value = None
                child.wait.side_effect = [mls.subprocess.TimeoutExpired("game", 60), 0] if hangs else [0]
                mls.Game("stub", self.root, 0, "", "").close()
                call.assert_called_once_with("quit", timeout=8)
                child.terminate.assert_not_called()
                self.assertEqual(child.kill.called, hangs)

    def test_same_exe_twice_is_refused(self):
        args = ["--exe", "mock", "--exe", "mock", "--only", "menu", "--library", str(self.library),
                "--out", str(self.out)]
        out, err = io.StringIO(), io.StringIO()
        with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
            code = mls.main(args)
        self.assertNotEqual(code, 0)
        self.assertIn("same --exe", err.getvalue())
        self.assertIn("twice", err.getvalue())

    def test_port_in_use_gives_clear_message(self):
        busy = socket.socket()
        busy.bind(("127.0.0.1", 0))
        busy.listen(1)
        port = busy.getsockname()[1]
        try:
            args = ["--exe", str(self.root / "build" / "Game.exe"), "--port", str(port),
                    "--only", "menu", "--library", str(self.library), "--out", str(self.out)]
            out, err = io.StringIO(), io.StringIO()
            with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
                code = mls.main(args)
        finally:
            busy.close()
        self.assertNotEqual(code, 0)
        self.assertIn("already in use", err.getvalue())
        self.assertIn(str(port), err.getvalue())

    def test_failed_entry_does_not_stop_others(self):
        srv = self.server()
        srv.drop_all.add((1, RIGHT))
        code, out, err = self.run_script(srv, ["arena-30", "menu"])
        self.assertEqual(code, 1)
        self.assertIn("arena-30: failed:", out)
        self.assertIn("menu: verified", out)
        self.assertIsNotNone(load_info(self.library, "set1", 0))


if __name__ == "__main__":
    unittest.main(verbosity=2)
