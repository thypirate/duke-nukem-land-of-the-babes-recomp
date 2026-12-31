import json
import tomllib
import unittest
from pathlib import Path


PROJECT = Path(__file__).resolve().parents[1]


def read(path):
    return (PROJECT / path).read_text(encoding="utf-8")


class KitValues(unittest.TestCase):
    def test_names(self):
        env = dict(line.split("=", 1) for line in read("packaging/port.env").splitlines()
                   if line.strip() and not line.lstrip().startswith("#"))
        product, exe, stem = env["PRODUCT"], env["EXE_NAME"], env["GAME_STEM"]
        title = env["DISPLAY"] + " Recompiled"
        cue, serial = env["DISC_CUE"], env["DISC_SERIAL"]
        self.assertEqual(exe, title.replace(" ", "_"))
        self.assertEqual(cue, env["DISC_PROMPT"] + ".cue")

        for path in ("packaging/kit/BUILD_FROM_DISC.txt", "packaging/windows/HOW_TO_RUN.txt"):
            guide = read(path)
            for name in (title, product + ".exe", exe + ".exe", cue):
                self.assertIn(name, guide, path)
        self.assertIn(f'{env["GAME"]} disc (USA, {serial})', read("packaging/kit/BUILD_FROM_DISC.txt"))

        cmake = read("CMakeLists.txt")
        self.assertIn(f'psx_port_setup({env["ENV_PREFIX"]}_SETUP_HOST {product})', cmake)
        self.assertIn(f'WINDOW_TITLE "{title}"', cmake)
        self.assertIn(f'GEN_MARKER "generated/{stem}_dispatch.c"', cmake)
        self.assertIn(f'GEN_FULL_GLOB "generated/{stem}_full_*.c"', cmake)
        setup = read("codegen_setup.c")
        self.assertIn(f'.exe_basename = "{exe}"', setup)
        self.assertIn(f'.display_name = "{env["DISPLAY"]}"', setup)
        self.assertIn(f'.gen_marker_relpath = "generated/{stem}_dispatch.c"', setup)
        smoke = read("scripts/smoke_boot.py")
        for name in (exe, exe + ".exe", cue):
            self.assertIn(f'"{name}"', smoke)
        self.assertIn(f'vars.{env["ENV_PREFIX"]}_STABLE_RELEASES', read(".github/workflows/release.yml"))

        config = tomllib.loads(read("game.toml"))
        catalog = json.loads(read("catalog_identity.json"))
        for game in (config["game"], catalog["game"]):
            self.assertEqual((game["name"], game["id"]), (env["DISPLAY"], serial))
        self.assertEqual(config["runtime"]["window_title"], title)
        self.assertEqual(config["game"]["exe"], "disc/" + stem)
        self.assertEqual(config["game"]["disc"], "disc/" + cue)
        disc = config["prepare_disc"]
        rom = catalog["rom_identity"]
        self.assertEqual(disc["boot_exe"], stem)
        self.assertEqual(catalog["game"]["boot_exe"], stem)
        for source in (disc, rom):
            self.assertEqual(source["cue_name"], cue)
            self.assertEqual(source["bin_name"], env["DISC_PROMPT"] + ".bin")

        profile = json.loads(read("recomplauncher.json"))
        self.assertEqual(profile["name"], title)
        self.assertEqual(profile["repo"], "thypirate/" + env["REPO_NAME"])
        for step, script in (("prepare", "build_from_disc.sh"), ("start", "play.sh")):
            self.assertEqual(profile[step]["program"], [product + ".exe", script])
        game_input, = profile["inputs"]
        self.assertEqual(game_input["check"]["ids"], [serial])
        dump, = game_input["dumps"]
        for field, key in (("size", "known_sizes"), ("crc32", "known_crc32")):
            self.assertEqual([dump[field]], disc[key])
            self.assertEqual(dump[field], rom["data_track"][field])


if __name__ == "__main__":
    unittest.main()
