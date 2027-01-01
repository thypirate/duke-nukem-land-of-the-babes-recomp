/* Tests src/dnlb_climb.c with a made-up player, camera and draw list. No disc is needed. */
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cpu_state.h"
#include "mod_plugins.h"

#define RAM_BYTES (2u * 1024u * 1024u)
#define PLAYER_1 0x800E9D00u
#define PLAYER_2 (PLAYER_1 + 0x96Cu)
#define MONSTER 0x801A0000u
#define CAMERA 0x8010A6B8u
#define STACK 0x801FF000u
#define LIMB_RETURN 0x80023104u
#define FORWARD 128u

static uint8_t g_ram[RAM_BYTES];
static CPUState g_cpu;
static PSXModFunctionEntryCallback g_draw, g_link;
static PSXModCommandFn g_command;
static PSXModActivationCallback g_activation, g_reset, g_savestate;
static PSXModOptionChangedCallback g_option_changed;
static int g_original, g_environment = -1;
static unsigned g_checks, g_failures;

#define CHECK(condition, ...) do { \
    ++g_checks; \
    if (!(condition) && ++g_failures <= 30u) { \
        fprintf(stderr, "FAIL line %d: ", __LINE__); \
        fprintf(stderr, __VA_ARGS__); \
        fputc('\n', stderr); \
    } \
} while (0)

uint16_t psx_mod_read_half(uint32_t address)
{
    const uint32_t i = address & (RAM_BYTES - 1u);
    return (uint16_t)(g_ram[i] | g_ram[i + 1u] << 8);
}

uint32_t psx_mod_read_word(uint32_t address)
{
    return psx_mod_read_half(address) | (uint32_t)psx_mod_read_half(address + 2u) << 16;
}

static void set_half(uint32_t address, uint32_t value)
{
    const uint32_t i = address & (RAM_BYTES - 1u);
    g_ram[i] = (uint8_t)value;
    g_ram[i + 1u] = (uint8_t)(value >> 8);
}

static void set_word(uint32_t address, uint32_t value)
{
    set_half(address, value & 0xFFFFu);
    set_half(address + 2u, value >> 16);
}

static void check_id(const char* id) { CHECK(!strcmp(id, "dnlb.climb"), "plugin id %s", id); }

int psx_mod_register_command(const char* name, PSXModCommandFn call)
{
    CHECK(!strcmp(name, "dnlb_climb"), "command name %s", name);
    g_command = call;
    return 1;
}

int psx_mod_register_activation_plugin(const char* id, PSXModActivationCallback call)
{
    check_id(id);
    g_activation = call;
    return 1;
}

int psx_mod_register_session_reset_plugin(const char* id, PSXModActivationCallback call)
{
    check_id(id);
    g_reset = call;
    return 1;
}

int psx_mod_register_savestate_plugin(const char* id, PSXModActivationCallback call)
{
    check_id(id);
    g_savestate = call;
    return 1;
}

int psx_mod_register_option_changed_plugin(const char* id, PSXModOptionChangedCallback call)
{
    check_id(id);
    g_option_changed = call;
    return 1;
}

int psx_mod_register_function_entry_plugin(const char* id, uint32_t address, PSXModFunctionEntryCallback call)
{
    check_id(id);
    if (address == 0x80010000u) g_draw = call;
    else if (address == 0x8001070Cu) g_link = call;
    else CHECK(0, "hook at %08X", (unsigned)address);
    return 1;
}

int psx_mod_option_is(const char* option, const char* value)
{
    CHECK(!strcmp(option, "mode"), "option %s", option);
    return g_original && !strcmp(value, "original");
}

int psx_mod_option_bool(int choice, const char* name)
{
    CHECK(!strcmp(name, "DNLB_CLIMB"), "environment name %s", name);
    return g_environment >= 0 ? g_environment : choice;
}

#include "../src/dnlb_climb.c"

static void place(uint32_t record, int32_t x, int32_t z, unsigned yaw)
{
    set_word(record + 4u, (uint32_t)x);
    set_word(record + 12u, (uint32_t)z);
    set_half(record + 0x1Cu, yaw);
}

static void camera_at(int32_t x, int32_t z)
{
    set_word(CAMERA + 0x14u, (uint32_t)x);
    set_word(CAMERA + 0x1Cu, (uint32_t)z);
}

static void reset_test(void)
{
    memset(g_ram, 0, sizeof g_ram);
    memset(&g_cpu, 0, sizeof g_cpu);
    g_original = 0;
    g_environment = -1;
    set_half(PLAYER_1 + 0x17Cu, 0xFFFFu);
    set_half(PLAYER_2 + 0x17Cu, 0xFFFFu);
    set_half(MONSTER + 0x17Cu, 2u);
    set_word(STACK + 248u, CAMERA);
    place(PLAYER_1, -9000, 1209, 2048u); /* he faces a fence towards smaller z, the camera is behind him */
    place(PLAYER_2, -9000, 1209, 2048u);
    place(MONSTER, -9000, 1209, 2048u);
    camera_at(-9000, 3700);
    g_reset();
    g_activation();
}

/* Draws one model of two polygons and returns how far they went forward, or -1 if the two differ. */
static int draw(uint32_t record, uint32_t return_address)
{
    g_cpu.gpr[20] = record;
    g_cpu.gpr[29] = STACK;
    g_cpu.gpr[31] = return_address;
    g_draw(&g_cpu, 0x80010000u);
    int moved[2];
    for (int i = 0; i < 2; ++i) {
        /* The renderer uses the registers for its own values by now. */
        g_cpu.gpr[20] = g_cpu.gpr[29] = g_cpu.gpr[31] = 0xDEADBEEFu;
        g_cpu.gpr[21] = 1000u + (uint32_t)i;
        g_link(&g_cpu, 0x8001070Cu);
        moved[i] = (int)(1000u + (uint32_t)i - g_cpu.gpr[21]);
    }
    return moved[0] == moved[1] ? moved[0] : -1;
}

static void hold(uint32_t record, int on) { set_half(record + 0x17Cu, on ? 2u : 0xFFFFu); }

static void test_registered(void)
{
    CHECK(g_draw && g_link && g_command && g_activation && g_reset && g_savestate && g_option_changed, "hook missing");
}

static void test_only_while_holding_on(void)
{
    reset_test();
    CHECK(draw(PLAYER_1, LIMB_RETURN) == 0, "moved on the ground");
    hold(PLAYER_1, 1);
    CHECK(draw(PLAYER_1, LIMB_RETURN) == (int)FORWARD, "not moved on the fence");
    CHECK(draw(PLAYER_2, LIMB_RETURN) == 0, "player 2 is on the ground");
    hold(PLAYER_2, 1);
    CHECK(draw(PLAYER_2, LIMB_RETURN) == (int)FORWARD, "player 2 not moved");
    hold(PLAYER_1, 0);
    CHECK(draw(PLAYER_1, LIMB_RETURN) == 0, "moved after he let go");
}

static void test_nothing_else_moves(void)
{
    reset_test();
    hold(PLAYER_1, 1);
    CHECK(draw(MONSTER, LIMB_RETURN) == 0, "a monster moved");
    CHECK(draw(PLAYER_1 + 4u, LIMB_RETURN) == 0, "a record between the players moved");
    CHECK(draw(PLAYER_2 + 0x96Cu, LIMB_RETURN) == 0, "a third player moved");
    CHECK(draw(PLAYER_1, 0x80026FFCu) == 0, "an object moved");
    CHECK(draw(PLAYER_1, LIMB_RETURN) == (int)FORWARD, "limb");
    CHECK(draw(MONSTER, 0x80027C94u) == 0, "the object after a limb moved");
}

/* Against the true angle between view and face, for a full circle of each. */
static void test_side_of_the_fence(void)
{
    const double turn = 6.283185307179586 / 4096.0;
    reset_test();
    hold(PLAYER_1, 1);
    for (unsigned yaw = 0; yaw < 4096u; yaw += 37u) {
        for (unsigned view = 0; view < 4096u; view += 61u) {
            const double part = cos(((double)yaw - view) * turn);
            if (fabs(part) < .06) continue; /* edge-on the fence covers nothing */
            place(PLAYER_1, -9000, 1209, yaw);
            camera_at(-9000 - (int32_t)(2500.0 * sin(view * turn)), 1209 - (int32_t)(2500.0 * cos(view * turn)));
            CHECK(draw(PLAYER_1, LIMB_RETURN) == (part > 0 ? (int)FORWARD : 0), "yaw %u view %u", yaw, view);
        }
    }
}

static void test_far_places(void)
{
    reset_test();
    hold(PLAYER_1, 1);
    place(PLAYER_1, 2000000000, 2000000000, 0u);
    camera_at(2000000000, 1999990000);
    CHECK(draw(PLAYER_1, LIMB_RETURN) == (int)FORWARD, "large values");
    place(PLAYER_1, 2000000000, 2000000000, 0xF000u);
    CHECK(draw(PLAYER_1, LIMB_RETURN) == (int)FORWARD, "yaw with high bits");
}

static void test_original_and_switching(void)
{
    reset_test();
    hold(PLAYER_1, 1);
    g_original = 1;
    CHECK(g_option_changed("mode", "original") == 1, "option result");
    CHECK(draw(PLAYER_1, LIMB_RETURN) == 0, "Original moved");
    g_original = 0;
    g_option_changed("mode", "front");
    CHECK(draw(PLAYER_1, LIMB_RETURN) == (int)FORWARD, "switched on again");
    g_environment = 0;
    g_activation();
    CHECK(draw(PLAYER_1, LIMB_RETURN) == 0, "environment off");
}

static void test_load_and_reset_inside(void)
{
    for (int reset = 0; reset < 2; ++reset) {
        reset_test();
        hold(PLAYER_1, 1);
        draw(PLAYER_1, LIMB_RETURN);
        if (reset) g_reset();
        else g_savestate();
        g_cpu.gpr[21] = 500u;
        g_link(&g_cpu, 0x8001070Cu);
        CHECK(g_cpu.gpr[21] == 500u, "a model was still open, reset %d", reset);
        CHECK((draw(PLAYER_1, LIMB_RETURN) != 0) == !reset, "after reset %d", reset);
    }
}

static void test_debug_reply(void)
{
    char reply[256];
    reset_test();
    hold(PLAYER_1, 1);
    draw(PLAYER_1, LIMB_RETURN);
    const int used = g_command(NULL, reply, (int)sizeof reply);
    CHECK(used == (int)strlen(reply) && !strcmp(reply, "{\"on\":1,\"limbs\":1,\"packets\":2}"), "reply %s", reply);
    g_command("0", reply, (int)sizeof reply);
    CHECK(draw(PLAYER_1, LIMB_RETURN) == 0, "command 0");
    g_command("1", reply, (int)sizeof reply);
    CHECK(draw(PLAYER_1, LIMB_RETURN) == (int)FORWARD, "command 1");
    CHECK(g_command(NULL, reply, 5) == 2 && !strcmp(reply, "{}"), "short reply %s", reply);
    CHECK(g_command(NULL, reply, 1) == 0 && !reply[0], "one byte");
    CHECK(g_command(NULL, NULL, 0) == 0, "no buffer");
}

int main(void)
{
    test_registered();
    test_only_while_holding_on();
    test_nothing_else_moves();
    test_side_of_the_fence();
    test_far_places();
    test_original_and_switching();
    test_load_and_reset_inside();
    test_debug_reply();
    if (g_failures) {
        fprintf(stderr, "%u failures in %u checks\n", g_failures, g_checks);
        return 1;
    }
    printf("PASS: %u checks\n", g_checks);
    return 0;
}
