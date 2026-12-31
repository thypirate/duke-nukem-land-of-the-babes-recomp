#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cpu_state.h"
#include "mod_plugins.h"
#include "dnlb_near_clip.h"

static uint8_t g_ram[0x200000];
static int g_failures;
static int g_checks;
static int g_gate;
static int g_scale;
static int g_gate_calls;
static int g_margin;
static int g_apply_result;
static int g_near_clip;
static int g_manual_transport;
static int g_near_activate_calls;
static int g_near_reset_calls;
static int g_near_load_calls;
static int g_near_flip_calls;
static int g_fill_option_choice;
static int g_near_env_override;
static int g_reads;
static PSXModActivationCallback g_reset;
static uint64_t g_writes;
static PSXModWorldScenePredicate g_scene;
static PSXModRetainedScenePredicate g_held;
static PSXModActivationCallback g_activate;
static PSXModActivationCallback g_restore;
static PSXModCommandFn g_command;

struct Hook {
    uint32_t address;
    PSXModFunctionEntryCallback entry;
};
static struct Hook g_hooks[8];
static int g_hook_count;

#define CHECK(cond, name) do { \
    ++g_checks; \
    if (!(cond)) { ++g_failures; fprintf(stderr, "FAIL line %d: %s\n", __LINE__, name); } \
} while (0)

static uint32_t at(uint32_t address)
{
    return address & 0x1FFFFFu;
}

static uint32_t rr(uint32_t address)
{
    uint32_t value;
    memcpy(&value, g_ram + at(address), sizeof value);
    return value;
}

static uint16_t rh(uint32_t address)
{
    uint16_t value;
    memcpy(&value, g_ram + at(address), sizeof value);
    return value;
}

static void wr(uint32_t address, uint32_t value)
{
    memcpy(g_ram + at(address), &value, sizeof value);
}

static void wh(uint32_t address, uint16_t value)
{
    memcpy(g_ram + at(address), &value, sizeof value);
}

int psx_mod_register_session_reset_plugin(const char* id, PSXModActivationCallback callback)
{
    CHECK(strcmp(id, "dnlb.widescreen") == 0, "reset plugin id");
    g_reset = callback;
    return 1;
}

int psx_mod_register_activation_plugin(const char* id, PSXModActivationCallback callback)
{
    CHECK(strcmp(id, "dnlb.widescreen") == 0, "plugin id");
    g_activate = callback;
    return 1;
}

int psx_mod_register_savestate_plugin(const char* id, PSXModActivationCallback callback)
{
    CHECK(strcmp(id, "dnlb.widescreen") == 0, "plugin id");
    g_restore = callback;
    return 1;
}

int psx_mod_register_command(const char* name, PSXModCommandFn callback)
{
    if (strcmp(name, "dnlb_widescreen") == 0) {
        g_command = callback;
    }
    return 1;
}

int psx_mod_register_function_entry_plugin(const char* id, uint32_t address,
                                           PSXModFunctionEntryCallback callback)
{
    CHECK(strcmp(id, "dnlb.widescreen") == 0, "plugin id");
    g_hooks[g_hook_count].address = address;
    g_hooks[g_hook_count].entry = callback;
    ++g_hook_count;
    return 1;
}

int psx_mod_register_instruction_plugin(const char* id, uint32_t address, uint32_t word,
                                        PSXModFunctionEntryCallback callback)
{
    CHECK(address == 0x80013C7Cu && word == 0x8FBF0044u, "instruction hook and its word");
    return psx_mod_register_function_entry_plugin(id, address, callback);
}

uint16_t psx_mod_read_half(uint32_t address)
{
    ++g_reads;
    return rh(address);
}

uint32_t psx_mod_read_word(uint32_t address)
{
    ++g_reads;
    return rr(address);
}

void psx_mod_write_half(uint32_t address, uint16_t value)
{
    ++g_writes;
    wh(address, value);
}

void psx_mod_write_word(uint32_t address, uint32_t value)
{
    ++g_writes;
    wr(address, value);
}

int32_t psx_mod_widescreen_x_margin(void)
{
    ++g_reads;
    return g_margin;
}

uint32_t psx_mod_guest_cycle_scale(void)
{
    return g_scale;
}

void psx_mod_set_guest_cycle_scale_gate(int open)
{
    ++g_gate_calls;
    g_gate = open != 0;
    g_scale = g_gate ? 8 : 1;
}

int psx_mod_apply_widescreen_options(const char* aspect, const char* fill,
                                     const char* movie, PSXModWidescreenChoice* choice)
{
    CHECK(strcmp(aspect, "DNLB_WIDESCREEN") == 0, "aspect option name");
    CHECK(strcmp(fill, "DNLB_SIDE_FILL") == 0, "side-fill option name");
    CHECK(movie && strcmp(movie, "DNLB_MOVIE_FIT") == 0, "movie option name");
    CHECK(choice == NULL, "unused aspect output");
    return g_apply_result;
}

void psx_mod_set_near_clip(int enabled)
{
    g_near_clip = enabled != 0;
}

void pgxp_set_manual_transport(int enabled)
{
    g_manual_transport = enabled != 0;
}

int psx_mod_option_is(const char* option_id, const char* value)
{
    CHECK(strcmp(option_id, "fill_gaps") == 0, "fill gaps option id");
    CHECK(strcmp(value, "false") == 0, "fill gaps off value");
    return g_fill_option_choice;
}

int psx_mod_option_bool(int choice, const char* env_name)
{
    CHECK(strcmp(env_name, "DNLB_NEAR_CLIP") == 0, "near clip environment name");
    return g_near_env_override ? 0 : choice;
}

void dnlb_near_clip_activate(int on)
{
    ++g_near_activate_calls;
    g_near_clip = on != 0;
    g_manual_transport = on != 0;
}

void dnlb_near_clip_reset(void)
{
    ++g_near_reset_calls;
    g_near_clip = 0;
}

void dnlb_near_clip_after_load(void)
{
    ++g_near_load_calls;
}

void dnlb_near_clip_flip(void)
{
    ++g_near_flip_calls;
}

void psx_mod_set_retained_scene_predicate(PSXModRetainedScenePredicate predicate)
{
    g_held = predicate;
}

void psx_mod_set_world_scene_predicate(PSXModWorldScenePredicate predicate)
{
    g_scene = predicate;
}

static void call_hook_with(uint32_t address, uint32_t a0, uint32_t ra)
{
    CPUState cpu;
    memset(&cpu, 0, sizeof cpu);
    cpu.gpr[4] = a0;
    cpu.gpr[31] = ra;
    for (int i = 0; i < g_hook_count; ++i) {
        if (g_hooks[i].address == address) {
            g_hooks[i].entry(&cpu, address);
        }
    }
}

static void call_hook(uint32_t address)
{
    call_hook_with(address, 0u, 0u);
}

static void set_full_rectangle(void)
{
    wh(0x8010B558u, (uint16_t)(int16_t)-256);
    wh(0x8010B55Au, (uint16_t)(int16_t)-120);
    wh(0x8010B55Cu, (uint16_t)512);
    wh(0x8010B55Eu, (uint16_t)240);
}

static void reset_game(void)
{
    memset(g_ram, 0, sizeof g_ram);
    g_gate = 0;
    g_scale = 1;
    g_margin = 85;
    g_apply_result = 1;
    g_fill_option_choice = 0;
    g_near_env_override = 0;
    g_scene = NULL;
    g_held = NULL;
    g_writes = 0;
    g_gate_calls = 0;
    wr(0x800CAC94u, 0x27BDFFB8u);
    set_full_rectangle();
    wr(0x8010ADA8u, 0u);
    wr(0x80073DD4u, 100u);
    g_activate();
}

static void test_margins(void)
{
    reset_game();
    for (uint32_t i = 0; i < 32u; ++i) {
        g_ram[at(0x8010B538u) + i] = (uint8_t)(i + 1u);
        g_ram[at(0x8010B560u) + i] = (uint8_t)(i + 101u);
    }
    uint64_t before = g_writes;
    call_hook(0x8004BB28u);
    CHECK(rh(0x8010B558u) == (uint16_t)(int16_t)-341, "85 margin x");
    CHECK(rh(0x8010B55Cu) == 682u, "85 margin width");
    CHECK(rh(0x8010B55Au) == (uint16_t)(int16_t)-120, "y unchanged");
    CHECK(rh(0x8010B55Eu) == 240u, "height unchanged");
    CHECK(g_writes - before == 2u, "one x and width write");
    for (uint32_t i = 0; i < 32u; ++i) {
        CHECK(g_ram[at(0x8010B538u) + i] == (uint8_t)(i + 1u), "32 before unchanged");
        CHECK(g_ram[at(0x8010B560u) + i] == (uint8_t)(i + 101u), "32 after unchanged");
    }
    call_hook(0x800549E0u);
    CHECK(rh(0x8010B558u) == (uint16_t)(int16_t)-256, "after-world restores x");
    CHECK(rh(0x8010B55Cu) == 512u, "after-world restores width");
    CHECK(rh(0x8010B55Au) == (uint16_t)(int16_t)-120, "after-world leaves y");
    CHECK(rh(0x8010B55Eu) == 240u, "after-world leaves height");

    reset_game();
    g_margin = 192;
    call_hook(0x8004BB28u);
    CHECK(rh(0x8010B558u) == (uint16_t)(int16_t)-448, "192 margin x");
    CHECK(rh(0x8010B55Cu) == 896u, "192 margin width");
    call_hook(0x800549E0u);
}

static void test_margin_zero_and_splits(void)
{
    reset_game();
    g_margin = 0;
    uint64_t writes = g_writes;
    call_hook(0x8004BB28u);
    CHECK(g_writes == writes, "margin 0 no write");
    CHECK(g_gate == 0, "margin 0 no gate");
    CHECK(g_scene != NULL && g_scene() == 1, "zero margin keeps full view eligible");

    reset_game();
    for (uint32_t mode = 1u; mode <= 3u; ++mode) {
        set_full_rectangle();
        wr(0x8010ADA8u, mode);
        uint64_t writes2 = g_writes;
        call_hook(0x8004BB28u);
        CHECK(g_writes == writes2, "split mode no write");
        CHECK(g_scene() == 0, "split mode scene 0");
    }

    reset_game();
    for (uint32_t i = 0; i < 4u; ++i) {
        set_full_rectangle();
        if (i == 0u) wh(0x8010B558u, (uint16_t)(int16_t)-255);
        if (i == 1u) wh(0x8010B55Au, (uint16_t)(int16_t)-119);
        if (i == 2u) wh(0x8010B55Cu, (uint16_t)513);
        if (i == 3u) wh(0x8010B55Eu, (uint16_t)241);
        uint64_t writes3 = g_writes;
        call_hook(0x8004BB28u);
        CHECK(g_writes == writes3, "non-full rectangle no write");
        CHECK(g_scene() == 0, "non-full rectangle scene 0");
    }

    reset_game();
    call_hook(0x8004BB28u);
    CHECK(g_scene() == 1, "full view starts wide scene");
    wr(0x8010ADA8u, 1u);
    call_hook(0x8004BB28u);
    CHECK(g_scene() == 0, "split view clears scene at once");
}

static void test_scene_age(void)
{
    reset_game();
    wr(0x80073DD4u, 100u);
    call_hook(0x8004BB28u);
    CHECK(g_scene() == 1, "scene age 0");
    wr(0x80073DD4u, 112u);
    CHECK(g_scene() == 1, "scene age 12");
    wr(0x80073DD4u, 113u);
    CHECK(g_scene() == 0, "scene age 13");
    call_hook(0x80053BC4u);
    wr(0x80073DD4u, 100u);
    CHECK(!g_scene(), "expired scene cannot return after Flip and a counter reset");

    reset_game();
    wr(0x80073DD4u, 0xFFFFFFF0u);
    call_hook(0x8004BB28u);
    wr(0x80073DD4u, 0xFFFFFFFCu);
    CHECK(g_scene() == 1, "scene age 12 near the wrap");
    wr(0x80073DD4u, 0u);
    CHECK(g_scene() == 0, "counter lower than stamp age 16");

    reset_game();
    wr(0x80073DD4u, 0xFFFFFFFAu);
    call_hook(0x8004BB28u);
    wr(0x80073DD4u, 6u);
    CHECK(g_scene() == 1, "age 12 across the wrap");
    wr(0x80073DD4u, 7u);
    CHECK(g_scene() == 0, "age 13 across the wrap");

    reset_game();
    wr(0x80073DD4u, 100u);
    call_hook(0x8004BB28u);
    wr(0x80073DD4u, 99u);
    CHECK(g_scene() == 0, "counter one lower than the remembered value");

    reset_game();
    call_hook(0x8004BB28u);
    g_margin = 0;
    call_hook(0x80053BC4u);
    CHECK(!g_gate && rh(0x8010B55Cu) == 512u, "resize to zero still cleans up");
    g_margin = 192;
    call_hook(0x8004BB28u);
    CHECK(rh(0x8010B55Cu) == 896u, "next picture uses new margin");
    call_hook(0x800549E0u);
}

/* The last picture stays on screen while the disc is read. */
static void test_held_picture(void)
{
    reset_game();
    CHECK(g_held && g_held() == PSX_MOD_SCENE_UNTIL_FLIP, "nothing shown yet");
    wr(0x80073DD4u, 100u);
    call_hook(0x8004BB28u);
    wr(0x80073DD4u, 200u);
    CHECK(g_held() == PSX_MOD_SCENE_UNTIL_FLIP, "drawn, but not shown yet");
    wr(0x80073DD4u, 100u);
    call_hook(0x80053BC4u);
    CHECK(g_held() == PSX_MOD_SCENE_RELEASE, "a fresh picture needs no hold");
    wr(0x80073DD4u, 113u);
    CHECK(g_held() == PSX_MOD_SCENE_HOLD, "held after 13 fields");
    wr(0x80073DD4u, 5000u);
    CHECK(g_held() == PSX_MOD_SCENE_HOLD, "held as long as the disc needs");
    wr(0x800CAC94u, 0u);
    CHECK(g_held() == PSX_MOD_SCENE_HOLD, "held while the menu code is loaded");
    call_hook(0x80053BC4u);
    CHECK(g_held() == PSX_MOD_SCENE_UNTIL_FLIP, "a menu picture ends it");

    /* A scene starts with a Flip for which nothing was drawn. */
    reset_game();
    call_hook(0x8004BB28u);
    call_hook(0x80053BC4u);
    wr(0x80073DD4u, 200u);
    call_hook_with(0x80053BC4u, 1u, 0x800B08D8u);
    CHECK(g_held() == PSX_MOD_SCENE_HOLD, "held over the start of a scene");
    call_hook_with(0x80053BC4u, 1u, 0x800A6BF8u);
    CHECK(g_held() == PSX_MOD_SCENE_UNTIL_FLIP, "any other empty Flip ends it");
    call_hook_with(0x80053BC4u, 1u, 0x800B08D8u);
    CHECK(g_held() == PSX_MOD_SCENE_UNTIL_FLIP, "a scene start after a page holds nothing");
    call_hook(0x8004BB28u);
    call_hook_with(0x80053BC4u, 1u, 0x800B08D8u);
    wr(0x80073DD4u, 300u);
    CHECK(g_held() == PSX_MOD_SCENE_HOLD, "drawn before the start of a scene");

    /* The loading picture comes without a Flip. */
    reset_game();
    call_hook(0x8004BB28u);
    call_hook(0x80053BC4u);
    wr(0x80073DD4u, 200u);
    call_hook_with(0x8005C700u, 0u, 0x800520C0u);
    CHECK(g_held() == PSX_MOD_SCENE_HOLD, "shown by Flip: held");
    call_hook_with(0x8005C700u, 0u, 0x8005400Cu);
    CHECK(g_held() == PSX_MOD_SCENE_UNTIL_FLIP, "another picture ends it");

    /* A split view after a full one, and a full one that was never flipped. */
    reset_game();
    call_hook(0x8004BB28u);
    wr(0x8010ADA8u, 1u);
    call_hook(0x8004BB28u);
    call_hook(0x80053BC4u);
    CHECK(g_held() == PSX_MOD_SCENE_UNTIL_FLIP, "a split view is not held");

    reset_game();
    call_hook(0x8004BB28u);
    call_hook(0x80053BC4u);
    call_hook(0x8004BB28u);
    wr(0x80073DD4u, 200u);
    CHECK(g_held() == PSX_MOD_SCENE_HOLD, "before the load");
    g_restore();
    CHECK(g_held() == PSX_MOD_SCENE_UNTIL_FLIP, "a load forgets the shown picture");
    call_hook(0x80053BC4u);
    CHECK(g_held() == PSX_MOD_SCENE_UNTIL_FLIP, "a load forgets the drawn picture");
}

static void test_gate(void)
{
    reset_game();
    g_scale = 1;
    call_hook(0x8004BB28u);
    CHECK(g_gate == 1, "world opens gate");
    call_hook(0x800549E0u);
    CHECK(g_gate == 0, "after-world closes owned gate");

    reset_game();
    g_scale = 2;
    g_gate = 1;
    call_hook(0x8004BB28u);
    CHECK(g_gate == 1, "Smooth gate remains open");
    call_hook(0x800549E0u);
    CHECK(g_gate == 1, "after-world does not close Smooth gate");
}

/* 0x80013C08 waits for the GPU in the middle of the world draw, 0x80013C7C is behind the wait. */
static void test_gpu_wait(void)
{
    char reply[512];
    reset_game();
    g_command("clear", reply, (int)sizeof reply);
    call_hook(0x8004BB28u);
    for (int i = 0; i < 3; ++i) {
        call_hook(0x80013C08u);
        CHECK(g_gate == 0, "gate closed during the wait");
        call_hook(0x80013C7Cu);
        CHECK(g_gate == 1, "gate open after the wait");
    }
    call_hook(0x800549E0u);
    CHECK(g_gate == 0, "after-world closes the gate after a wait");
    g_command("", reply, (int)sizeof reply);
    CHECK(strstr(reply, "\"gate_pauses\":3") != NULL, "pauses counted");
    CHECK(strstr(reply, "\"gate_opened\":1,") != NULL, "opened once per picture");
    g_command("clear", reply, (int)sizeof reply);
    CHECK(strstr(reply, "\"gate_pauses\":0") != NULL, "pauses cleared");

    /* The game also waits outside the world draw. */
    const int calls = g_gate_calls;
    call_hook(0x80013C08u);
    call_hook(0x80013C7Cu);
    CHECK(g_gate == 0 && g_gate_calls == calls, "wait outside the world: gate untouched");

    /* Smooth Motion holds the gate. */
    reset_game();
    g_scale = 8;
    g_gate = 1;
    call_hook(0x8004BB28u);
    call_hook(0x80013C08u);
    CHECK(g_gate == 1 && g_gate_calls == 0, "wait leaves the Smooth gate open");
    call_hook(0x80013C7Cu);
    CHECK(g_gate == 1 && g_gate_calls == 0, "end of the wait leaves the Smooth gate alone");

    /* Somebody else opened it during our wait: it is not ours any more. */
    reset_game();
    call_hook(0x8004BB28u);
    call_hook(0x80013C08u);
    psx_mod_set_guest_cycle_scale_gate(1);
    call_hook(0x80013C7Cu);
    call_hook(0x800549E0u);
    CHECK(g_gate == 1, "gate opened by another plugin during the wait stays open");

    /* A clean-up, a load, a reset or a split view in the middle of the wait: the end must not open the gate. */
    for (int i = 0; i < 4; ++i) {
        reset_game();
        call_hook(0x8004BB28u);
        call_hook(0x80013C08u);
        if (i == 0) call_hook(0x80053BC4u);
        if (i == 1) g_restore();
        if (i == 2) g_reset();
        if (i == 3) {
            wr(0x8010ADA8u, 1u);
            call_hook(0x8004BB28u);
        }
        call_hook(0x80013C7Cu);
        CHECK(g_gate == 0, "wait cut off: the gate stays closed");
    }

    /* 4:3 */
    reset_game();
    g_apply_result = 0;
    g_activate();
    g_gate_calls = 0;
    call_hook(0x8004BB28u);
    call_hook(0x80013C08u);
    call_hook(0x80013C7Cu);
    CHECK(g_gate_calls == 0, "4:3: the wait never touches the gate");
}

static void test_cleanup(void)
{
    reset_game();
    call_hook(0x8004BB28u);
    call_hook(0x80053BC4u);
    CHECK(rh(0x8010B558u) == (uint16_t)(int16_t)-256, "flip restores x");
    CHECK(rh(0x8010B55Cu) == 512u, "flip restores width");

    reset_game();
    call_hook(0x8004BB28u);
    call_hook(0x800549E0u);
    uint64_t before = g_writes;
    call_hook(0x80053BC4u);
    CHECK(g_writes == before, "after-world then flip writes once");

    reset_game();
    call_hook(0x8004BB28u);
    call_hook(0x800549E0u);
    set_full_rectangle();
    call_hook(0x8004BB28u);
    CHECK(rh(0x8010B558u) == (uint16_t)(int16_t)-341 && rh(0x8010B55Cu) == 682u, "second picture widened");
    CHECK(g_gate == 1, "second picture has the gate open");
    call_hook(0x800549E0u);
    CHECK(rh(0x8010B558u) == (uint16_t)(int16_t)-256, "second picture restored");
    CHECK(rh(0x8010B55Cu) == 512u, "second picture restored width");
    CHECK(g_gate == 0, "second picture closes the gate");

    /* A wide picture without clean-up, then a split view: the split rectangle belongs to the game. */
    reset_game();
    call_hook(0x8004BB28u);
    wh(0x8010B558u, (uint16_t)(int16_t)-128);
    wh(0x8010B55Cu, 256u);
    wr(0x8010ADA8u, 1u);
    before = g_writes;
    call_hook(0x8004BB28u);
    CHECK(g_gate == 0, "split view after a lost clean-up: gate closed");
    call_hook(0x800549E0u);
    call_hook(0x80053BC4u);
    CHECK(g_writes == before, "split view after a lost clean-up: nothing written");

    /* Two wide pictures without clean-up between them: the gate stays ours. */
    reset_game();
    call_hook(0x8004BB28u);
    set_full_rectangle();
    call_hook(0x8004BB28u);
    call_hook(0x800549E0u);
    CHECK(g_gate == 0, "gate closed after two draws and one clean-up");
}

static void test_savestate(void)
{
    reset_game();
    call_hook(0x8004BB28u);
    CHECK(g_gate == 1, "gate open before load");
    g_restore();
    CHECK(g_gate == 0, "load closes gate");
    set_full_rectangle();
    call_hook(0x8004BB28u);
    CHECK(rh(0x8010B558u) == (uint16_t)(int16_t)-341, "next picture widens");
    call_hook(0x800549E0u);

    /* A save made between hook 1 and hook 2, loaded in another session: wide rectangle and open gate, no marks. */
    reset_game();
    wh(0x8010B558u, (uint16_t)(int16_t)-341);
    wh(0x8010B55Cu, 682u);
    g_gate = 1;
    g_scale = 8;
    g_restore();
    CHECK(g_gate == 0, "save from the middle of a draw: gate closed");
    call_hook(0x800549E0u);
    set_full_rectangle();
    call_hook(0x8004BB28u);
    CHECK(rh(0x8010B558u) == (uint16_t)(int16_t)-341 && rh(0x8010B55Cu) == 682u, "its next picture is widened once");
    call_hook(0x800549E0u);
    CHECK(rh(0x8010B558u) == (uint16_t)(int16_t)-256 && rh(0x8010B55Cu) == 512u, "its next picture is put back");
    CHECK(g_gate == 0, "its next picture closes the gate");

    /* A load in the middle of a draw must not write to the loaded RAM at the next hook. */
    reset_game();
    call_hook(0x8004BB28u);
    CHECK(g_scene() == 1, "scene before the load");
    g_restore();
    CHECK(g_scene() == 0, "load forgets the scene");
    uint64_t loaded = g_writes;
    call_hook(0x800549E0u);
    call_hook(0x80053BC4u);
    CHECK(g_writes == loaded, "after a load nothing is put back");

    reset_game();
    g_gate = 1;
    g_scale = 2;
    g_restore();
    CHECK(g_gate == 0, "savestate closes existing gate");
    CHECK(g_scene() == 0, "savestate forgets remembered scene");
}

static void test_menu_and_activation(void)
{
    reset_game();
    wr(0x800CAC94u, 0u);
    uint64_t before = g_writes;
    call_hook(0x8004BB28u);
    call_hook(0x800549E0u);
    call_hook(0x80053BC4u);
    CHECK(g_writes == before, "menu code writes nothing");
    CHECK(g_gate_calls == 0, "menu code gate unchanged");

    /* The menu code replaces the game code after hook 1: its data at the rectangle's address must stay. */
    const uint32_t cleanup[] = { 0x800549E0u, 0x80053BC4u };
    for (int i = 0; i < 2; ++i) {
        reset_game();
        call_hook(0x8004BB28u);
        wr(0x800CAC94u, 0x12345678u);
        wr(0x8010B558u, 0xA5A5A5A5u);
        wr(0x8010B55Cu, 0x5A5A5A5Au);
        before = g_writes;
        CHECK(!g_scene(), "menu overlay rejects a recent world");
        call_hook(cleanup[i]);
        CHECK(g_writes == before && rr(0x8010B558u) == 0xA5A5A5A5u, "menu code loaded during a picture: no write");
        CHECK(g_gate == 0, "menu code loaded during a picture: gate closed");
        wr(0x800CAC94u, 0x27BDFFB8u);
        call_hook(0x80053BC4u);
        CHECK(g_writes == before, "the lost picture is not put back later");
    }

    /* The option takes nothing away from Smooth Motion. */
    reset_game();
    g_gate = 1;
    g_scale = 8;
    g_apply_result = 0;
    g_activate();
    CHECK(g_gate == 1, "4:3 leaves the gate alone");

    reset_game();
    g_apply_result = 0;
    g_scene = NULL;
    g_held = NULL;
    g_held = NULL;
    g_held = NULL;
    g_held = NULL;
    g_held = NULL;
    g_activate();
    CHECK(g_scene == NULL && g_held == NULL, "4:3 registers no scene test");
    set_full_rectangle();
    call_hook(0x8004BB28u);
    call_hook(0x800549E0u);
    CHECK(g_writes == 0, "4:3 writes nothing");
    CHECK(g_gate_calls == 0, "4:3 never touches the gate");
}

static void test_near_clip_connection(void)
{
    reset_game();
    CHECK(g_near_clip == 1 && g_manual_transport == 1,
          "wide activation enables near clip and manual transport");
    g_near_flip_calls = 0;
    call_hook(0x8004BB28u);
    call_hook(0x800549E0u);
    CHECK(g_near_flip_calls == 0, "the world draw is not a Flip");
    call_hook(0x80053BC4u);
    CHECK(g_near_flip_calls == 1, "the near clip hears of every Flip");

    reset_game();
    g_fill_option_choice = 1;
    g_activate();
    CHECK(g_near_clip == 0, "fill_gaps false disables near clip");

    reset_game();
    g_near_env_override = 1;
    g_activate();
    CHECK(g_near_clip == 0, "DNLB_NEAR_CLIP=0 disables near clip");

    reset_game();
    g_apply_result = 0;
    g_activate();
    CHECK(g_near_clip == 0 && g_manual_transport == 0,
          "4:3 activation disables near clip");

    g_restore();
    CHECK(g_near_load_calls >= 1, "savestate load calls near clip forget");
    g_reset();
    CHECK(g_near_reset_calls >= 1 && g_near_clip == 0,
          "session reset calls near clip reset");
}

static void test_debug(void)
{
    reset_game();
    call_hook(0x8004BB28u);
    char reply[512];
    memset(reply, 'X', sizeof reply);
    const int reads = g_reads;
    CHECK(g_command(NULL, reply, (int)sizeof reply) >= 0, "debug reply complete");
    CHECK(strstr(reply, "\"margin\":85") != NULL, "JSON margin");
    CHECK(strstr(reply, "\"scene\":1") != NULL, "JSON scene");
    CHECK(strstr(reply, "\"widened\"") != NULL, "JSON widened");
    CHECK(strstr(reply, "\"put_back_after_world\"") != NULL, "JSON after-world");
    CHECK(strstr(reply, "\"put_back_at_flip\"") != NULL, "JSON Flip");
    CHECK(strstr(reply, "\"gate_opened\"") != NULL, "JSON gate count");
    CHECK(strstr(reply, "\"last_rectangle\"") != NULL, "JSON rectangle");

    /* The reply is the whole object or an empty one, never half of it. */
    const int full = g_command(NULL, reply, (int)sizeof reply);
    CHECK(full == (int)strlen(reply) && reply[full - 1] == '}', "reply length");
    for (int size = 1; size <= full + 1; ++size) {
        char small[512];
        memset(small, 'X', sizeof small);
        const int n = g_command(NULL, small, size);
        const char* want = size > full ? reply : size > 2 ? "{}" : "";
        CHECK(n == (int)strlen(want) && strcmp(small, want) == 0, "small buffer: whole JSON or empty");
        CHECK(small[size] == 'X', "small buffer: nothing behind it written");
    }
    CHECK(g_command(NULL, NULL, 0) == 0, "no buffer");

    CHECK(strstr(reply, "\"last_rectangle\":[-256,-120,512,240]") != NULL, "last rectangle of the game");
    g_command("clear", reply, (int)sizeof reply);
    CHECK(strstr(reply, "\"widened\":0") != NULL, "clear widened");
    CHECK(strstr(reply, "\"put_back_after_world\":0") != NULL, "clear after-world");
    CHECK(strstr(reply, "\"put_back_at_flip\":0") != NULL, "clear Flip");
    CHECK(strstr(reply, "\"gate_opened\":0") != NULL, "clear gate");
    CHECK(g_reads == reads, "debug thread must not query guest RAM or renderer");
    if (g_reset) g_reset();
    g_command(NULL, reply, sizeof reply);
    CHECK(strstr(reply, "\"scene\":0") && strstr(reply, "\"margin\":0"), "disabled plan clears debug view");
    CHECK(!g_scene(), "disabled plan rejects stale predicate");
    CHECK(g_writes == 2, "session reset leaves guest RAM alone");
    set_full_rectangle();
    const uint64_t after_reset = g_writes;
    call_hook(0x8004BB28u);
    CHECK(g_writes == after_reset && g_gate_calls == 1, "a reset plugin does nothing until it is activated");

    reset_game();
    g_command("clear", reply, (int)sizeof reply);
    call_hook(0x8004BB28u);
    call_hook(0x800549E0u);
    g_command(NULL, reply, (int)sizeof reply);
    CHECK(strstr(reply, "\"put_back_after_world\":1,\"put_back_at_flip\":0") != NULL, "counted after the world");
    set_full_rectangle();
    call_hook(0x8004BB28u);
    call_hook(0x80053BC4u);
    g_command(NULL, reply, (int)sizeof reply);
    CHECK(strstr(reply, "\"put_back_after_world\":1,\"put_back_at_flip\":1") != NULL, "counted at Flip");
    wr(0x8010ADA8u, 1u);
    call_hook(0x8004BB28u);
    g_command(NULL, reply, (int)sizeof reply);
    CHECK(strstr(reply, "\"scene\":0") != NULL, "split view in the debug reply");

    /* A load between the world and its clean-up, then Smooth Motion opens the gate: it is not ours to close. */
    reset_game();
    call_hook(0x8004BB28u);
    g_restore();
    g_gate = 1;
    g_scale = 2;
    set_full_rectangle();
    call_hook(0x8004BB28u);
    call_hook(0x800549E0u);
    CHECK(g_gate == 1, "after a load the gate of Smooth Motion stays open");
}

int main(void)
{
    CHECK(g_hook_count == 6, "expected six hooks");
    if (!g_activate || !g_restore || !g_command) return 1;

    /* The constructor in the included plugin registers the runtime callbacks. */
    test_margins();
    test_margin_zero_and_splits();
    test_scene_age();
    test_held_picture();
    test_gate();
    test_gpu_wait();
    test_cleanup();
    test_savestate();
    test_menu_and_activation();
    test_near_clip_connection();
    test_debug();

    if (g_failures != 0) {
        fprintf(stderr, "%d failures in %d checks\n", g_failures, g_checks);
        return 1;
    }
    printf("PASS: %d checks\n", g_checks);
    return 0;
}

#include "../src/dnlb_widescreen.c"
