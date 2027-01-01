/* Smooth Motion without a game. A made-up main loop, Draw, Flip and VSync run on a 2 MB array and reach the plugin only
 * through the hooks it registered. Independent addresses catch hook mistakes. */
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cpu_state.h"
#include "mod_plugins.h"

#define CAMERA 0x8010A6B8u
#define SCRIPT_CAMERA 0x8010A818u
#define PLAYER 0x800E9D00u
#define PLAYER_SIZE 0x96Cu
#define LEVEL_START 0x80150000u
#define OBJECT_A 0x80160000u
#define OBJECT_B 0x80161000u
#define NODE_A 0x80162000u
#define NODE_B 0x80162100u
#define STACK 0x801FFE00u

/* g_seen: RAM as the last Draw found it. g_extra_seen: as the last extra Draw found it. */
static uint8_t g_ram[0x200000], g_seen[0x200000], g_extra_seen[0x200000], g_after_logic[0x200000];
static int g_failures, g_checks;

#define CHECK(cond, name) do { \
    ++g_checks; \
    if (!(cond)) { ++g_failures; fprintf(stderr, "FAIL line %d: %s\n", __LINE__, name); } \
} while (0)

uint8_t* memory_get_ram_ptr(void) { return g_ram; }
static uint32_t at(uint32_t address) { return address & 0x1FFFFFu; }
static uint32_t word_in(const uint8_t* m, uint32_t a) { uint32_t v; memcpy(&v, m + at(a), 4); return v; }
static uint16_t half_in(const uint8_t* m, uint32_t a) { uint16_t v; memcpy(&v, m + at(a), 2); return v; }
static uint32_t rr(uint32_t a) { return word_in(g_ram, a); }
static uint16_t rh(uint32_t a) { return half_in(g_ram, a); }
static void wr(uint32_t a, uint32_t v) { memcpy(g_ram + at(a), &v, 4); }
static void wh(uint32_t a, uint16_t v) { memcpy(g_ram + at(a), &v, 2); }

/* ---- runtime stand-ins ---- */
static struct { uint32_t address; PSXModFunctionEntryCallback entry; PSXModFunctionFilterCallback filter; } g_hooks[16];
static int g_hook_count, g_gate, g_plugin_writes, g_original, g_env = -1;
static uint32_t g_gpu = 1;
static PSXModActivationCallback g_activate, g_restored;
static PSXModOptionChangedCallback g_changed;
static PSXModCommandFn g_command;
static PSXModVBlankCallback g_vblank;

int psx_mod_register_activation_plugin(const char* id, PSXModActivationCallback f)
{ (void)id; g_activate = f; return 1; }
int psx_mod_register_savestate_plugin(const char* id, PSXModActivationCallback f)
{ (void)id; g_restored = f; return 1; }
int psx_mod_register_vblank_plugin(const char* id, PSXModVBlankCallback f)
{ (void)id; g_vblank = f; return 1; }
int psx_mod_register_option_changed_plugin(const char* id, PSXModOptionChangedCallback f)
{
    (void)id; g_changed = f; return 1;
}
int psx_mod_register_command(const char* name, PSXModCommandFn f)
{
    CHECK(strcmp(name, "dnlb_smooth") == 0, "command name"); g_command = f; return 1;
}
int psx_mod_register_function_entry_plugin(const char* id, uint32_t address, PSXModFunctionEntryCallback f)
{
    (void)id; g_hooks[g_hook_count].address = address; g_hooks[g_hook_count++].entry = f; return 1;
}
int psx_mod_register_function_filter_plugin(const char* id, uint32_t address, PSXModFunctionFilterCallback f)
{
    (void)id; g_hooks[g_hook_count].address = address; g_hooks[g_hook_count++].filter = f; return 1;
}
void psx_mod_set_guest_cycle_scale_gate(int open) { g_gate = open != 0; }
void psx_mod_set_gpu_time_scale(uint32_t scale) { g_gpu = scale; }
uint8_t psx_mod_read_byte(uint32_t a) { return g_ram[at(a)]; }
uint32_t psx_mod_read_word(uint32_t a) { return rr(a); }
uint16_t psx_mod_read_half(uint32_t a) { return rh(a); }
void psx_mod_write_word(uint32_t a, uint32_t v) { ++g_plugin_writes; wr(a, v); }
void psx_mod_write_half(uint32_t a, uint16_t v) { ++g_plugin_writes; wh(a, v); }
int psx_mod_option_is(const char* id, const char* value)
{
    return strcmp(id, "frame_rate") == 0 && strcmp(value, g_original ? "original" : "smooth") == 0;
}
int psx_mod_option_bool(int choice, const char* env)
{
    CHECK(strcmp(env, "DNLB_60FPS") == 0, "environment name"); return g_env < 0 ? choice : g_env;
}

/* ---- the made-up game ---- */
enum { EV_DRAW, EV_LAYER5, EV_TEXT, EV_PREFLIP, EV_FLIP, EV_LAYER2, EV_PACKET };
static struct { int kind; uint32_t v[7]; } g_events[128];
static int g_event_count, g_extra, g_draws, g_draw_gate, g_draw_gpu, g_flip_gate, g_logic_gate, g_sounds;
static int g_draw_cost, g_text_count, g_switch_off_in_flip, g_load_in_flip;
static uint32_t g_field, g_other_vsync;
static CPUState g_cpu;

static uint32_t call(uint32_t function, uint32_t ra, uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3);
static uint32_t scene_call(uint32_t function, uint32_t a0, uint32_t a1);
static int g_in_scene;

/* The draw list: first and last packet per slot, a bit per slot in use. */
#define LIST 0x80104F08u
#define LIST_USED 0x80104E08u
#define PACKETS 0x80130000u
static struct { uint32_t slot, v[3]; } g_shown[2][600]; /* what the draw list holds at the two Draws of an update */
static int g_shown_count[2], g_show;

static void add_packet(uint32_t slot, uint32_t packet)
{
    const uint32_t entry = LIST + slot * 8u, used = LIST_USED + (slot >> 5) * 4u, bit = 0x80000000u >> (slot & 31u);
    if (rr(used) & bit) wr(packet, (rr(packet) & 0xFF000000u) | (rr(entry) & 0xFFFFFFu));
    else { wr(entry + 4u, packet); wr(used, rr(used) | bit); }
    wr(entry, packet);
}

static void show_list(void)
{
    if (g_show > 1) return;
    int n = 0;
    for (uint32_t slot = 0; slot < 2048u; ++slot) {
        if (!(rr(LIST_USED + (slot >> 5) * 4u) & (0x80000000u >> (slot & 31u)))) continue;
        uint32_t packet = rr(LIST + slot * 8u);
        while (n < 600) {
            g_shown[g_show][n].slot = slot;
            for (uint32_t i = 0; i < 3u; ++i) g_shown[g_show][n].v[i] = rr(packet + 4u + i * 4u);
            ++n;
            if (packet == rr(LIST + slot * 8u + 4u)) break;
            packet = 0x80000000u | (rr(packet) & 0xFFFFFFu);
        }
    }
    g_shown_count[g_show++] = n;
    for (uint32_t i = 0; i < 64u; ++i) wr(LIST_USED + i * 4u, 0u); /* Draw closes the layer */
}

static void event(int kind)
{
    if (g_event_count < 128) { g_events[g_event_count].kind = kind; ++g_event_count; }
}

#define LIST_2 0x800702C8u
#define NODE_DEAD (LEVEL_START + 0x7000u)
#define DYING 0x03200000u
#define EFFECTS 0x801098B8u
#define EFFECTS_FREE 0x801098C0u
#define EFFECTS_FREE_COUNT 0x801098C8u
#define BEAMS (LEVEL_START + 0x7100u)

static void game_draw(void)
{
    event(EV_DRAW);
    show_list();
    ++g_draws; g_draw_gate = g_gate; g_draw_gpu = (int)g_gpu;
    memcpy(g_seen, g_ram, sizeof g_ram);
    g_field += (uint32_t)g_draw_cost;
    wr(0x8006F7A4u, rr(0x8006F7A4u) + 1u);
    wr(0x80070564u, rr(0x80070564u) + 1u);
    wr(0x800E8000u, rr(0x800E8000u) + 1u);               /* HUD timer */
    wr(PLAYER + 0x240u, rr(PLAYER + 0x240u) ^ 2u);       /* weapon flag */
    wr(CAMERA + 0x14u, rr(CAMERA + 0x64u));              /* the eye copy */
    wr(0x80115DB8u, rr(0x80115DB8u) * 5u + 1u);          /* random state */
    wr(LEVEL_START + 0x30u, rr(LEVEL_START + 0x30u) + 1u); /* room mark */
    wr(0x80120000u, 0x24000000u + (uint32_t)g_draws);    /* drawing buffer */
    wr(0x80072000u, rr(0x80072000u) + 1u);               /* an interrupt writes this */
    wr(0x800702B0u, rr(0x800702B0u) + 1u);               /* the disc interrupt writes this */
    if (rr(PLAYER + 0x30u) == DYING) {                   /* an electric arc kills the player */
        wr(PLAYER + 0x30u, 0u);
        wr(NODE_DEAD + 4u, rr(LIST_2)); wr(NODE_DEAD + 8u, PLAYER); wr(LIST_2, NODE_DEAD);
    }
    const uint32_t beam = rr(EFFECTS_FREE);
    if (beam) {                                          /* a laser adds a beam: first free effect to the front */
        wr(EFFECTS_FREE, rr(beam)); wr(EFFECTS_FREE_COUNT, rr(EFFECTS_FREE_COUNT) - 1u);
        wr(beam, rr(EFFECTS)); wr(EFFECTS, beam);
    }
    g_sounds += call(0x80057ED0u, 0x800CB000u, 1, 2, 3, 4) != 0xFFFFFFFFu;
    g_sounds += call(0x80057898u, 0x800CB010u, 1, 2, 3, 4) != 0xFFFFFFFFu;
}

static void game_flip(void)
{
    event(EV_FLIP);
    g_flip_gate = g_gate;
    g_other_vsync = call(0x8005A124u, 0x80053C00u, 0xFFFFFFFFu, 0, 0, 0);
    if (g_switch_off_in_flip) { g_original = 1; (void)g_changed("frame_rate", "original"); }
    /* With this word set, a late Flip waits for one field more, and counts it. */
    const uint32_t passed = g_field - rr(0x800729A4u), longer = rr(0x800729B8u) && passed >= 2u;
    (void)call(0x8005A124u, 0x80053C98u, longer ? passed + 1u : 2u, 0, 0, 0);
    uint32_t fields = longer ? passed + 1u : g_field - rr(0x800729A4u);
    if (fields > 8u) fields = 8u;
    const uint32_t step = fields * 5u, position = (rh(0x80072986u) + 1u) & 31u;
    wr(0x800729A4u, g_field); wr(0x80072988u, step); wh(0x80072986u, (uint16_t)position);
    wr(0x8010B560u + position * 4u, step);
    wr(0x8010B4E0u, (step << 12) / 300u); wr(0x8010B4F0u, (step * 13653u) >> 12);
}

static uint32_t call(uint32_t function, uint32_t ra, uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3)
{
    const uint32_t old_ra = g_cpu.gpr[31];
    uint32_t result = 0;
    int skipped = 0;
    g_cpu.gpr[31] = ra; g_cpu.gpr[4] = a0; g_cpu.gpr[5] = a1; g_cpu.gpr[6] = a2; g_cpu.gpr[7] = a3;
    for (int i = 0; i < g_hook_count; ++i) {
        if (g_hooks[i].address != function) continue;
        if (g_hooks[i].entry) g_hooks[i].entry(&g_cpu, function);
        else if (g_hooks[i].filter(&g_cpu, function)) { result = g_cpu.gpr[2]; skipped = 1; }
    }
    a0 = g_cpu.gpr[4];
    if (!skipped) switch (function) {
    case 0x800CAC94u: game_draw(); break;
    case 0x80053BC4u: game_flip(); break;
    case 0x80053B38u: event(EV_LAYER5); CHECK(a0 == (g_in_scene ? 0u : 5u), "text layer"); break;
    case 0x80053D84u: event(EV_LAYER2); CHECK(a0 == 2u, "draw layer"); break;
    case 0x80053A94u: event(EV_PREFLIP); break;
    case 0x8004208Cu: event(EV_PACKET); add_packet(a0, g_cpu.gpr[5]); break;
    case 0x80028CCCu:
        event(EV_TEXT);
        for (uint32_t i = 0; i < 4u; ++i) g_events[g_event_count - 1].v[i] = g_cpu.gpr[4 + i];
        for (uint32_t i = 0; i < 3u; ++i) g_events[g_event_count - 1].v[4 + i] = rr(STACK + 16u + i * 4u);
        break;
    case 0x8005A124u:
        if (a0 == 0u) ++g_field;
        else if (a0 != 0xFFFFFFFFu) while (g_field - rr(0x800729A4u) < a0) ++g_field;
        result = g_field;
        break;
    case 0x8004BB28u: case 0x800D8A0Cu: case 0x80019DA0u: case 0x800403CCu: case 0x80026884u: case 0x8004BF68u:
        result = scene_call(function, a0, g_cpu.gpr[5]); break;
    default: break;
    }
    g_cpu.gpr[31] = old_ra; g_cpu.gpr[2] = result;
    return result;
}

int dnlb_smooth_extra_picture(void);

uint32_t psx_mod_call_guest(struct CPUState* cpu, uint32_t function, uint32_t ra, uint32_t a0, uint32_t a1,
                            uint32_t a2, uint32_t a3)
{
    CHECK(cpu == &g_cpu, "cpu passed on");
    const CPUState before = g_cpu;
    const uint32_t result = call(function, ra, a0, a1, a2, a3);
    g_cpu = before; /* the runtime puts the registers back */
    if (function == 0x80053BC4u && g_load_in_flip) {
        wr(0x80072988u, 35u);
        wh(0x80072986u, 12u);
        wr(0x8010B590u, 35u);
        g_restored();
    }
    if (function == 0x800CAC94u) {
        CHECK(dnlb_smooth_extra_picture() == 1, "other plugins do not know that this picture is the extra one");
        ++g_extra;
        memcpy(g_extra_seen, g_seen, sizeof g_seen);
    }
    return result;
}

#include "../src/dnlb_smooth.c"

/* One pass of the main loop from Draw on. The test did the logic before it. */
static void update(void)
{
    memcpy(g_after_logic, g_ram, sizeof g_ram);
    g_event_count = 0; g_extra = 0; g_plugin_writes = 0; g_show = 0; g_shown_count[0] = g_shown_count[1] = 0;
    (void)call(0x800CAC94u, 0x800A677Cu, 0, 0, 0, 0);
    for (int i = 0; i < g_text_count; ++i) {
        for (uint32_t k = 0; k < 3u; ++k) wr(STACK + 16u + k * 4u, (uint32_t)i * 10u + 5u + k);
        const uint32_t v = (uint32_t)i * 10u;
        (void)call(0x80028CCCu, i ? 0x800A6BE8u : 0x800A6950u, v + 1u, v + 2u, v + 3u, v + 4u);
    }
    (void)call(0x80053A94u, 0x800A6BF0u, 0, 0, 0, 0);
    (void)call(0x80053BC4u, 0x800A6BF8u, 1, 0, 0, 0);
    (void)call(0x80055564u, 0x800A6C00u, 0, 0, 0, 0);
    g_logic_gate = g_gate;
    CHECK(dnlb_smooth_extra_picture() == 0, "the extra picture never ends");
}

static void start(uint32_t players)
{
    memset(g_ram, 0, sizeof g_ram); memset(&g_cpu, 0, sizeof g_cpu);
    g_cpu.gpr[29] = STACK; g_gate = 0; g_gpu = 1; g_original = 0; g_env = -1; g_field = 100;
    g_draw_cost = 0; g_text_count = 0; g_sounds = 0; g_draws = 0; g_switch_off_in_flip = 0;
    wr(0x800CAC94u, 0x27BDFFB8u); wr(0x800E7490u, players); wr(0x8006E1A4u, 1u); wr(0x80108F1Cu, LEVEL_START);
    wr(0x800729A4u, 98u); wr(0x80072988u, 10u); wh(0x80072986u, 30u);
    wr(0x800702C4u, NODE_A); wr(NODE_A + 8u, OBJECT_A); wr(OBJECT_A + 0x2Cu, 7u);
    wr(0x800702C8u, NODE_B); wr(NODE_B + 8u, OBJECT_B); wr(OBJECT_B + 0x2Cu, 9u);
    g_activate();
}

static void add(uint32_t a, int32_t v) { wr(a, rr(a) + (uint32_t)v); }

static void test_calculations(void)
{
    CHECK(dnlb_halfword(100u, 104u) == 102u, "positive");
    CHECK(dnlb_halfword((uint32_t)-100, (uint32_t)-104) == (uint32_t)-102, "negative");
    CHECK(dnlb_halfword(100u, 103u) == 101u, "odd sum");
    CHECK(dnlb_halfword((uint32_t)-3, 4u) == 0u, "across zero");
    CHECK(dnlb_halfword(0x7FFFFFF0u, 0x7FFFFFFEu) == 0x7FFFFFF7u, "upper limit");
    CHECK(dnlb_halfword(0x80000000u, 0x7FFFFFFFu) == 0xFFFFFFFFu, "whole range");
    CHECK(dnlb_halfmatrix((uint16_t)-4096, 4096) == 0u, "matrix across zero");
    CHECK(dnlb_halfangle(4090u, 6u) == 0u, "angle over the turn");
    CHECK(dnlb_halfangle(6u, 4090u) == 0u, "angle back over the turn");
    CHECK(dnlb_halfangle(100u, 2148u) == 1124u, "half a turn");
    CHECK(dnlb_halfangle((uint16_t)-20, (uint16_t)-10) == (uint16_t)-15, "negative angle keeps its form");
    CHECK(!dnlb_far_axis(0u, 1500u, 1500u) && dnlb_far_axis(0u, 1501u, 1500u), "limit");
    CHECK(dnlb_far_axis(1501u, 0u, 1500u), "limit backwards");
    CHECK(dnlb_far_axis(0x80000000u, 0x7FFFFFFFu, 1500u), "limit without wrap");
}

static void test_blend(void)
{
    for (uint32_t players = 1; players <= 2; ++players) {
        for (int scripted = 0; scripted < 2; ++scripted) {
            start(players);
            for (uint32_t p = 0; p < players; ++p)
                if (scripted) wr(PLAYER + p * PLAYER_SIZE + 0x240u, 0x20000000u);
            update();
            CHECK(g_extra == 0, "no extra picture before there is an older state");
            const uint32_t base = scripted ? SCRIPT_CAMERA : CAMERA;
            const uint32_t idle = scripted ? CAMERA : SCRIPT_CAMERA;
            for (uint32_t p = 0; p < players; ++p) {
                const uint32_t c = base + p * 0xB0u, pl = PLAYER + p * PLAYER_SIZE;
                for (uint32_t i = 0; i < 9u; ++i) { wh(c + i * 2u, 200u); wh(c + 0x20u + i * 2u, 400u); }
                for (uint32_t i = 0; i < 3u; ++i) { add(c + 0x64u + i * 4u, 100); add(pl + 4u + i * 4u, -60); }
                add(idle + p * 0xB0u + 0x64u, 80);
                for (uint32_t j = 0; j < 19u; ++j) {
                    wh(pl + 0x480u + j * 0x20u + 16u, 800u);
                    add(pl + 0x480u + j * 0x20u + 0x1Cu, 40);
                }
            }
            add(OBJECT_A + 4u, 20); add(OBJECT_B + 0xCu, -20);
            wh(OBJECT_A + 0x1Cu, 4090u); wh(OBJECT_B + 0x22u, 100u);
            update();
            CHECK(g_extra == 1, "one extra picture");
            const uint8_t* m = g_extra_seen;
            for (uint32_t p = 0; p < players; ++p) {
                const uint32_t c = base + p * 0xB0u, pl = PLAYER + p * PLAYER_SIZE;
                CHECK(half_in(m, c) == 100u && half_in(m, c + 16u) == 100u, "camera matrix halfway");
                CHECK(half_in(m, c + 0x20u) == 200u && half_in(m, c + 0x30u) == 200u, "scaled matrix halfway");
                CHECK(word_in(m, c + 0x64u) == 50u && word_in(m, c + 0x6Cu) == 50u, "eye halfway");
                CHECK(word_in(m, idle + p * 0xB0u + 0x64u) == 80u, "the camera that is not used stays");
                CHECK(word_in(m, pl + 4u) == (uint32_t)-30 && word_in(m, pl + 0xCu) == (uint32_t)-30, "player halfway");
                CHECK(half_in(m, pl + 0x480u + 18u * 0x20u + 16u) == 400u, "last joint matrix halfway");
                CHECK(word_in(m, pl + 0x480u + 18u * 0x20u + 0x1Cu) == 20u, "last joint position halfway");
            }
            CHECK(word_in(m, OBJECT_A + 4u) == 10u && word_in(m, OBJECT_B + 0xCu) == (uint32_t)-10, "objects halfway");
            CHECK(half_in(m, OBJECT_A + 0x1Cu) == 4093u && half_in(m, OBJECT_B + 0x22u) == 50u, "half angles");
            CHECK(word_in(m, 0x80072988u) == 0u && word_in(m, 0x8010B4E0u) == 0u && word_in(m, 0x8010B4F0u) == 0u,
                  "no time passes in the extra picture");
        }
    }
}

static void test_game_state(void)
{
    start(1);
    update();
    for (int n = 0; n < 40; ++n) {
        add(CAMERA + 0x64u, 30); add(PLAYER + 4u, 10); add(OBJECT_A + 4u, 5);
        const uint32_t noise = rr(0x80072000u);
        update();
        CHECK(g_extra == 1, "extra picture");
        /* g_seen is what the game's own Draw saw. */
        for (uint32_t a = 0; a < sizeof g_ram; a += 4u) {
            if (word_in(g_seen, a) == word_in(g_after_logic, a)) continue;
            const uint32_t k = 0x80000000u | a;
            const int allowed = k == 0x80120000u || k == 0x80072000u || k == 0x800702B0u || k == 0x800729A4u ||
                                (k >= STACK + 16u && k < STACK + 28u);
            CHECK(allowed, "the game's Draw sees the state after the logic");
        }
        CHECK(word_in(g_seen, 0x80072000u) == noise + 1u, "an interrupt's word is not put back");
    }
}

static void test_rhythm(void)
{
    char reply[1024];
    start(1);
    update();
    (void)g_command("clear", reply, sizeof reply);
    CHECK(rr(0x80072988u) == 10u, "the first update has one picture and waits two fields");
    const uint32_t field = g_field, position = rh(0x80072986u);
    for (uint32_t n = 1; n <= 40u; ++n) {
        update();
        CHECK(g_field == field + n * 2u, "two fields for one update with two pictures");
        CHECK(rr(0x80072988u) == 10u, "time step of two fields");
        CHECK(rh(0x80072986u) == ((position + n) & 31u), "the ring moves once per update");
        CHECK(rr(0x8010B560u + rh(0x80072986u) * 4u) == 10u, "step in the ring");
        CHECK(rr(0x8010B4E0u) == (10u << 12) / 300u && rr(0x8010B4F0u) == (10u * 13653u) >> 12, "derived values");
        CHECK(g_draw_gate == 1 && g_draw_gpu == 64, "drawing runs fast");
        CHECK(g_flip_gate == 0, "the flip runs at the normal speed");
        CHECK(g_logic_gate == 1, "the next logic runs fast");
    }
    CHECK(s_extra_fields[1] == 40u && s_real_fields[2] == 40u, "field counts");
    g_draw_cost = 2; /* 2 fields per picture: 4 for the update */
    update();
    CHECK(rr(0x80072988u) == 20u, "a slow picture is not made to wait another field");
    g_draw_cost = 6;
    update();
    CHECK(rr(0x80072988u) == 40u, "at most 8 fields");
    g_draw_cost = 0;
    update();
    CHECK(rr(0x80072988u) == 10u, "back to the normal rhythm");
}

/* With the gate open, a wait for the disc would cost the PC eight times the work. */
static void test_long_wait(void)
{
    start(1);
    update();
    update();
    CHECK(g_gate == 1 && s_waits == 0u, "the logic runs fast");
    g_vblank();
    CHECK(g_gate == 1, "one field is normal");
    g_vblank();
    CHECK(g_gate == 0 && s_waits == 1u, "two fields: the game waits");
    g_gate = 1; /* the widescreen plugin opens the gate for its world draw */
    for (int i = 0; i < 300; ++i) g_vblank();
    CHECK(g_gate == 1 && s_waits == 1u, "closed only once per wait");
    g_gate = 0;
    update();
    CHECK(g_draw_gate == 1 && g_flip_gate == 0 && g_logic_gate == 1, "the next update runs fast again");
    CHECK(s_extra_pictures > 0u, "with its extra picture");
    g_vblank();
    update();
    g_vblank();
    CHECK(g_gate == 1, "each opening starts a new count");
    g_vblank();
    CHECK(g_gate == 0 && s_waits == 2u, "the second wait is found too");

    update();
    g_restored();
    g_gate = 1;
    for (int i = 0; i < 5; ++i) g_vblank();
    CHECK(g_gate == 1, "a gate that is not ours stays as it is");
}

static void test_order_and_texts(void)
{
    static const int plain[] = {EV_DRAW, EV_LAYER5, EV_PREFLIP, EV_FLIP, EV_LAYER2, EV_DRAW, EV_PREFLIP, EV_FLIP};
    static const int texts[] = {EV_DRAW, EV_LAYER5, EV_TEXT, EV_TEXT, EV_PREFLIP, EV_FLIP, EV_LAYER2, EV_DRAW,
                                EV_PREFLIP, EV_FLIP};
    start(1);
    update(); update();
    CHECK(g_event_count == 8, "number of calls");
    for (int i = 0; i < 8; ++i) CHECK(g_events[i].kind == plain[i], "order of the calls");
    g_text_count = 2; update();
    g_text_count = 0; update();
    CHECK(g_event_count == 10, "number of calls with texts");
    for (int i = 0; i < 10; ++i) CHECK(g_events[i].kind == texts[i], "order of the calls with texts");
    for (uint32_t t = 0; t < 2u; ++t)
        for (uint32_t i = 0; i < 7u; ++i) CHECK(g_events[2 + t].v[i] == t * 10u + i + 1u, "same text values");
    update();
    CHECK(g_event_count == 8, "a picture without texts leaves none");
    CHECK(g_sounds == 2 * 5, "sounds only from the game's own pictures");
    g_text_count = 9; update();
    g_text_count = 0; update();
    CHECK(g_event_count == 16 && g_events[9].v[0] == 71u, "only the first eight texts replay");
    g_text_count = 1; update();
    wh(0x800E8202u, 1u); g_text_count = 0; update();
    wh(0x800E8202u, 0u); update(); update();
    CHECK(g_event_count == 8, "no stale text after a page");
}

/* The logic step draws a packet, for example a letter of a message. */
static void logic_packet(uint32_t slot, uint32_t words, uint32_t v)
{
    const uint32_t packet = rr(0x80108F10u);
    wr(packet, (words << 24) | 0x123456u);
    for (uint32_t i = 0; i < words; ++i) wr(packet + 4u + i * 4u, v + i);
    wr(0x80108F10u, packet + 4u + words * 4u);
    add_packet(slot, packet);
}

static void packet_memory(uint32_t bytes) { wr(0x80108F10u, PACKETS); wr(0x80108F18u, PACKETS + bytes); }

static void expect_same_packets(int count, const char* name)
{
    CHECK(g_shown_count[0] == count && g_shown_count[1] == count, name);
    for (int i = 0; i < count; ++i) {
        CHECK(memcmp(&g_shown[0][i], &g_shown[1][i], sizeof g_shown[0][i]) == 0, name);
    }
}

/* Messages are drawn before Draw, so without help only the first picture of the update has them. */
static void test_logic_packets(void)
{
    start(1);
    packet_memory(0x8000u); logic_packet(1u, 9u, 100u); update();
    CHECK(g_shown_count[0] == 1 && g_show == 1, "one picture shows its messages by itself");
    packet_memory(0x8000u); update();
    expect_same_packets(0, "no old message");
    CHECK(rr(0x80108F10u) == PACKETS, "no packet memory used without a message");

    packet_memory(0x8000u);
    logic_packet(1u, 9u, 100u); logic_packet(1u, 3u, 200u); logic_packet(1u, 9u, 300u);
    logic_packet(0u, 4u, 400u); logic_packet(31u, 4u, 500u); logic_packet(32u, 4u, 600u); logic_packet(2047u, 4u, 700u);
    const uint32_t used = rr(0x80108F10u) - PACKETS;
    update();
    expect_same_packets(7, "both pictures show the same messages");
    CHECK(g_shown[1][1].v[0] == 300u && g_shown[1][3].v[0] == 100u, "same order in a slot");
    CHECK(rr(0x80108F10u) == PACKETS + 2u * used, "the next packet goes behind the copies");
    CHECK(g_events[4].kind == EV_LAYER2 && g_events[5].kind == EV_PACKET, "the layer is open for the copies");

    packet_memory(100u); logic_packet(1u, 9u, 100u); logic_packet(1u, 9u, 200u); update();
    CHECK(g_shown_count[1] == 0 && rr(0x80108F10u) == PACKETS + 80u, "no copy beyond the packet memory");
    packet_memory(120u); logic_packet(1u, 9u, 100u); logic_packet(1u, 9u, 200u); update();
    CHECK(g_shown_count[1] == 1 && rr(0x80108F10u) == PACKETS + 120u, "packet memory used to its end");

    packet_memory(0x8000u);
    for (uint32_t i = 0; i < 513u; ++i) logic_packet(1u, 3u, i);
    update();
    CHECK(g_shown_count[0] == 513 && g_shown_count[1] == 512, "at most 512 packets");
    packet_memory(0x20000u);
    for (uint32_t i = 0; i < 33u; ++i) logic_packet(1u, 255u, i);
    update();
    CHECK(g_shown_count[1] == 32, "at most 8192 words");

    packet_memory(0x8000u); logic_packet(1u, 9u, 100u); g_original = 1; (void)g_changed("frame_rate", "original");
    update();
    CHECK(g_show == 1 && rr(0x80108F10u) == PACKETS + 40u, "nothing is copied with the option off");
}

static void expect_pause(const char* name)
{
    const uint32_t field = g_field;
    update();
    CHECK(g_extra == 0, name);
    CHECK(g_field - field == 2u, "an update without an extra picture waits two fields");
}

static void test_no_extra_picture(void)
{
    static const uint32_t pages[] = {0x800E8202u, 0x800EEA4Eu};
    for (int i = 0; i < 2; ++i) {
        start(1); update(); update();
        wh(pages[i], 1u);
        expect_pause("no extra picture on a page");
        CHECK(g_gate == 0 && g_gpu == 1u && g_plugin_writes == 0, "a page runs as in the original");
        CHECK(rr(0x80072988u) == 10u, "a page waits two fields");
        wh(pages[i], 0u);
        expect_pause("no extra picture for the first update after a page");
        update(); CHECK(g_extra == 1, "extra pictures come back after a page");
    }
    start(1); update(); update();
    for (int i = 0; i < 3; ++i) { /* a scene with its own loop: it flips, but never calls Draw */
        const uint32_t field = g_field;
        g_plugin_writes = 0;
        (void)call(0x80053BC4u, 0x800F5000u, 1, 0, 0, 0);
        (void)call(0x80055564u, 0x800F5010u, 0, 0, 0, 0);
        CHECK(g_gate == 0 && g_gpu == 1u && g_plugin_writes == 0 && g_field - field == 2u, "a scene without Draw");
    }
    expect_pause("no extra picture for the first update after such a scene");
    update(); CHECK(g_extra == 1, "back after such a scene");
    g_restored(); expect_pause("no extra picture after a loaded savestate");
    update(); CHECK(g_extra == 1, "back after a savestate");
    wr(0x8006E1A4u, 2u); expect_pause("no extra picture after a level change");
    update(); CHECK(g_extra == 1, "back after a level change");
    wr(0x800E7490u, 2u); expect_pause("no extra picture after a change of the player count");
    update(); CHECK(g_extra == 1, "back after a player change");
    wr(0x800E7490u, 3u); expect_pause("no extra picture with an unknown player count");
    wr(0x800E7490u, 1u); update(); update(); CHECK(g_extra == 1, "back with one player");
    wr(0x80108F1Cu, 0x80010000u); expect_pause("no extra picture with a bad level start");
    wr(0x80108F1Cu, LEVEL_START); update(); update(); CHECK(g_extra == 1, "back with a good level start");
    wr(0x800CAC94u, 0u); expect_pause("no extra picture with the menu code");
    CHECK(g_gate == 0 && g_gpu == 1u && g_plugin_writes == 0, "the menu runs as in the original");
    wr(0x800CAC94u, 0x27BDFFB8u); expect_pause("no extra picture for the first update after the menu");
    update(); CHECK(g_extra == 1, "back after the menu");
}

static void test_jumps_and_lists(void)
{
    start(1); update();
    add(CAMERA + 0x68u, 1501); wh(CAMERA, 200u);
    add(PLAYER + 4u, 100); add(OBJECT_B + 4u, 100);
    update();
    CHECK(g_extra == 1 && word_in(g_extra_seen, PLAYER + 4u) == 100u, "camera cut keeps the current player");
    CHECK(word_in(g_extra_seen, OBJECT_B + 4u) == 100u, "camera cut keeps current objects");
    CHECK(word_in(g_extra_seen, CAMERA + 0x68u) == 1501u && half_in(g_extra_seen, CAMERA) == 200u, "camera jump");

    start(1); update();
    add(OBJECT_A + 8u, -1501); add(PLAYER + 0xCu, 2000);
    wh(PLAYER + 0x480u, 300u); add(OBJECT_B + 4u, 1500);
    update();
    CHECK(word_in(g_extra_seen, OBJECT_A + 8u) == (uint32_t)-1501, "object jump");
    CHECK(word_in(g_extra_seen, PLAYER + 0xCu) == 2000u, "player jump");
    CHECK(half_in(g_extra_seen, PLAYER + 0x480u) == 300u, "a player that jumped keeps its new joints");
    CHECK(word_in(g_extra_seen, OBJECT_B + 4u) == 750u, "the limit itself is no jump");

    start(1); update();
    wr(PLAYER + 0x240u, 0x20000000u); add(SCRIPT_CAMERA + 0x64u, 100); add(CAMERA + 0x64u, 100);
    update();
    CHECK(g_extra == 1 && word_in(g_extra_seen, SCRIPT_CAMERA + 0x64u) == 100u &&
          word_in(g_extra_seen, CAMERA + 0x64u) == 100u, "a change of the camera kind is a jump");

    start(1); update();
    wr(OBJECT_A + 0x2Cu, 8u); add(OBJECT_A + 4u, 100);
    wr(NODE_B + 4u, NODE_B + 0x20u); wr(NODE_B + 0x28u, OBJECT_B + 0x100u); add(OBJECT_B + 0x104u, 100);
    update();
    CHECK(word_in(g_extra_seen, OBJECT_A + 4u) == 100u, "another type at the same address");
    CHECK(word_in(g_extra_seen, OBJECT_B + 0x104u) == 100u, "an object that is new in the list");

    start(1);
    wr(NODE_A + 8u, 0x80130000u); /* an object below the level data could not be put back */
    update(); add(0x80130004u, 100); update();
    CHECK(word_in(g_extra_seen, 0x80130004u) == 100u && rr(0x80130004u) == 100u, "object outside level data");

    start(1);
    wr(NODE_A + 4u, NODE_A); update();
    add(OBJECT_A + 4u, 100);
    const uint64_t before = s_blended_objects;
    update();
    CHECK(s_blended_objects - before == 257u, "a list that loops ends after 256 nodes");
}

static void test_interrupted_flips(void)
{
    start(1); update();
    g_load_in_flip = 1;
    (void)call(0x800CAC94u, 0x800A677Cu, 0, 0, 0, 0);
    g_load_in_flip = 0;
    CHECK(rr(0x80072988u) == 35u && rh(0x80072986u) == 12u && rr(0x8010B590u) == 35u, "load keeps restored time");
    CHECK(!g_gate && g_gpu == 1u && !s_drawn && !s_nested && !s_two_flips, "load discards interrupted draw");
    expect_pause("load during flip invalidates both snapshots");
    g_plugin_writes = 0;
    (void)call(0x80055564u, 0, 0, 0, 0, 0);
    CHECK(!g_plugin_writes, "unpaired after-flip cannot rewrite time");
    (void)call(0x800CAC94u, 0x800A677Cu, 0, 0, 0, 0);
    (void)call(0x80053BC4u, 0x800A6BF8u, 1, 0, 0, 0);
    expect_pause("missing after-flip invalidates the pair");
    CHECK(rr(0x80072988u) == 10u, "missing after-flip cannot combine two updates");

    /* A savestate made while the game waits in Flip: the wait ends after the load and only the after-flip hook runs. */
    start(1); update(); update();
    g_restored();
    g_field += 2u; wr(0x800729A4u, g_field);
    (void)call(0x80055564u, 0x800A6C00u, 0, 0, 0, 0);
    expect_pause("no extra picture right after a load inside Flip");
    CHECK(rr(0x80072988u) == 10u, "the first update after a load inside Flip has its own time only");
}

static void test_object_bounds(void)
{
    start(1); update();
    wr(0x80108F1Cu, LEVEL_START + 1u);
    expect_pause("unaligned level start cannot restore whole words");

    start(1);
    wr(0x800702C4u, 0x801FFFF8u);
    wr(0x80000000u, OBJECT_A);
    wr(NODE_B + 8u, 0x801FFFFCu);
    update(); add(OBJECT_A + 4u, 100); update();
    CHECK(word_in(g_extra_seen, OBJECT_A + 4u) == 100u, "node cannot wrap through RAM zero");

    start(1); wr(NODE_B + 8u, OBJECT_A);
    update(); add(OBJECT_A + 4u, 100); update();
    CHECK(word_in(g_extra_seen, OBJECT_A + 4u) == 50u, "shared object blends from snapshots both times");
}

/* Draw runs twice per update. A death in it must count once, or the object list gets a loop. */
static void test_death_in_draw(void)
{
    start(1); update(); update();
    const uint32_t head = rr(LIST_2), disc = rr(0x800702B0u);
    wr(PLAYER + 0x30u, DYING);
    update();
    CHECK(rr(LIST_2) == NODE_DEAD, "the dead player is on the list");
    CHECK(rr(NODE_DEAD + 4u) == head, "the list goes on behind the dead player");
    CHECK(rr(PLAYER + 0x30u) == 0u, "the death counts in the game's own Draw");
    CHECK(rr(0x800702B0u) == disc + 2u, "the disc interrupt's data stays");
    uint32_t node = rr(LIST_2);
    int length = 0;
    while (node && length < 100) { node = rr(node + 4u); ++length; }
    CHECK(length < 100, "the object list ends");
}

static int list_length(uint32_t node)
{
    int length = 0;
    while (node && length < 100) { node = rr(node); ++length; }
    return length;
}

/* A laser adds a beam inside Draw. It must count once, or the list of effects gets a loop. */
static void test_beams_in_draw(void)
{
    start(1); update(); update();
    for (uint32_t i = 0; i < 8u; ++i) wr(BEAMS + i * 0x10u, i < 7u ? BEAMS + (i + 1u) * 0x10u : 0u);
    wr(EFFECTS, 0u); wr(EFFECTS_FREE, BEAMS); wr(EFFECTS_FREE_COUNT, 8u);
    for (int i = 1; i <= 3; ++i) {
        update();
        CHECK(list_length(rr(EFFECTS)) == i, "one more beam per update");
        CHECK(list_length(rr(EFFECTS_FREE)) == 8 - i, "one free effect less per update");
        CHECK(rr(EFFECTS_FREE_COUNT) == (uint32_t)(8 - i), "the count of free effects fits");
    }
}

static void test_reply_capacity(void)
{
    char full[1024], buf[1024];
    const int size = g_command("", full, sizeof full);
    CHECK(size > 0 && size < 1024 && full[size - 1] == '}', "complete debug reply");
    for (int cap = 0; cap <= size + 1; ++cap) {
        memset(buf, '#', sizeof buf);
        const int n = g_command("", buf, cap);
        CHECK(n == (cap ? cap - 1 : 0) && buf[cap] == '#', "debug reply respects capacity");
        CHECK(!cap || (!buf[n] && !memcmp(buf, full, (size_t)n)), "truncated reply is a terminated prefix");
    }
    CHECK(g_command("", buf, -1) == 0, "negative capacity writes nothing");
}

static void test_filters(void)
{
    start(1); update();
    g_field = rr(0x800729A4u) + 5u;
    CHECK(call(0x8005A124u, 0x80012340u, 0xFFFFFFFFu, 0, 0, 0) == g_field, "another VSync call runs");
    const uint32_t field = g_field;
    (void)call(0x8005A124u, 0x80012340u, 0, 0, 0, 0);
    CHECK(g_field == field + 1u, "another VSync call waits");
    CHECK(call(0x80057898u, 0u, 0, 0, 0, 0) == 0u, "a sound outside the extra picture");
}

static void test_original(void)
{
    static uint8_t expected[0x200000];
    char reply[1024];
    for (int smooth = 0; smooth < 2; ++smooth) { /* the same game without any hook, then with the option at original */
        const int hooks = g_hook_count;
        start(1);
        if (!smooth) g_hook_count = 0;
        else { g_original = 1; (void)g_changed("frame_rate", "original"); }
        for (int n = 0; n < 10; ++n) {
            add(PLAYER + 4u, 10); add(CAMERA + 0x64u, 30); g_text_count = 1; g_draw_cost = n % 4; update();
            CHECK(g_plugin_writes == 0 && g_extra == 0 && g_gate == 0 && g_gpu == 1u, "original leaves the game alone");
        }
        if (!smooth) memcpy(expected, g_ram, sizeof expected);
        else CHECK(memcmp(expected, g_ram, sizeof expected) == 0, "original equals the game without the plugin");
        g_hook_count = hooks;
    }
    g_draw_cost = 0; g_text_count = 0;
    g_original = 0; (void)g_changed("frame_rate", "smooth");
    update(); CHECK(g_extra == 0, "switched on: first update"); update(); CHECK(g_extra == 1, "switched on");
    g_original = 1; (void)g_changed("frame_rate", "original");
    CHECK(g_gate == 0 && g_gpu == 1u, "switched off: normal speed"); update(); CHECK(g_extra == 0, "switched off");
    /* A savestate made with the option at smooth holds an open gate. */
    g_gate = 1; g_restored();
    CHECK(g_gate == 0 && g_gpu == 1u, "original: a load closes the gate of the savestate");
    update(); CHECK(g_logic_gate == 0 && g_gate == 0 && g_extra == 0, "original: normal speed after the load");
    g_original = 0; (void)g_changed("frame_rate", "smooth"); update(); update();
    g_gate = 1; g_restored(); CHECK(g_gate == 0, "smooth: a load closes the gate too");
    update(); CHECK(g_gate == 1 && g_extra == 0, "smooth: the next update opens it again");
    update(); CHECK(g_extra == 1, "smooth: extra pictures are back");
    g_original = 1; (void)g_changed("frame_rate", "original"); update();
    g_original = 0; (void)g_changed("frame_rate", "smooth"); update();
    const uint16_t ring = rh(0x80072986u);
    g_switch_off_in_flip = 1; update(); g_switch_off_in_flip = 0; /* the in-game menu can switch during a flip */
    CHECK(rh(0x80072986u) == ((ring + 1u) & 31u), "switching off removes the extra ring entry");
    CHECK(g_gate == 0 && g_gpu == 1u, "switched off inside a flip"); update();
    CHECK(g_extra == 0 && g_gate == 0 && g_plugin_writes == 0, "stays off");
    g_env = 1; g_activate(); update(); update(); CHECK(g_extra == 1, "DNLB_60FPS=1 wins over the option");
    g_env = 0; g_original = 0; g_activate(); update(); update();
    CHECK(g_extra == 0, "DNLB_60FPS=0 wins over the option");
    (void)g_command("on", reply, sizeof reply); update(); update(); CHECK(g_extra == 1, "command on");
    (void)g_command("clear", reply, sizeof reply); update();
    (void)g_command("", reply, sizeof reply);
    CHECK(strstr(reply, "\"on\":1") && strstr(reply, "\"updates\":1,") &&
          strstr(reply, "\"extra_pictures\":1,"), "reply");
    CHECK(strstr(reply, "\"real_fields\":[0,0,1,0") && strstr(reply, "\"extra_fields\":[0,1,0"),
          "field counts in the reply");
    (void)g_command("off", reply, sizeof reply);
    CHECK(g_gate && g_gpu == 64u, "debug thread leaves gate changes to Draw");
    update();
    CHECK(!g_extra && !g_gate && g_gpu == 1u, "Draw applies command off");
}

/* ---- a scene with its own loop: the disc delivers a frame every 3.2 fields ---- */
#define SCENE_CAMERA 0x800EB190u
#define CAST 0x800EEA58u
#define DUKE 0x80170000u
#define GUARD 0x80171000u
#define BOX 0x80172000u
#define SKELETON 0x80173000u
#define GUARD_SKELETON 0x80174000u
#define MATRICES 0x80175000u
#define BOX_SKELETON 0x80175800u
#define TYPES 0x80176000u
#define RECORDS 0x80188000u
static struct {
    uint32_t field, step;
    int32_t camera, duke, box, limb[4], guard_limb[4], box_limb;
    uint16_t angle, matrix, limb_matrix;
    uint32_t room, screen, seconds;
    int gate, gpu, packets;
} g_pictures[2048];
static int g_picture_count, g_scene_frame, g_scene_late, g_scene_ready;
static uint32_t g_scene_begin;

static uint32_t scene_call(uint32_t function, uint32_t a0, uint32_t a1)
{
    switch (function) {
    case 0x8004BB28u: {
        CHECK(a0 == SCENE_CAMERA && g_picture_count < 2048, "world argument");
        const int n = g_picture_count++;
        g_pictures[n].camera = (int32_t)rr(SCENE_CAMERA + 0x64u);
        g_pictures[n].matrix = rh(SCENE_CAMERA);
        g_pictures[n].room = rr(SCENE_CAMERA + 0x90u);
        g_pictures[n].screen = rh(SCENE_CAMERA + 0x20u);
        g_pictures[n].duke = (int32_t)rr(DUKE + 4u);
        g_pictures[n].angle = rh(DUKE + 0x1Cu);
        g_pictures[n].box = (int32_t)rr(BOX + 12u);
        for (uint32_t i = 0; i < 4u; ++i) {
            g_pictures[n].limb[i] = (int32_t)rr(SKELETON + 72u + 40u + i * 4u);
            g_pictures[n].guard_limb[i] = (int32_t)rr(GUARD_SKELETON + 72u + i * 4u);
        }
        g_pictures[n].box_limb = (int32_t)rr(BOX_SKELETON + 76u);
        g_pictures[n].limb_matrix = rh(MATRICES + 32u);
        g_pictures[n].step = rr(0x80072988u);
        g_pictures[n].seconds = rr(0x8010B4E0u);
        g_pictures[n].gate = g_gate; g_pictures[n].gpu = (int)g_gpu;
        int packets = 0;
        for (uint32_t i = 0; i < 64u; ++i) packets += rr(LIST_USED + i * 4u) != 0u;
        g_pictures[n].packets = packets;
        for (uint32_t i = 0; i < 64u; ++i) wr(LIST_USED + i * 4u, 0u);
        wr(0x800E8000u, rr(0x800E8000u) + 1u); /* drawing changes a timer */
        wr(LEVEL_START + 0x30u, rr(LEVEL_START + 0x30u) + 1u);
        wr(0x80102000u, rr(0x80102000u) + 1u); /* and the disc interrupt writes the next frame */
        return 1u;
    }
    case 0x800D8A0Cu: CHECK(a0 == SCENE_CAMERA + 0x64u, "room of the camera"); return a1 + 100u;
    case 0x80019DA0u: CHECK(a0 == SCENE_CAMERA && a1 == SCENE_CAMERA + 0x20u, "screen matrix"); wh(a1, rh(a0)); return 0u;
    case 0x800403CCu:
        CHECK(a0 == DUKE && a1 == MATRICES, "Duke's limbs");
        wh(MATRICES + 32u, (uint16_t)rr(SKELETON + 72u + 40u + 4u));
        wr(DUKE + 16u, 0x5555u);
        return 0u;
    default: return 0u;
    }
}

static void turn_limb(uint32_t address, double degrees, int negative)
{
    const double half = degrees * 3.14159265358979323846 / 360.0, sign = negative ? -4096.0 : 4096.0;
    wr(address, (uint32_t)(int32_t)lrint(cos(half) * sign));
    wr(address + 4u, (uint32_t)(int32_t)lrint(sin(half) * sign));
}

static void start_scene(void)
{
    start(1u);
    (void)g_command("clear", NULL, 0);
    g_in_scene = 1; g_picture_count = 0; g_scene_frame = 0; g_scene_late = 0; g_scene_ready = 0; g_scene_begin = g_field;
    wr(0x800729B8u, 1u);
    wr(0x8010A978u, TYPES); wr(0x8010A97Cu, RECORDS);
    wh(TYPES + 1u * 2u, 0x100u); wh(TYPES + 5u * 2u, 0x200u); wh(TYPES + 9u * 2u, 0x300u);
    wr(RECORDS + 0x100u, 1u); wr(RECORDS + 0x200u, 3u); wr(RECORDS + 0x300u, 2u);
    wr(CAST + 128u * 4u, DUKE); wr(CAST + 200u * 4u, GUARD); wr(CAST + 255u * 4u, BOX);
    wh(DUKE + 0x2Cu, 1u); wh(GUARD + 0x2Cu, 5u); wh(BOX + 0x2Cu, 9u);
    wr(DUKE + 60u, SKELETON); wr(GUARD + 60u, GUARD_SKELETON); wr(BOX + 60u, BOX_SKELETON);
    wr(DUKE + 56u, MATRICES);
    wr(SKELETON, 0xAB02u); wr(GUARD_SKELETON, 1u); wr(BOX_SKELETON, 1u);
    wr(SKELETON + 72u, 4096u);
}

/* One pass of the scene loop. Every value moves by the same amount per scene frame. */
static void scene_update(void)
{
    const int n = g_scene_frame++;
    const uint32_t due = g_scene_begin + (uint32_t)(n * 16 / 5) + (uint32_t)g_scene_late;
    while ((int32_t)(g_field - due) < 0) ++g_field;
    g_ram[at(0x800702B0u)] = (uint8_t)g_scene_ready;
    const uint16_t ring = rh(0x80072986u);
    (void)call(0x800AFFFCu, 0x800B0A00u, 0, 0, 0, 0);
    wr(SCENE_CAMERA + 0x64u, (uint32_t)(n * 1024)); wr(SCENE_CAMERA + 0x90u, (uint32_t)n);
    wh(SCENE_CAMERA, (uint16_t)(4096 - n * 32)); wh(SCENE_CAMERA + 0x20u, (uint16_t)(4096 - n * 32));
    wr(DUKE + 4u, (uint32_t)(n * -512)); wh(DUKE + 0x1Cu, (uint16_t)((n * 256) & 4095)); wr(BOX + 12u, (uint32_t)(n * 256));
    turn_limb(SKELETON + 72u + 40u, n * 10.0, n & 1);
    turn_limb(GUARD_SKELETON + 72u, n * -8.0, 0);
    wr(BOX_SKELETON + 72u, 4096u); wr(BOX_SKELETON + 76u, (uint32_t)((n & 1) * 1000));
    wh(MATRICES + 32u, (uint16_t)rr(SKELETON + 72u + 40u + 4u));
    wr(DUKE + 16u, (uint32_t)n);
    wr(PACKETS, 0x03000000u); wr(PACKETS + 4u, 0x1234u); add_packet(40u, PACKETS); /* the subtitle */
    wr(0x80108F10u, PACKETS + 0x100u); wr(0x80108F18u, PACKETS + 0x10000u);
    memcpy(g_after_logic, g_ram, sizeof g_ram);
    if (call(0x8004BB28u, 0x800B0A3Cu, SCENE_CAMERA, 0, 0, 0)) {
        (void)call(0x80053B38u, 0x800B0A4Cu, 0, 0, 0, 0);
        (void)call(0x80026884u, 0x800B0A54u, SCENE_CAMERA, 0, 0, 0);
    }
    (void)call(0x8004BF68u, 0x800B0A5Cu, 0, 0, 0, 0);
    (void)call(0x80053BC4u, 0x800B0A84u, 1, 0, 0, 0);
    /* A load brings 12. */
    CHECK(rh(0x80072986u) == (((g_load_in_flip ? 12u : ring) + 1u) & 31u), "one time step per scene frame");
}

static void test_scene_rhythm(void)
{
    start_scene();
    uint32_t steps = 0;
    for (int i = 0; i < 101; ++i) {
        scene_update();
        if (i) steps += rr(0x80072988u);
        g_pictures[g_picture_count - 1].field = g_field;
        CHECK(g_flip_gate == 0, "scene flips run at normal speed");
        /* What the drawing changed once stays once, whatever number of pictures. */
        CHECK(rr(0x800E8000u) == (uint32_t)(i + 1) && rr(LEVEL_START + 0x30u) == (uint32_t)(i + 1), "extra drawing undone");
        CHECK(rr(SCENE_CAMERA + 0x64u) == word_in(g_after_logic, SCENE_CAMERA + 0x64u) &&
              rr(SCENE_CAMERA + 0x90u) == word_in(g_after_logic, SCENE_CAMERA + 0x90u) &&
              rr(DUKE + 4u) == word_in(g_after_logic, DUKE + 4u) && rh(DUKE + 0x1Cu) == half_in(g_after_logic, DUKE + 0x1Cu) &&
              rr(DUKE + 16u) == word_in(g_after_logic, DUKE + 16u) &&
              rh(MATRICES + 32u) == half_in(g_after_logic, MATRICES + 32u) &&
              !memcmp(g_ram + at(SKELETON), g_after_logic + at(SKELETON), 0x200u) &&
              !memcmp(g_ram + at(GUARD_SKELETON), g_after_logic + at(GUARD_SKELETON), 0x200u), "blend undone after the scene picture");
    }
    CHECK(rr(0x80102000u) == (uint32_t)g_picture_count, "the disc's buffers are left alone");
    /* 100 frames of 3.2 fields: a picture for every field. */
    CHECK(g_picture_count >= 318 && g_picture_count <= 322, "a picture per field");
    CHECK(g_field - g_scene_begin >= 318u && g_field - g_scene_begin <= 326u, "scene keeps its length");
    CHECK(steps >= 5u * 316u && steps <= 5u * 326u, "game time keeps its length");
    CHECK(s_scene_updates == 101u && s_scene_pictures == (uint64_t)g_picture_count - 101u && !s_scene_cuts, "scene counters");
    CHECK(s_scene_fields[1] >= 310u && !s_scene_fields[0], "one field per picture");
    int extras = 0;
    for (int i = 8; i < g_picture_count; ++i) {
        const int32_t moved = g_pictures[i].camera - g_pictures[i - 1].camera;
        CHECK(moved >= 280 && moved <= 361, "even camera steps");
        const double where = g_pictures[i].camera / 1024.0;
        CHECK(fabs(g_pictures[i].duke + where * 512.0) <= 2.0 && fabs(g_pictures[i].box - where * 256.0) <= 2.0, "actors move with the camera");
        CHECK(fabs(remainder(g_pictures[i].angle - where * 256.0, 4096.0)) <= 2.0, "angle, also over a full turn");
        CHECK(fabs((int16_t)g_pictures[i].matrix - (4096.0 - where * 32.0)) <= 2.0 && g_pictures[i].screen == g_pictures[i].matrix, "camera matrices");
        const double limb = 2.0 * atan2(g_pictures[i].limb[1], g_pictures[i].limb[0]) * 180.0 / 3.14159265358979323846;
        CHECK(fabs(remainder(limb - where * 10.0, 360.0)) < 0.3, "Duke's limb, shorter way");
        const double guard = 2.0 * atan2(g_pictures[i].guard_limb[1], g_pictures[i].guard_limb[0]) * 180.0 / 3.14159265358979323846;
        CHECK(fabs(remainder(guard + where * 8.0, 360.0)) < 0.3, "guard's limb");
        CHECK(g_pictures[i].limb_matrix == (uint16_t)g_pictures[i].limb[1], "Duke's limb matrices belong to the picture");
        CHECK(g_pictures[i].box_limb % 1000 == 0, "an object has no limbs");
        CHECK(g_pictures[i].room >= 100u, "room of the blended camera");
        CHECK(g_pictures[i].packets == 1, "subtitle in every picture");
        CHECK(g_pictures[i].gate && g_pictures[i].gpu == 64, "scene pictures drawn fast");
        extras += !g_pictures[i].step && !g_pictures[i].seconds;
    }
    CHECK(extras > 200 && extras < g_picture_count - 80, "no time passes in extra pictures only");

    /* Play begins: the loop's own Draw ends the scene. */
    g_in_scene = 0;
    wr(0x80108F1Cu, LEVEL_START);
    update();
    CHECK(!s_scene && !s_scene_pending && s_have_prev, "play follows the scene");
}

static void test_scene_late_disc(void)
{
    start_scene();
    uint64_t at_start = 0;
    for (int i = 0; i < 40; ++i) {
        if (i == 20) g_scene_late = 4; /* the disc is late once and stays behind */
        scene_update();
        const uint64_t slow = s_scene_fields[2] + s_scene_fields[3] + s_scene_fields[4] + s_scene_fields[5] + s_scene_fields[6];
        /* Only the first frames have no reserve yet. */
        if (i == 7) at_start = slow;
        if (i == 19) CHECK(slow == at_start && slow <= 3u, "even before the wait");
        if (i == 39) CHECK(slow == at_start + 1u, "one wait gives one late picture");
    }
    for (int i = 8; i < g_picture_count; ++i) {
        const int32_t moved = g_pictures[i].camera - g_pictures[i - 1].camera;
        CHECK(moved >= 0 && moved <= 1024, "never backwards");
    }
}

/* The disc is ahead all the time: the pictures go a little faster, until the scene has caught up. */
static void test_scene_catches_up(void)
{
    start_scene();
    for (int i = 0; i < 10; ++i) scene_update();
    g_scene_ready = 1;
    scene_update();
    const int first = g_picture_count;
    scene_update();
    CHECK(g_picture_count > first + 1, "pictures while catching up");
    for (int i = first + 1; i < g_picture_count; ++i)
        CHECK(g_pictures[i].camera - g_pictures[i - 1].camera >= 358, "an eighth faster");
    g_in_scene = 0;
}

static void test_scene_cut(void)
{
    for (int way = 0; way < 3; ++way) {
        start_scene();
        for (int i = 0; i < 6; ++i) scene_update();
        const int before = g_picture_count;
        if (way == 0) g_scene_frame += 40;         /* the camera jumps */
        if (way == 1) wh(SCENE_CAMERA + 16u, 1401u); /* or turns at once */
        if (way == 2) wh(SCENE_CAMERA + 16u, 1400u); /* a fast turn is no cut */
        if (way == 0) g_scene_begin -= 128u;
        scene_update();
        CHECK(s_scene_cuts == (way < 2), "cut counter");
        for (int i = before; i < g_picture_count; ++i)
            CHECK((g_pictures[i].camera == (g_scene_frame - 1) * 1024) == (way < 2), "a cut shows the new view at once");
    }
}

static void test_scene_ends(void)
{
    char reply[1024];
    /* Original keeps the game's own loop. */
    start_scene();
    g_original = 1; (void)g_changed("frame_rate", "original");
    g_plugin_writes = 0;
    for (int i = 0; i < 5; ++i) scene_update();
    CHECK(g_picture_count == 5 && !g_plugin_writes && !g_gate && g_gpu == 1u, "original scene untouched");
    /* The debug switch in the middle. */
    start_scene();
    for (int i = 0; i < 5; ++i) scene_update();
    (void)g_command("off", reply, (int)sizeof reply);
    int before = g_picture_count;
    scene_update();
    CHECK(g_picture_count == before + 1 && !s_scene && !g_gate, "switched off in a scene");
    /* A savestate load while a scene picture is flipped. */
    start_scene();
    for (int i = 0; i < 5; ++i) scene_update();
    g_load_in_flip = 1;
    before = g_picture_count;
    scene_update();
    g_load_in_flip = 0;
    CHECK(!s_scene && !s_nested && !g_gate, "a load ends the scene");
    CHECK(g_picture_count == before + 2, "no more pictures after the load");
    for (int i = 0; i < 4; ++i) scene_update();
    CHECK(s_scene, "and the loaded scene runs again");
    /* Another flip, such as a page, ends it. */
    (void)call(0x80053BC4u, 0x800A6BF8u, 1, 0, 0, 0);
    CHECK(!s_scene && !g_gate, "a flip from elsewhere ends the scene");
    /* The world drawn from elsewhere is not a scene. */
    g_picture_count = 0;
    (void)call(0x8004BB28u, 0x800CB000u, SCENE_CAMERA, 0, 0, 0);
    CHECK(g_picture_count == 1 && !s_scene, "world of the normal loop");
    /* A new level. */
    start_scene();
    for (int i = 0; i < 3; ++i) scene_update();
    wr(0x8006E1A4u, 2u);
    before = g_picture_count;
    scene_update();
    CHECK(g_picture_count == before + 1, "no picture between two levels");
    g_in_scene = 0;
}

static void test_scene_bad_data(void)
{
    static const uint32_t bad[] = {0u, 3u, 0x801FFFF0u, 0x90000000u, 0x80170001u, 0xFFFFFFFFu};
    for (unsigned i = 0; i < 6u; ++i) {
        start_scene();
        scene_update();
        wr(DUKE + 60u, bad[i]); wr(GUARD + 60u, bad[i]); wr(CAST + 255u * 4u, bad[i]); wr(CAST + 130u * 4u, bad[i]);
        for (int k = 0; k < 4; ++k) scene_update();
        CHECK(s_scene, "bad pointers are left out");
        start_scene();
        scene_update();
        wr(SKELETON, 200u); wr(0x8010A978u, bad[i]);
        for (int k = 0; k < 4; ++k) scene_update();
        CHECK(s_scene, "bad counts are left out");
    }
    g_in_scene = 0;
}

int main(void)
{
    static const uint32_t hooks[] = {0x800CAC94u, 0x80053BC4u, 0x8004BB28u, 0x800AFFFCu, 0x80055564u,
                                     0x8005A124u, 0x80057898u, 0x80057ED0u, 0x80028CCCu};
    CHECK(g_hook_count == 9, "number of hooks");
    for (int i = 0; i < 9; ++i) CHECK(g_hooks[i].address == hooks[i], "hook address");
    test_calculations(); test_blend(); test_game_state(); test_rhythm(); test_long_wait(); test_order_and_texts(); test_logic_packets();
    test_no_extra_picture(); test_jumps_and_lists(); test_filters(); test_original();
    test_interrupted_flips(); test_object_bounds(); test_death_in_draw(); test_beams_in_draw(); test_reply_capacity();
    test_scene_rhythm();
    test_scene_late_disc();
    test_scene_catches_up();
    test_scene_cut();
    test_scene_ends();
    test_scene_bad_data();
    printf("%d checks, %d failed\n", g_checks, g_failures);
    return g_failures != 0;
}
