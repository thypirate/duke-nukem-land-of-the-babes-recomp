"""Make (or verify) start-of-play savestates for Duke Nukem: Land of the Babes.

Usage (from the repo root, Python 3.11+):
  python -I scripts/make_level_saves.py --exe <build copy>/<game>.exe
         [--exe <second build copy>/<game>.exe] [--only 1 14 arena-31 menu]
         [--verify-only] [--library analysis/levelsaves/library]
         [--out analysis/levelsaves/runs] [--port 5210] [--bios bios/SCPH1001.BIN]
         [--disc <cue>] [--list]

Use separate build copies for up to two muted, headless games with real pads ignored.
Rebuild saves after code or hook changes.

Library (12 savestate slots per save folder; the game's UI slot = file slot + 1):
  set1  00 main menu, cursor on NEW GAME; 01 training (level 0); 02-11 levels 1-10.
  set2  00-03 levels 11-14; 04-09 arenas 31, 30, 29, 28, 24, 23 with diagonal split;
        10 arena 31 vertical split; 11 arena 31 horizontal split.
  Each save sits in <library>/<set>/scph1001/state_*_slotNN.* with a *_info.json beside it holding
  the checked values and player positions.

Route: skip movies, confirm two Down moves on the main menu and return to NEW GAME.
Choose training, override the campaign level repeatedly while loading, or set up
DUKEMATCH and confirm both pads. Pause, resume and check the time-step ring.

Verified means a fresh game loaded the save, matched the expected values at 10 and
120 frames, showed progress in play and survived another 480 frames and two freeze checks.
Small height differences are normal. Inspect every picture. A CD timing fault once put
Duke in the wrong place despite passing these checks.
"""

import argparse
import json
import os
import shutil
import socket
import subprocess
import sys
import tempfile
import threading
import time
import traceback
from dataclasses import dataclass
from pathlib import Path

CODE0, CODE1 = 0x800703C8, 0x800703CA
LEVEL_WORD, PLAYERS_WORD = 0x8006E1A4, 0x800E7490
IN_PLAY_WORD, PAUSE_HALF = 0x80070070, 0x8006FF18
RING_HALF, SPLIT_BYTE = 0x80072986, 0x8010ADA8
CURSOR_WORD, ARENA_WORD = 0x801FFEDC, 0x80070060
POSITION_WORDS, PLAYER2_OFFSET = 0x800E9D04, 0x96C

START, RIGHT, DOWN, CROSS, NOTHING = 0xFFF7, 0xFFDF, 0xFFBF, 0xBFFF, 0xFFFF
ARENA_LEVELS = (31, 30, 29, 28, 24, 23)
ROOT = Path(__file__).resolve().parent.parent


@dataclass(frozen=True)
class Entry:
    name: str
    setname: str
    slot: int
    kind: str          # menu, level, arena
    level: int = -1
    players: int = 1
    split: int = 0     # arenas only: 3 diagonal, 2 horizontal, 1 vertical
    arena_index: int = 0


def _entries():
    out = [Entry("menu", "set1", 0, "menu", players=1)]
    out.append(Entry("0", "set1", 1, "level", 0, 1))
    for lvl in range(1, 11):
        out.append(Entry(str(lvl), "set1", lvl + 1, "level", lvl, 1))
    for lvl in range(11, 15):
        out.append(Entry(str(lvl), "set2", lvl - 11, "level", lvl, 1))
    for idx, lvl in enumerate(ARENA_LEVELS):
        out.append(Entry(f"arena-{lvl}", "set2", 4 + idx, "arena", lvl, 2, 3, idx))
    out.append(Entry("arena-31-vertical", "set2", 10, "arena", 31, 2, 1, 0))
    out.append(Entry("arena-31-horizontal", "set2", 11, "arena", 31, 2, 2, 0))
    return out


ENTRIES = _entries()
BY_NAME = {e.name: e for e in ENTRIES}


class Client:
    def __init__(self, port, mock=False):
        self.port, self.next_id = port, 1
        self.proc = None
        self.mock = mock

    def call(self, cmd, timeout=15, **args):
        req = {"cmd": cmd, "id": self.next_id, **args}
        self.next_id += 1
        with socket.create_connection(("127.0.0.1", self.port), timeout=timeout) as sock:
            sock.sendall((json.dumps(req) + "\n").encode())
            buf = b""
            while True:
                chunk = sock.recv(65536)
                buf += chunk
                whole = buf.strip()
                if whole.startswith(b"{"):
                    try:
                        return json.loads(whole.split(b"\n", 1)[0])
                    except json.JSONDecodeError:
                        pass
                if not chunk:
                    raise ConnectionError(f"no reply to {cmd}")

    def ok(self, cmd, **args):
        reply = self.call(cmd, **args)
        if not reply.get("ok", True) or reply.get("error"):
            raise RuntimeError(f"{cmd}: {reply}")
        return reply

    def retry(self, what, fn, seconds=20.0):
        end = time.monotonic() + seconds
        last = None
        while True:
            if self.proc is not None:
                rc = self.proc.poll()
                if rc is not None:
                    raise RuntimeError(f"runtime exited with code {rc} during {what}")
            try:
                return fn()
            except (OSError, ConnectionError, TimeoutError, ValueError) as exc:
                last = exc
                if time.monotonic() >= end:
                    raise RuntimeError(f"{what} failed for {seconds:.0f}s: {last}") from last
                time.sleep(0.05)

    def mem(self, addr, size):
        def read_once():
            reply = self.call("read_ram", addr=f"0x{addr:08X}", len=size)
            if reply.get("error") or not reply.get("ok", True):
                raise ValueError(f"read_ram: {reply}")
            data = reply.get("hex") or reply.get("data") or ""
            raw = bytes.fromhex(data[: size * 2])
            if len(raw) < size:
                raise ValueError(f"short read at 0x{addr:08X}: {len(raw)} < {size}")
            return raw
        return self.retry(f"read 0x{addr:08X}", read_once)

    def u(self, addr, size=4, signed=False):
        return int.from_bytes(self.mem(addr, size), "little", signed=signed)

    def frame(self):
        reply = self.retry("frame", lambda: self.call("frame", timeout=5))
        return reply.get("frame", 0)


def wait_for(pred, seconds, interval=0.005):
    end = time.monotonic() + seconds
    while True:
        value = pred()
        if value:
            return value
        if time.monotonic() >= end:
            raise TimeoutError(f"timed out after {seconds}s")
        if interval:
            time.sleep(interval)


def wait_frames(c, n):
    if n <= 0:
        return
    if getattr(c, "mock", False):
        reply = c.retry("mock_advance", lambda: c.call("mock_advance", frames=n))
        if reply.get("error") or not reply.get("ok", True):
            raise RuntimeError(f"mock_advance: {reply}")
        return
    target = c.frame() + n
    timeout = max(120.0, n / 5.0 + 60.0)
    wait_for(lambda: c.frame() >= target, timeout, 0.005)


class PortInUse(RuntimeError):
    pass


def check_port_free(port):
    with socket.socket() as test:
        if hasattr(socket, "SO_EXCLUSIVEADDRUSE"):
            test.setsockopt(socket.SOL_SOCKET, socket.SO_EXCLUSIVEADDRUSE, 1)
        try:
            test.bind(("127.0.0.1", port))
        except OSError as exc:
            raise PortInUse(f"port {port} on 127.0.0.1 is already in use: {exc}") from exc


def is_mock(exe):
    return exe == "mock" or str(exe).startswith("mock:")


class Game:
    """One muted, pad-blocked, headless runtime with its own save folder; closes only its own handle."""

    def __init__(self, exe, out, port, bios, disc, seed_saves=(), mock=False):
        self.exe, self.out, self.port, self.mock = Path(exe), Path(out), port, mock
        self.mock = mock or is_mock(str(exe))
        self.out.mkdir(parents=True, exist_ok=True)
        self.saves = self.out / "saves"
        (self.saves / "scph1001").mkdir(parents=True, exist_ok=True)
        for src in seed_saves:
            shutil.copyfile(src, self.saves / "scph1001" / Path(src).name)
        self.log = None
        self.proc = None
        self.closed = False
        if self.mock:
            self.client = Client(port, mock=True)
            self.client.retry("mock_attach", lambda: self.client.ok("mock_attach", memcard_dir=str(self.saves)),
                              30)
            wait_for(lambda: self.client.frame() >= 0, 30, 0.01)
            return
        env = {**os.environ, "PSX_DEBUG_SERVER": "1", "SDL_AUDIODRIVER": "dummy",
               "SDL_AUDIO_DRIVER": "dummy"}
        for key in ("JOYSTICK_ALLOW_BACKGROUND_EVENTS", "XINPUT_ENABLED", "JOYSTICK_RAWINPUT",
                    "JOYSTICK_HIDAPI", "JOYSTICK_WGI", "DIRECTINPUT_ENABLED", "JOYSTICK_DIRECTINPUT",
                    "JOYSTICK_GAMEINPUT"):
            env["SDL_" + key] = "0"
        # Some pads (a Steam Controller) get past those switches: ignore every device but one that does not exist.
        env["SDL_GAMECONTROLLER_IGNORE_DEVICES_EXCEPT"] = "0x0001/0x0001"
        check_port_free(port)
        self.args = [str(self.exe), "--headless", "--no-launcher", "--bios", str(bios),
                     "--disc", str(disc), "--debug-port", str(port), "--memcard-dir", str(self.saves)]
        self.log = (self.out / "runtime.log").open("w")
        try:
            self.proc = subprocess.Popen(self.args, cwd=self.exe.parent, env=env, stdout=self.log,
                                         stderr=subprocess.STDOUT,
                                         creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))
            self.client = Client(port)
            self.client.proc = self.proc

            def ready():
                try:
                    return self.client.frame() > 0
                except RuntimeError:
                    if self.proc.poll() is not None:
                        raise
                    return False

            wait_for(ready, 120, 0.1)
        except BaseException:
            # The caller cannot close a Game whose constructor failed.
            if self.proc is not None and self.proc.poll() is None:
                self.proc.kill()
                self.proc.wait(timeout=20)
            self.log.close()
            raise

    def alive(self):
        if self.mock:
            return not self.closed
        return self.proc is not None and self.proc.poll() is None

    def close(self):
        if self.closed:
            return None
        self.closed = True
        if self.mock:
            return 0
        if self.proc.poll() is None:
            # Our child is alive and still owns the port. "quit" lets it finish its compiler threads;
            # a kill can leave half-written files in the build copy's code cache.
            try:
                self.client.call("quit", timeout=8)
            except (OSError, ValueError):
                pass
            try:
                self.proc.wait(timeout=60)
            except subprocess.TimeoutExpired:
                self.proc.kill()
                self.proc.wait(timeout=20)
        if self.log:
            self.log.close()
        return self.proc.returncode


def state_request(c, op, slot):
    gen = c.retry("savestate_status", lambda: c.ok("savestate_status"))["generation"]
    ack = c.ok("savestate", op=op, slot=slot)

    def done():
        s = c.retry("savestate_status", lambda: c.ok("savestate_status"))
        return s if s.get("generation") != gen and not s.get("pending") else None
    status = wait_for(done, 60, 0.005)
    if (not status.get("last_ok") or status.get("last_slot") != slot
            or status.get("last_op") != op):
        raise RuntimeError(f"expected savestate {op} slot {slot} to succeed, found {status}")
    return {"ack": ack, "status": status}


def shot(c, out, stem):
    path = (out / f"{stem}.png").resolve()
    path.parent.mkdir(parents=True, exist_ok=True)
    path.unlink(missing_ok=True)
    reply = c.call("screenshot_file", path=path.as_posix(), timeout=30)
    if not reply.get("ok", False):
        raise RuntimeError(f"screenshot_file: {reply}")
    # The file is written after the reply, on the next presented frame.
    wait_for(lambda: path.is_file() and path.stat().st_size > 33, 10, 0.05)
    time.sleep(0.05)
    return path


def read_half(c, addr):
    return c.u(addr, 2, signed=True)


def read_word(c, addr, signed=True):
    return c.u(addr, 4, signed=signed)


def read_byte(c, addr):
    return c.u(addr, 1)


def read_cursor(c):
    return read_word(c, CURSOR_WORD, signed=False)


def read_arena(c):
    return read_word(c, ARENA_WORD, signed=False)


def read_ring_index(c):
    return read_half(c, RING_HALF)


def send_input(c, pad, button):
    if pad == 2:
        c.ok("set_input", port=2, buttons=f"{button:04X}", connected=1)
    else:
        c.ok("set_input", buttons=f"{button:04X}")


def tap(c, button, pad=1, hold=6, after=0):
    send_input(c, pad, button)
    wait_frames(c, hold)
    send_input(c, pad, NOTHING)
    wait_frames(c, after)


def press_for(c, button, frames_total, pad=1):
    """Hold `button` for at least five frames and release; total frames from press is frames_total."""
    hold = 6
    tap(c, button, pad=pad, hold=hold, after=max(0, frames_total - hold))


def plug_pad2(c, log=None):
    c.ok("set_input", port=2, buttons=f"{NOTHING:04X}", connected=1)
    if log is not None:
        log["pad2_plugged"] = c.frame()


def read_positions(c, players):
    def triple(addr):
        data = c.mem(addr, 12)
        return [int.from_bytes(data[i * 4: i * 4 + 4], "little", signed=True) for i in range(3)]
    out = {"p1": triple(POSITION_WORDS)}
    if players >= 2:
        out["p2"] = triple(POSITION_WORDS + PLAYER2_OFFSET)
    return out


def expected_values(entry):
    if entry.kind == "menu":
        return {"code0": 0, "code1": -1, "cursor": 0}
    exp = {"code0": 1, "code1": entry.level, "level": entry.level, "players": entry.players,
           "in_play": 1, "pause_half": 0}
    if entry.kind == "arena":
        exp["split"] = entry.split
    return exp


def sample_values(c, entry):
    values = {"code0": read_half(c, CODE0), "code1": read_half(c, CODE1)}
    if entry.kind == "menu":
        # On the real game 1 to 5 % of single reads of this stack word are wrong while the cursor stands still.
        values["cursor"] = steady_cursor(c)
        return values
    values.update({
        "level": read_word(c, LEVEL_WORD),
        "players": read_word(c, PLAYERS_WORD, signed=False),
        "in_play": read_word(c, IN_PLAY_WORD, signed=False),
        "pause_half": read_half(c, PAUSE_HALF),
        "split": read_byte(c, SPLIT_BYTE),
        "update": read_ring_index(c),
    })
    return values


def validate_values(entry, values, when=""):
    exp = expected_values(entry)
    for key, want in exp.items():
        got = values.get(key)
        if got != want:
            prefix = f"{when}: " if when else ""
            raise RuntimeError(f"{prefix}expected {key} {want}, found {got}")
    return True


def wait_title_ready(c, log, seconds=240):
    """Reach the point where slot 0 is 0 and slot 1 is -1; Start only while a movie is playing."""
    deadline = time.monotonic() + seconds
    log.setdefault("start_frame", c.frame())
    last = None
    while True:
        if time.monotonic() > deadline:
            raise TimeoutError(f"startup timed out: expected slot0 0 and slot1 -1, found {last}")
        s0, s1 = read_half(c, CODE0), read_half(c, CODE1)
        last = (s0, s1)
        if s0 == 0 and s1 == -1:
            return
        if s0 == 2:
            tap(c, START, after=20)  # a movie is playing: Start skips it
        else:
            wait_frames(c, 15)


def steady_cursor(c):
    """The menu cursor, once it reads the same twice, 20 frames apart. None when it does not settle or is not 0 to 4."""
    for _ in range(4):
        first = read_cursor(c)
        wait_frames(c, 20)
        if read_cursor(c) == first:
            return first if first <= 4 else None
    return None


def menu_cursor_to(c, want):
    """Press Down until the steady cursor is `want`. Down goes from 4 back to 0."""
    found = steady_cursor(c)
    if found == want:
        return
    for _ in range(12):
        tap(c, DOWN, after=15)
        # A late Down can leave the old value steady for a whole sample.
        previous = found
        for _ in range(3):
            found = steady_cursor(c)
            if found != previous:
                break
        if found == want:
            return
    raise RuntimeError(f"expected menu cursor {want} after Down, found {found}")


def wait_main_menu(c, log):
    """Prove the main menu is open: two Downs in a row each move the steady cursor by one. Then go to 0.

    The cursor word is on the stack. Before the menu is open it holds other data, so any other value
    means "not open yet". Start is pressed again only after four Downs showed no menu.
    """
    wait_title_ready(c, log, 240)
    deadline = time.monotonic() + 240
    last = None
    for _ in range(12):
        if time.monotonic() > deadline:
            break
        press_for(c, START, 90, pad=1)
        last, steps = steady_cursor(c), 0
        for _ in range(4):
            tap(c, DOWN, after=15)
            now = steady_cursor(c)
            steps = steps + 1 if last is not None and now == (last + 1) % 5 else 0
            last = now
            if steps == 2:
                menu_cursor_to(c, 0)
                validate_values(BY_NAME["menu"], sample_values(c, BY_NAME["menu"]), "main menu")
                return
        if read_half(c, CODE0) == 1:
            raise RuntimeError("expected the main menu, found a level loading (slot0 1)")
    raise RuntimeError(f"expected two consecutive Down moves on the main menu, found {last}")


def write_level(c, level):
    c.ok("write_ram", addr=f"0x{LEVEL_WORD:08X}", val=f"{level & 0xFF:02X}")


def route_campaign(c, entry, log):
    level = entry.level
    # Cursor is verified at 0 (NEW GAME). Cross opens the COME GET SOME / DEATH WISH screen.
    tap(c, CROSS, after=45)
    # Cross confirms the first entry; if an input does nothing, the loop presses again later.
    tap(c, CROSS, after=0)
    last_nav_frame = c.frame()
    deadline = time.monotonic() + 180
    writes = 0
    while True:
        if time.monotonic() > deadline:
            s0, s1 = read_half(c, CODE0), read_half(c, CODE1)
            lvl = read_word(c, LEVEL_WORD)
            raise TimeoutError(f"level {level} did not load in 180s: expected slot0 1 and slot1 {level}, "
                               f"found slot0 {s0}, slot1 {s1}, level {lvl}")
        s0, s1 = read_half(c, CODE0), read_half(c, CODE1)
        if s0 == 1 and s1 >= 0:
            break
        if s0 == 0 and s1 == -1 and c.frame() - last_nav_frame >= 120:
            tap(c, CROSS, after=0)
            last_nav_frame = c.frame()
        write_level(c, level)
        writes += 1
        time.sleep(0.01)
        c.frame()
    log["level_writes"] = writes
    s0, s1, lvl = read_half(c, CODE0), read_half(c, CODE1), read_word(c, LEVEL_WORD)
    if s0 != 1 or s1 != level or lvl != level:
        raise RuntimeError(f"expected level {level} loaded (slot0 1, slot1 {level}, level {level}), "
                           f"found slot0 {s0}, slot1 {s1}, level {lvl}")


def route_training(c, entry, log):
    menu_cursor_to(c, 1)
    tap(c, CROSS, after=60)
    taps = 1
    last_tap = c.frame()
    deadline = time.monotonic() + 180
    while True:
        s0, s1 = read_half(c, CODE0), read_half(c, CODE1)
        if s0 == 1 and s1 == 0:
            break
        if s0 == 1 and s1 > 0:
            raise RuntimeError(f"expected training level 0, found level {s1}")
        if time.monotonic() > deadline:
            raise TimeoutError(f"training did not load in 180s: expected slot0 1 and slot1 0, "
                               f"found slot0 {s0}, slot1 {s1} after Cross x{taps}")
        if s0 == 0 and taps < 5 and c.frame() - last_tap >= 150:  # loading starts some time after Cross
            tap(c, CROSS, after=0)
            taps += 1
            last_tap = c.frame()
        wait_frames(c, 5)
    log["training_crosses"] = taps
    lvl = read_word(c, LEVEL_WORD)
    if lvl != 0:
        raise RuntimeError(f"expected training level 0, found level {lvl}")


def route_arena(c, entry):
    menu_cursor_to(c, 2)
    tap(c, CROSS, after=60)  # open DUKEMATCH settings
    arena = read_arena(c)
    if arena != 0:
        raise RuntimeError(f"expected arena number 0 when DUKEMATCH settings open, found {arena}")
    for want in range(1, entry.arena_index + 1):
        for _ in range(5):
            tap(c, RIGHT, after=15)
            arena = read_arena(c)
            if arena != want - 1:
                break
        if arena != want:
            raise RuntimeError(f"expected arena number {want} after Right, found {arena}")
    if entry.split != 3:
        for _ in range(3):  # SPLIT is three Down from LEVEL
            tap(c, DOWN, after=15)
        for _ in range(2 if entry.split == 1 else 1):
            tap(c, RIGHT, after=15)
    # Cross pad 1 opens character select; pad 1 confirms player 1; pad 2 confirms player 2;
    # pad 1 starts the match. Pad 2 is always driven with set_input and connected 1.
    tap(c, CROSS, pad=1, after=60)
    tap(c, CROSS, pad=1, after=60)
    tap(c, CROSS, pad=2, after=60)
    tap(c, CROSS, pad=1, after=0)
    deadline = time.monotonic() + 180
    last_nav = c.frame()
    retries = 0
    while True:
        s0, s1 = read_half(c, CODE0), read_half(c, CODE1)
        if s0 == 1 and s1 >= 0:
            break
        if time.monotonic() > deadline:
            raise TimeoutError(f"arena {entry.level} did not load in 180s: expected slot0 1 and slot1 "
                               f"{entry.level}, found slot0 {s0}, slot1 {s1}")
        if s0 == 0 and s1 == -1 and c.frame() - last_nav >= 150 and retries < 5:
            tap(c, CROSS, pad=1, after=0)
            last_nav = c.frame()
            retries += 1
            continue
        wait_frames(c, 5)
    if s1 != entry.level or read_word(c, LEVEL_WORD) != entry.level:
        raise RuntimeError(f"expected arena level {entry.level}, found slot1 {s1} and "
                           f"level {read_word(c, LEVEL_WORD)}")


def start_of_play(c, log):
    """Start on pad 1 until both pause values say paused; Cross on pad 1 resumes; update must move."""
    presses = 0
    deadline = time.monotonic() + 180
    w = h = None
    while presses < 60:
        if time.monotonic() > deadline:
            break
        press_for(c, START, 45, pad=1)
        presses += 1
        w, h = read_word(c, IN_PLAY_WORD, signed=False), read_half(c, PAUSE_HALF)
        if w == 0 and h == 12:
            break
    if (w, h) != (0, 12):
        raise RuntimeError(f"expected paused game (in_play 0, pause_half 12) after {presses} Start "
                           f"presses, found in_play {w}, pause_half {h}")
    log["pause_presses"] = presses
    log["paused_frame"] = c.frame()
    press_for(c, CROSS, 40, pad=1)
    w, h = read_word(c, IN_PLAY_WORD, signed=False), read_half(c, PAUSE_HALF)
    if (w, h) != (1, 0):
        raise RuntimeError(f"expected game in play after Cross (in_play 1, pause_half 0), "
                           f"found in_play {w}, pause_half {h}")
    before = read_ring_index(c)
    changed = False
    deadline = time.monotonic() + 20
    for _ in range(30):
        wait_frames(c, 1)
        if read_ring_index(c) != before:
            changed = True
            break
        if time.monotonic() > deadline:
            break
    if not changed:
        raise RuntimeError(f"expected ring index 0x{RING_HALF:08X} to change within 30 frames, "
                           f"found {before} unchanged")
    log["resumed_frame"] = c.frame()


def capture(c, entry, log, out):
    if entry.players == 2:
        plug_pad2(c, log)
    wait_main_menu(c, log)
    if entry.kind == "arena":
        route_arena(c, entry)
    elif entry.kind == "level":
        if entry.level == 0:
            route_training(c, entry, log)
        else:
            route_campaign(c, entry, log)
    if entry.kind != "menu":
        start_of_play(c, log)

    values = sample_values(c, entry)
    validate_values(entry, values)
    positions = read_positions(c, entry.players) if entry.kind != "menu" else None
    meta = {
        "entry": entry.name, "set": entry.setname, "file_slot": entry.slot, "ui_slot": entry.slot + 1,
        "kind": entry.kind, "level": entry.level, "players": entry.players,
        "split": entry.split if entry.kind == "arena" else None,
        "values": values, "positions": positions,
    }
    log["at_save"] = {"values": values, "positions": positions}
    log["save"] = state_request(c, "save", entry.slot)
    after = sample_values(c, entry)
    validate_values(entry, after, "after save")
    log["after_save"] = after
    log["capture_shot"] = str(shot(c, out, "capture"))
    wait_frames(c, 120)
    late_values = sample_values(c, entry)
    late_positions = read_positions(c, entry.players) if entry.kind != "menu" else None
    meta["after_120_frames"] = {"frame": c.frame(), "values": late_values, "positions": late_positions}
    log["after_120_frames"] = meta["after_120_frames"]
    return meta


def freeze_problem(first, second):
    """Two freeze_check replies, 60 frames apart. The other counters are running totals and mean nothing alone."""
    for reply in (first, second):
        if not reply.get("ok", False):
            return f"freeze_check failed: {reply}"
    if first.get("in_exception") and second.get("in_exception"):
        return "freeze_check reports a freeze: in_exception both times"
    return None


def verify(g, entry, meta, log, out):
    c = g.client
    reasons = []
    if entry.players == 2:
        plug_pad2(c, log)  # before the save is loaded
    wait_title_ready(c, log, 240)
    log["load"] = state_request(c, "load", entry.slot)
    wait_frames(c, 10)
    start = sample_values(c, entry)
    pos_start = read_positions(c, entry.players) if entry.kind != "menu" else None
    log["start"] = {"values": start, "positions": pos_start}
    # The 32-slot ring can return to its starting index over 110 frames.
    # Ten frames allow several updates but too few for a full turn.
    if entry.kind != "menu":
        wait_frames(c, 10)
        middle = read_ring_index(c)
        wait_frames(c, 100)
    else:
        wait_frames(c, 110)
    end = sample_values(c, entry)
    pos_end = read_positions(c, entry.players) if entry.kind != "menu" else None
    log["end"] = {"values": end, "positions": pos_end}
    for when, vals in (("after 10 frames", start), ("after 120 frames", end)):
        try:
            validate_values(entry, vals, when)
        except RuntimeError as exc:
            reasons.append(str(exc))
    if entry.kind != "menu":
        if end["update"] == middle == start["update"]:
            reasons.append(f"ring index did not change: stayed {start.get('update')} "
                           f"at frames 10, 20 and 120")
        ref_pos = (meta or {}).get("after_120_frames", {}).get("positions")
        log["positions_after_120"] = {"capture": ref_pos, "verify": pos_end}
    log["shot"] = str(shot(c, out, "verify"))
    wait_frames(c, 480)
    log["alive"] = g.alive()
    if not log["alive"]:
        reasons.append("process not alive after 480 more frames")
    checks = []
    for gap in (60, 0):
        try:
            checks.append(c.retry("freeze_check", lambda: c.call("freeze_check"), 20))
        except RuntimeError as exc:
            checks.append({"ok": False, "error": str(exc)})
        wait_frames(c, gap)
    log["freeze_check"] = checks
    problem = freeze_problem(*checks)
    if problem:
        reasons.append(problem)
    log["reasons"] = reasons
    log["verified"] = not reasons
    return (not reasons), "; ".join(reasons)


def save_files(folder, slot):
    """State and picture files for `slot` in a save folder (the runtime's own file stem)."""
    return sorted((Path(folder) / "scph1001").glob(f"state_*_slot{slot:02}.*"))


def meta_path_for(save_list):
    return save_list[0].parent / f"{save_list[0].stem}_info.json"


def load_meta(save_list):
    path = meta_path_for(save_list)
    if not path.is_file():
        return None
    try:
        return json.loads(path.read_text())
    except (OSError, ValueError):
        return None


def commit_capture(library, entry, made, meta, capture_shot, verify_shot=None):
    """Stage verified files together and roll back completed replacements on failure."""
    dest_dir = library / entry.setname / "scph1001"
    dest_dir.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=dest_dir) as folder:
        stage = Path(folder)
        files = [stage / src.name for src in made]
        for src, tmp in zip(made, files):
            shutil.copyfile(src, tmp)
        info = meta_path_for(files)
        info.write_text(json.dumps(meta, indent=1, default=str))
        replaced = []
        try:
            for tmp in [*files, info]:
                dst = dest_dir / tmp.name
                backup = stage / ("old-" + tmp.name)
                if dst.exists():
                    shutil.copyfile(dst, backup)
                os.replace(tmp, dst)
                replaced.append((dst, backup))
        except OSError:
            for dst, backup in reversed(replaced):
                if backup.exists():
                    os.replace(backup, dst)
                else:
                    dst.unlink()
            raise
    shots = library / "shots"
    shots.mkdir(parents=True, exist_ok=True)
    if capture_shot and Path(capture_shot).is_file():
        shutil.copyfile(capture_shot, shots / f"{entry.name}.png")
    if verify_shot and Path(verify_shot).is_file():
        shutil.copyfile(verify_shot, shots / f"{entry.name}-after-load.png")


def print_list():
    print("set   file slot  name                   place")
    for e in ENTRIES:
        if e.kind == "menu":
            place = "main menu, cursor on NEW GAME"
        elif e.kind == "level":
            place = "training" if e.level == 0 else f"level {e.level}"
        else:
            split = {3: "diagonal", 2: "horizontal", 1: "vertical"}[e.split]
            place = f"arena {e.level}, {split} split"
        print(f"{e.setname}  {e.slot:02d}         {e.name:<22} {place}")


def process_entry(entry, exe_arg, port, bios, disc, library, out_root, verify_only, active, lock,
                  stop_event):
    name = entry.name
    out = out_root / f"{name}-{time.strftime('%H%M%S')}"
    log = {"entry": name, "set": entry.setname, "file_slot": entry.slot, "ui_slot": entry.slot + 1,
           "kind": entry.kind, "exe": exe_arg, "port": port}
    g = None
    made = []
    meta = None
    capture_shot = None
    verify_shot = None
    result = "failed"
    reason = ""
    mock = is_mock(exe_arg)

    def open_game(sub, seeds=()):
        game = Game(exe_arg, out / sub, port, bios, disc, seed_saves=seeds, mock=mock)
        with lock:
            if stop_event.is_set():
                game.close()
                raise RuntimeError("interrupted")
            active.add(game)
        return game

    def close_game(game):
        with lock:
            active.discard(game)
        return game.close()

    try:
        if not verify_only:
            g = open_game("capture")
            log["pid"] = g.proc.pid if g.proc is not None else None
            capture_log = log["capture"] = {}
            meta = capture(g.client, entry, capture_log, out / "capture")
            log["capture_exit"] = close_game(g)
            g = None
            made = save_files(out / "capture" / "saves", entry.slot)
            if len(made) < 2 or not all(f.is_file() and f.stat().st_size for f in made):
                raise RuntimeError(f"save files missing or empty: {[str(f) for f in made]}")
            capture_shot = capture_log.get("capture_shot")
            print(f"{name}: made", flush=True)
        else:
            made = save_files(library / entry.setname, entry.slot)
            if len(made) < 2 or not all(f.is_file() and f.stat().st_size for f in made):
                raise RuntimeError(f"no library save for {name} (set {entry.setname} slot "
                                   f"{entry.slot:02d}) in {library / entry.setname / 'scph1001'}")
            meta = load_meta(made)
        if stop_event.is_set():
            raise RuntimeError("interrupted")
        g = open_game("verify", seeds=made)
        verify_log = log["verify"] = {}
        ok, verify_reason = verify(g, entry, meta, verify_log, out / "verify")
        log["verify_exit"] = close_game(g)
        g = None
        verify_shot = verify_log.get("shot")
        if not ok:
            reason = verify_reason or "verify failed"
        else:
            if not verify_only:
                commit_capture(library, entry, made, meta, capture_shot, verify_shot)
            elif verify_shot:
                shots = library / "shots"
                shots.mkdir(parents=True, exist_ok=True)
                shutil.copyfile(verify_shot, shots / f"{entry.name}-after-load.png")
            result = "verified"
            print(f"{name}: verified", flush=True)
    except Exception as exc:  # one failed entry must not stop the others
        reason = str(exc).strip().splitlines()[-1] if str(exc).strip() else exc.__class__.__name__
        log["error"] = traceback.format_exc()
        print(f"{name}: failed: {reason}", flush=True)
    finally:
        if g is not None:
            try:
                log["exit"] = close_game(g)
            except Exception as exc:
                log["close_error"] = str(exc)
        try:
            out.mkdir(parents=True, exist_ok=True)
            (out / "log.json").write_text(json.dumps(log, indent=1, default=str))
        except OSError:
            pass
    if result != "verified" and not reason:
        reason = "failed"
    return {"name": name, "status": result, "reason": reason, "out": str(out)}


def parse_only(values):
    if not values:
        return list(ENTRIES)
    picked = []
    seen = set()
    for value in values:
        entry = BY_NAME.get(value)
        if entry is None:
            raise ValueError(f"unknown --only entry {value!r}; use one of: "
                             + " ".join(e.name for e in ENTRIES))
        if entry.name not in seen:
            seen.add(entry.name)
            picked.append(entry)
    return picked


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--exe", action="append", default=[], help="game build copy exe; give twice for two at once")
    ap.add_argument("--only", nargs="*", default=[], help="entry names: menu, 0-14, arena-31 ... arena-23")
    ap.add_argument("--verify-only", action="store_true",
                    help="check existing saves and refresh shots/<name>-after-load.png in the library on success")
    ap.add_argument("--library", default=str(ROOT / "analysis" / "levelsaves" / "library"))
    ap.add_argument("--out", default=str(ROOT / "analysis" / "levelsaves" / "runs"))
    ap.add_argument("--port", type=int, default=5210)
    ap.add_argument("--bios", default=str(ROOT / "bios" / "SCPH1001.BIN"))
    ap.add_argument("--disc", default=str(ROOT / "disc" / "Duke Nukem - Land of the Babes (USA).cue"))
    ap.add_argument("--list", action="store_true", help="print the library table and start nothing")
    a = ap.parse_args(argv)
    if a.list:
        print_list()
        return 0
    if not a.exe:
        print("error: --exe is required unless --list is used", file=sys.stderr)
        return 2
    if len(a.exe) > 2:
        print("error: give --exe at most twice (never more than two processes)", file=sys.stderr)
        return 2
    if len(a.exe) == 2:
        def key(p):
            return os.path.normcase(str(Path(p).resolve())) if not is_mock(p) else str(p).lower()
        if key(a.exe[0]) == key(a.exe[1]):
            print(f"error: the same --exe was given twice ({a.exe[0]}); each process needs its own "
                  "build copy", file=sys.stderr)
            return 2
    try:
        selected = parse_only(a.only)
    except ValueError as exc:
        print(f"error: {exc}", file=sys.stderr)
        return 2
    library = Path(a.library).resolve()
    out_root = Path(a.out).resolve()
    tasks = []
    for idx, exe_arg in enumerate(a.exe):
        port = a.port + idx
        if is_mock(exe_arg):
            if exe_arg == "mock" and idx > 0:
                print("error: the same --exe was given twice; use mock:a and mock:b for two mocks",
                      file=sys.stderr)
                return 2
            exe_use, bios, disc = exe_arg, str(a.bios), str(a.disc)
        else:
            try:
                check_port_free(port)
            except PortInUse as exc:
                print(f"error: {exc}", file=sys.stderr)
                return 2
            exe_use = str(Path(exe_arg).resolve())
            bios = str(Path(a.bios).resolve())
            disc = str(Path(a.disc).resolve())
        tasks.append((exe_use, port, bios, disc))
    results = {}
    results_lock = threading.Lock()
    active = set()
    active_lock = threading.Lock()
    stop_event = threading.Event()
    queue = list(selected)
    queue_lock = threading.Lock()

    def worker(exe_use, port, bios, disc):
        while not stop_event.is_set():
            with queue_lock:
                if not queue:
                    return
                entry = queue.pop(0)
            res = process_entry(entry, exe_use, port, bios, disc, library, out_root, a.verify_only,
                                active, active_lock, stop_event)
            with results_lock:
                results[entry.name] = res

    threads = []
    for exe_use, port, bios, disc in tasks:
        t = threading.Thread(target=worker, args=(exe_use, port, bios, disc), daemon=False)
        threads.append(t)
    interrupted = False
    try:
        for t in threads:
            t.start()
        while any(t.is_alive() for t in threads):
            for t in threads:
                t.join(timeout=0.1)
    except KeyboardInterrupt:
        interrupted = True
        stop_event.set()
        with active_lock:
            games = list(active)
        for game in games:
            try:
                game.close()
            except Exception:
                pass
        for t in threads:
            if t.ident is not None:
                t.join()
    if interrupted:
        print("interrupted", file=sys.stderr)
        return 130
    failed = False
    for entry in selected:
        res = results.get(entry.name)
        if res and res["status"] == "verified":
            print(f"{entry.name}: verified", flush=True)
        else:
            reason = res["reason"] if res else "not run"
            print(f"{entry.name}: failed: {reason}", flush=True)
            failed = True
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
