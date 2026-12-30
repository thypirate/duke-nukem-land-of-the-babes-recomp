#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cpu_state.h"
#include "mod_plugins.h"

#define DNLB_RAM_BYTES (2u * 1024u * 1024u)

static uint8_t g_ram[DNLB_RAM_BYTES];
static CPUState g_cpu;
static struct {
    uint32_t address;
    uint32_t word;
    PSXModFunctionEntryCallback call;
} g_hooks[8];
static unsigned g_hook_count;
static PSXModCommandFn g_command;
static PSXModActivationCallback g_activation;
static PSXModActivationCallback g_reset;
static PSXModActivationCallback g_savestate;
static PSXModOptionChangedCallback g_option_changed;
static int g_original;
static int g_environment = -1;
static const char* g_speed = "normal";
static int g_invert_x;
static int g_invert_y;
static int g_original_aim;
static unsigned g_checks;
static unsigned g_failures;
static unsigned g_reads;
static unsigned g_writes;

#define CHECK(condition, ...) do { \
    ++g_checks; \
    if (!(condition)) { \
        if (++g_failures <= 30u) { \
            fprintf(stderr, "FAIL line %d: ", __LINE__); \
            fprintf(stderr, __VA_ARGS__); \
            fputc('\n', stderr); \
        } \
    } \
} while (0)

static uint32_t ram_address(uint32_t address)
{
    return address & (DNLB_RAM_BYTES - 1u);
}

static uint8_t ram_byte(uint32_t address)
{
    ++g_reads;
    return g_ram[ram_address(address)];
}

static uint16_t ram_half(uint32_t address)
{
    ++g_reads;
    const uint32_t index = ram_address(address);
    return (uint16_t)((uint16_t)g_ram[index] | ((uint16_t)g_ram[index + 1u] << 8));
}

static uint32_t ram_word(uint32_t address)
{
    ++g_reads;
    const uint32_t index = ram_address(address);
    return (uint32_t)g_ram[index] | ((uint32_t)g_ram[index + 1u] << 8) |
           ((uint32_t)g_ram[index + 2u] << 16) | ((uint32_t)g_ram[index + 3u] << 24);
}

static void ram_write_byte(uint32_t address, uint8_t value)
{
    ++g_writes;
    g_ram[ram_address(address)] = value;
}

static void ram_write_half(uint32_t address, uint16_t value)
{
    ++g_writes;
    const uint32_t index = ram_address(address);
    g_ram[index] = (uint8_t)value;
    g_ram[index + 1u] = (uint8_t)(value >> 8);
}

static void ram_write_word(uint32_t address, uint32_t value)
{
    ++g_writes;
    const uint32_t index = ram_address(address);
    g_ram[index] = (uint8_t)value;
    g_ram[index + 1u] = (uint8_t)(value >> 8);
    g_ram[index + 2u] = (uint8_t)(value >> 16);
    g_ram[index + 3u] = (uint8_t)(value >> 24);
}

uint8_t psx_mod_read_byte(uint32_t address) { return ram_byte(address); }
uint16_t psx_mod_read_half(uint32_t address) { return ram_half(address); }
uint32_t psx_mod_read_word(uint32_t address) { return ram_word(address); }
void psx_mod_write_byte(uint32_t address, uint8_t value) { ram_write_byte(address, value); }
void psx_mod_write_half(uint32_t address, uint16_t value) { ram_write_half(address, value); }
void psx_mod_write_word(uint32_t address, uint32_t value) { ram_write_word(address, value); }

int psx_mod_register_command(const char* name, PSXModCommandFn call)
{
    CHECK(!strcmp(name, "dnlb_camera"), "command name %s", name);
    g_command = call;
    return 1;
}

int psx_mod_register_activation_plugin(const char* id, PSXModActivationCallback call)
{
    CHECK(!strcmp(id, "dnlb.camera"), "activation id %s", id);
    g_activation = call;
    return 1;
}

int psx_mod_register_session_reset_plugin(const char* id, PSXModActivationCallback call)
{
    CHECK(!strcmp(id, "dnlb.camera"), "reset id %s", id);
    g_reset = call;
    return 1;
}

int psx_mod_register_savestate_plugin(const char* id, PSXModActivationCallback call)
{
    CHECK(!strcmp(id, "dnlb.camera"), "savestate id %s", id);
    g_savestate = call;
    return 1;
}

int psx_mod_register_option_changed_plugin(const char* id, PSXModOptionChangedCallback call)
{
    CHECK(!strcmp(id, "dnlb.camera"), "option id %s", id);
    g_option_changed = call;
    return 1;
}

int psx_mod_register_function_entry_plugin(const char* id, uint32_t address,
                                           PSXModFunctionEntryCallback call)
{
    CHECK(!strcmp(id, "dnlb.camera"), "entry id %s", id);
    g_hooks[g_hook_count].address = address;
    g_hooks[g_hook_count].word = 0u;
    g_hooks[g_hook_count].call = call;
    ++g_hook_count;
    return 1;
}

int psx_mod_register_instruction_plugin(const char* id, uint32_t address,
                                        uint32_t word, PSXModFunctionEntryCallback call)
{
    CHECK(!strcmp(id, "dnlb.camera"), "instruction id %s", id);
    g_hooks[g_hook_count].address = address;
    g_hooks[g_hook_count].word = word;
    g_hooks[g_hook_count].call = call;
    ++g_hook_count;
    return 1;
}

int psx_mod_option_is(const char* option, const char* value)
{
    if (!strcmp(option, "mode")) return g_original && !strcmp(value, "original");
    if (!strcmp(option, "aim_view")) return g_original_aim && !strcmp(value, "original");
    if (!strcmp(option, "speed")) return !strcmp(g_speed, value);
    if (!strcmp(option, "invert_x")) return g_invert_x && !strcmp(value, "true");
    if (!strcmp(option, "invert_y")) return g_invert_y && !strcmp(value, "true");
    return 0;
}

int psx_mod_option_bool(int choice, const char* name)
{
    CHECK(!strcmp(name, "DNLB_CAMERA"), "environment name %s", name);
    return g_environment >= 0 ? g_environment : choice;
}

#include "../src/dnlb_camera.c"

static const uint32_t PLAYER0 = 0x800E9D00u;
static const uint32_t PLAYER1 = 0x800E9D00u + 0x96Cu;
static const uint32_t PAD0 = 0x80108FE0u;
static const uint32_t PAD1 = 0x80108FE0u + 0x54u;
static const uint32_t CAMERA_START = 0x8004E394u;
static const uint32_t CAMERA_END = 0x8004EA30u;
static const uint32_t CAMERA0 = 0x8010A6B8u;
static const uint32_t NEAR_TEST = 0x80022CE0u;
static const uint32_t MARK_TEST = 0x80022D70u;
static const uint32_t END_WORD = 0x8FBF00B0u;

static void reset_test(void)
{
    g_original = 0;
    g_environment = -1;
    g_speed = "normal";
    g_invert_x = 0;
    g_invert_y = 0;
    g_original_aim = 0;
    g_reads = 0u;
    g_writes = 0u;
    memset(g_ram, 0, sizeof g_ram);
    g_reset();
    g_activation();
    g_cpu.gpr[4] = CAMERA0;
    g_cpu.gpr[5] = PLAYER0;
    g_cpu.gpr[6] = 0x12345678u;
    g_cpu.gpr[7] = 0x87654321u;
}

static void set_stick(unsigned player, int x, int y)
{
    const uint32_t pad = player == 0u ? PAD0 : PAD1;
    ram_write_word(pad + 17u * 4u, (uint32_t)(int32_t)x);
    ram_write_word(pad + 18u * 4u, (uint32_t)(int32_t)y);
}

static void set_player(unsigned player, uint16_t yaw, uint16_t pitch, uint8_t mode)
{
    const uint32_t record = player == 0u ? PLAYER0 : PLAYER1;
    ram_write_half(record + 0x890u, yaw);
    ram_write_half(record + 0x892u, pitch);
    ram_write_byte(record + 0x24Au, mode);
}

static void hook(uint32_t address)
{
    for (unsigned i = 0u; i < g_hook_count; ++i) {
        if (g_hooks[i].address == address) {
            g_hooks[i].call(&g_cpu, address);
            return;
        }
    }
    CHECK(0, "no hook at %08X", (unsigned)address);
}

static unsigned count_json(const char* name)
{
    char reply[512];
    g_command(NULL, reply, (int)sizeof reply);
    char key[32];
    snprintf(key, sizeof key, "\"%s\":", name);
    const char* at = strstr(reply, key);
    CHECK(at != NULL, "debug JSON lacks %s", name);
    return at ? (unsigned)strtoul(at + strlen(key), NULL, 10) : 0u;
}

static void test_hooks(void)
{
    CHECK(g_hook_count == 4u, "hook count %u", g_hook_count);
    CHECK(g_activation && g_reset && g_savestate && g_option_changed && g_command, "callbacks missing");
    unsigned found_start = 0u, found_end = 0u, found_near = 0u;
    for (unsigned i = 0u; i < g_hook_count; ++i) {
        found_start += g_hooks[i].address == CAMERA_START && g_hooks[i].word == 0u;
        found_end += g_hooks[i].address == CAMERA_END && g_hooks[i].word == END_WORD;
        found_near += g_hooks[i].address == MARK_TEST && g_hooks[i].word == 0x00431024u;
        found_near += g_hooks[i].address == NEAR_TEST && g_hooks[i].word == 0x2A020400u;
    }
    CHECK(found_start == 1u, "camera start hook");
    CHECK(found_end == 1u, "camera end hook");
    CHECK(found_near == 2u, "see-through hooks");
}

static void test_start_end(void)
{
    reset_test();
    set_player(0u, 32760u, 240u, 2u);
    set_stick(0u, 127, -127);
    g_cpu.gpr[5] = PLAYER0;
    const uint32_t gpr6 = g_cpu.gpr[6], gpr7 = g_cpu.gpr[7];
    hook(CAMERA_START);
    CHECK(ram_half(PLAYER0 + 0x890u) == (uint16_t)(32760u + 96u), "start yaw sum");
    CHECK(ram_half(PLAYER0 + 0x892u) == (uint16_t)(240u + 36u), "start pitch sum");
    CHECK(ram_half(PLAYER0 + 0x890u) != 32760u, "yaw changed only in call");
    CHECK(g_cpu.gpr[6] == gpr6 && g_cpu.gpr[7] == gpr7, "registers changed");
    hook(CAMERA_END);
    CHECK(ram_half(PLAYER0 + 0x890u) == 32760u, "old yaw put back");
    CHECK(ram_half(PLAYER0 + 0x892u) == 240u, "old pitch put back");

    reset_test();
    set_player(0u, 0u, 0u, 2u);
    set_stick(0u, 127, 0);
    g_cpu.gpr[5] = PLAYER0;
    hook(CAMERA_START);
    CHECK(ram_half(PLAYER0 + 0x890u) == 96u, "sum past 4096");
    hook(CAMERA_END);

    reset_test();
    set_player(0u, 65535u, 0u, 2u);
    set_stick(0u, 127, 0);
    g_cpu.gpr[5] = PLAYER0;
    hook(CAMERA_START);
    CHECK(ram_half(PLAYER0 + 0x890u) == 95u, "sum passes 65535");
    hook(CAMERA_END);
}

static void test_dead_zone(void)
{
    static const int values[] = {24, 25, -24, -25, 127, -127, 128, -128, 1000, -1000};
    static const int expected[] = {0, 1, 0, -1, 127, -127, 127, -127, 127, -127};
    reset_test();
    for (unsigned i = 0u; i < sizeof values / sizeof values[0]; ++i) {
        g_reset();
        g_activation();
        set_player(0u, 1000u, 100u, 2u);
        set_stick(0u, values[i], 0);
        g_cpu.gpr[5] = PLAYER0;
        g_reads = 0u;
        g_writes = 0u;
        hook(CAMERA_START);
        const int offset = (int)(ram_half(PLAYER0 + 0x890u) - 1000u);
        CHECK(offset == expected[i] * 96 / 127, "dead zone x %d offset %d", values[i], offset);
        hook(CAMERA_END);
    }
}

/* 25 to 127 become 1 to 127 in a straight line: 76 is the middle, 64 of 127. */
static void test_stick_line(void)
{
    static const int values[] = {24, 25, 26, 76, 126, 127}, expected[] = {0, 1, 2, 64, 125, 127};
    reset_test();
    for (unsigned i = 0u; i < 6u; ++i) {
        set_stick(1u, -values[i], values[i]);
        CHECK(stick_axis(1u, 17u) == -expected[i] && stick_axis(1u, 18u) == expected[i], "stick %d", values[i]);
    }
}

static void test_directions(void)
{
    static const struct { int x; int y; int dyaw; int dpitch; } cases[] = {
        {127, 0, 96, 0}, {-127, 0, -96, 0}, {0, -127, 0, 36},
        {0, 127, 0, -36}
    };
    reset_test();
    for (unsigned i = 0u; i < sizeof cases / sizeof cases[0]; ++i) {
        g_reset();
        g_activation();
        set_player(0u, 1000u, 100u, 2u);
        set_stick(0u, cases[i].x, cases[i].y);
        g_cpu.gpr[5] = PLAYER0;
        hook(CAMERA_START);
        CHECK((int)ram_half(PLAYER0 + 0x890u) - 1000 == cases[i].dyaw, "x direction %d", i);
        CHECK((int)ram_half(PLAYER0 + 0x892u) - 100 == cases[i].dpitch, "y direction %d", i);
        hook(CAMERA_END);
    }
    g_invert_x = 1;
    g_invert_y = 1;
    g_reset();
    g_activation();
    set_player(0u, 1000u, 100u, 2u);
    set_stick(0u, 127, 127);
    g_cpu.gpr[5] = PLAYER0;
    hook(CAMERA_START);
    CHECK((int)ram_half(PLAYER0 + 0x890u) - 1000 == -96, "invert x");
    CHECK((int)ram_half(PLAYER0 + 0x892u) - 100 == 36, "invert y");
    hook(CAMERA_END);
}

static void test_full_circle(void)
{
    for (int sign = -1; sign <= 1; sign += 2) {
        reset_test();
        set_player(0u, 1000u, 0u, 2u);
        set_stick(0u, sign * 127, 0);
        for (int i = 1; i <= 128; ++i) {
            hook(CAMERA_START);
            int yaw = ((sign * i * 96 + 2048) & 4095) - 2048;
            CHECK(ram_half(PLAYER0 + 0x890u) == (uint16_t)(1000 + yaw), "circle %d step %d", sign, i);
            hook(CAMERA_END);
        }
        CHECK(s_players[0].yaw == 0, "circle %d ends off center", sign);
    }
}

/* The view stays where the stick left it. Only the tilt goes back. */
static void test_release(void)
{
    reset_test();
    set_player(0u, 1000u, 0u, 2u);
    set_stick(0u, 127, 0);
    for (unsigned i = 0u; i < 13u; ++i) {
        hook(CAMERA_START);
        hook(CAMERA_END);
    }
    set_stick(0u, 0, 0);
    s_players[0].pitch = 200;
    for (int i = 0; i < 200; ++i) {
        hook(CAMERA_START);
        hook(CAMERA_END);
    }
    CHECK(s_players[0].yaw == 13 * 96 && s_players[0].pitch == 0, "released view %d %d",
          s_players[0].yaw, s_players[0].pitch);
    CHECK(ram_half(PLAYER0 + 0x1Cu) == 0u && ram_half(PLAYER0 + 0x24u) == 0u, "Duke turns while he stands");

    s_players[0].yaw = 0;
    g_writes = 0u;
    hook(CAMERA_START);
    hook(CAMERA_END);
    CHECK(g_writes == 0u, "back in the middle: nothing written");

    /* Seed every offset so a missed last step cannot hide behind a full-stick increment. */
    for (int rate = 2; rate <= 8; rate *= 4) {
        set_player(0, 3000, 500, rate == 2 ? 7 : 2);
        for (int yaw = -2048; yaw <= 2047; ++yaw) {
            int pitch = (yaw + 2048) % 501 - 250;
            s_players[0].yaw = yaw;
            s_players[0].pitch = pitch;
            hook(CAMERA_START);
            int dy = rate == 8 ? 0 : abs(yaw) < rate ? (yaw > 0) - (yaw < 0) : yaw / rate;
            int dp = abs(pitch) < rate ? (pitch > 0) - (pitch < 0) : pitch / rate;
            CHECK(ram_half(PLAYER0 + 0x890u) == 3000 + yaw - dy, "yaw return %d divisor %d", yaw, rate);
            CHECK(ram_half(PLAYER0 + 0x892u) == 500 + pitch - dp, "pitch return %d divisor %d", pitch, rate);
            hook(CAMERA_END);
        }
    }
}

/* What the game does between two camera calls: the follow angle takes over the heading. */
static void follow_heading(uint32_t record)
{
    ram_write_half(record + 0x890u, ram_half(record + 0x1Cu));
}

/* Duke turns into the view when he moves. The view itself stands still in the world. */
static void test_turn_into_view(void)
{
    static const int moves[][2] = {{0, -127}, {127, 0}, {-60, 40}, {0, 25}};
    for (unsigned m = 0u; m < 4u; ++m) {
        for (int yaw = -2048; yaw < 2048; yaw += 31) {
            reset_test();
            set_player(0u, 500u, 0u, 2u);
            ram_write_half(PLAYER0 + 0x1Cu, 500u);
            ram_write_half(PLAYER0 + 0x24u, 520u);
            s_players[0].yaw = yaw;
            ram_write_word(PAD0 + 19u * 4u, (uint32_t)moves[m][0]);
            ram_write_word(PAD0 + 20u * 4u, (uint32_t)moves[m][1]);
            int calls = 0, last = abs(yaw);
            for (; calls < 40; ++calls) {
                hook(CAMERA_START);
                const int view = (int16_t)(ram_half(PLAYER0 + 0x890u) - 500u - yaw);
                CHECK((view & 4095) == 0, "view moves by %d, offset %d", view, yaw);
                hook(CAMERA_END);
                const int turned = (int16_t)(ram_half(PLAYER0 + 0x1Cu) - 500u);
                const int left = abs(yaw - turned);
                CHECK(left < last || !last, "step the wrong way: %d left of %d", left, last);
                CHECK(last - left <= 1024, "turn step %d", last - left);
                last = left;
                CHECK((int16_t)(ram_half(PLAYER0 + 0x24u) - 520u) == turned, "target turns with the heading");
                follow_heading(PLAYER0);
                if (!left) break;
            }
            CHECK(!last && calls <= 9, "offset %d: %d left after %d calls", yaw, last, calls);
            hook(CAMERA_START);
            CHECK(s_players[0].yaw == 0 && s_players[0].taken == 0, "nothing left");
            hook(CAMERA_END);
        }
    }
    /* Below the dead zone he stands. */
    reset_test();
    set_player(0u, 500u, 0u, 2u);
    s_players[0].yaw = 700;
    ram_write_word(PAD0 + 19u * 4u, 24u);
    hook(CAMERA_START);
    CHECK(ram_half(PLAYER0 + 0x1Cu) == 0u && s_players[0].yaw == 700, "dead zone moves Duke");
    hook(CAMERA_END);
}

static void set_direction(uint32_t record, double heading, double height)
{
    const double k = 3.14159265358979323846 / 2048.0;
    ram_write_word(record + 0x120u, (uint32_t)(int32_t)lround(4096.0 * sin(heading * k) * cos(height * k)));
    ram_write_word(record + 0x124u, (uint32_t)(int32_t)lround(-4096.0 * sin(height * k)));
    ram_write_word(record + 0x128u, (uint32_t)(int32_t)lround(4096.0 * cos(heading * k) * cos(height * k)));
}

static void check_direction(uint32_t record, double heading, double height, double limit, const char* what)
{
    const double k = 2048.0 / 3.14159265358979323846;
    const double x = (int32_t)ram_word(record + 0x120u), y = (int32_t)ram_word(record + 0x124u);
    const double z = (int32_t)ram_word(record + 0x128u);
    const double turn = remainder(atan2(x, z) * k - heading, 4096.0);
    const double rise = atan2(-y, hypot(x, z)) * k - height;
    CHECK(fabs(turn) < limit && fabs(rise) < limit, "%s: off by %.2f %.2f", what, turn, rise);
    CHECK(fabs(sqrt(x * x + y * y + z * z) - 4096.0) < 2.0, "%s: length", what);
    for (uint32_t i = 0u; i < 3u; ++i)
        CHECK(ram_word(record + 0x140u + i * 4u) == ram_word(record + 0x120u + i * 4u), "%s: copy %u", what, (unsigned)i);
}

static void test_stick_aims(void)
{
    static const char* speeds[] = {"slow", "normal", "fast"};
    static const int turns[] = {32, 48, 64}, raises[] = {24, 36, 48};
    for (unsigned i = 0u; i < 3u; ++i) {
        for (int sign = -1; sign <= 1; sign += 2) {
            for (int invert = 0; invert < 2; ++invert) {
                reset_test();
                g_speed = speeds[i];
                g_invert_x = g_invert_y = invert;
                g_option_changed("speed", g_speed);
                set_player(0u, 700u, 0u, 1u);
                ram_write_half(PLAYER0 + 0x1Cu, 700u);
                ram_write_half(PLAYER0 + 0x24u, 700u);
                set_direction(PLAYER0, 700.0, 0.0);
                set_stick(0u, 127 * sign, 127 * sign);
                for (int n = 0; n < 10; ++n) {
                    hook(CAMERA_START);
                    hook(CAMERA_END);
                }
                const int way = invert ? -sign : sign;
                /* Stick right turns right, stick down (positive) aims down (negative height). */
                check_direction(PLAYER0, 700.0 + 10.0 * way * turns[i], -10.0 * way * raises[i], 2.0, speeds[i]);
                CHECK(ram_half(PLAYER0 + 0x1Cu) == (uint16_t)(700 + 10 * way * turns[i]) &&
                      ram_half(PLAYER0 + 0x24u) == ram_half(PLAYER0 + 0x1Cu), "body turns with the aim");
                CHECK(s_players[0].yaw == 0 && s_players[0].pitch == 0, "the view offset stays");
                for (int n = 0; n < 60; ++n) {
                    set_stick(0u, 0, 127 * sign);
                    hook(CAMERA_START);
                    hook(CAMERA_END);
                }
                check_direction(PLAYER0, 700.0 + 10.0 * way * turns[i], -900.0 * way, 8.0, "height limit");
            }
        }
    }
    /* The game's own height past the limit stays while only the side changes. */
    reset_test();
    set_player(0u, 0u, 0u, 1u);
    set_direction(PLAYER0, 0.0, 940.0);
    set_stick(0u, 127, 0);
    hook(CAMERA_START);
    hook(CAMERA_END);
    check_direction(PLAYER0, 48.0, 940.0, 3.0, "own height");

    /* No direction yet. */
    reset_test();
    set_player(0u, 0u, 0u, 1u);
    set_stick(0u, 0, 127);
    hook(CAMERA_START);
    CHECK(!ram_word(PLAYER0 + 0x120u) && !ram_word(PLAYER0 + 0x124u) && !ram_word(PLAYER0 + 0x128u), "empty direction");
    hook(CAMERA_END);

    /* The original aim view leaves the stick unused. */
    reset_test();
    g_original_aim = 1;
    g_option_changed("aim_view", "original");
    set_player(0u, 0u, 0u, 1u);
    set_direction(PLAYER0, 300.0, 0.0);
    set_stick(0u, 127, 127);
    g_writes = 0u;
    hook(CAMERA_START);
    hook(CAMERA_END);
    CHECK(g_writes == 0u, "original aim view writes");
}

/* A turned view, then the aim button: Duke aims where the player looks, in one call. */
static void test_aim_takes_view(void)
{
    for (int original = 0; original < 2; ++original) {
        for (int yaw = -2048; yaw < 2048; yaw += 97) {
            reset_test();
            g_original_aim = original;
            g_option_changed("aim_view", "");
            set_player(0u, 500u, 0u, 1u);
            ram_write_half(PLAYER0 + 0x1Cu, 500u);
            ram_write_half(PLAYER0 + 0x24u, 500u);
            set_direction(PLAYER0, 500.0, -100.0);
            s_players[0].yaw = yaw;
            hook(CAMERA_START);
            CHECK(ram_half(PLAYER0 + 0x890u) == (uint16_t)(500 + yaw), "the view stands still");
            hook(CAMERA_END);
            CHECK(ram_half(PLAYER0 + 0x1Cu) == (uint16_t)(500 + yaw), "body");
            if (yaw) check_direction(PLAYER0, 500.0 + yaw, -100.0, 2.0, "aim");
            follow_heading(PLAYER0);
            hook(CAMERA_START);
            CHECK(ram_half(PLAYER0 + 0x890u) == (uint16_t)(500 + yaw) && s_players[0].yaw == 0, "one call");
            hook(CAMERA_END);
        }
    }
}

static void test_shoulder_view(void)
{
    static const int32_t look[3] = {0, -250, 5120}, eye[3] = {300, -250, -1300};
    for (unsigned mode = 0u; mode < 11u; ++mode) {
        for (int original = 0; original < 2; ++original) {
            reset_test();
            g_original_aim = original;
            g_option_changed("aim_view", "");
            set_player(0u, 0u, 0u, (uint8_t)mode);
            for (uint32_t i = 0u; i < 0xB0u; i += 4u) ram_write_word(CAMERA0 + i, 0x1000u + i);
            hook(CAMERA_START);
            for (uint32_t i = 0u; i < 0xB0u; i += 4u) {
                uint32_t want = 0x1000u + i;
                if (mode == 1u && !original && i >= 0x84u && i < 0x90u) want = (uint32_t)look[(i - 0x84u) / 4u];
                if (mode == 1u && !original && i >= 0x94u && i < 0xA0u) want = (uint32_t)eye[(i - 0x94u) / 4u];
                CHECK(ram_word(CAMERA0 + i) == want, "mode %u: camera word %X", mode, (unsigned)i);
            }
            g_cpu.gpr[4] = 0u; /* a0 need not survive */
            hook(CAMERA_END);
            for (uint32_t i = 0u; i < 0xB0u; i += 4u)
                CHECK(ram_word(CAMERA0 + i) == 0x1000u + i, "mode %u: word %X not put back", mode, (unsigned)i);
        }
    }
    /* A load, a reset or a lost end: the old points are gone. */
    for (int way = 0; way < 3; ++way) {
        reset_test();
        set_player(0u, 0u, 0u, 1u);
        hook(CAMERA_START);
        if (way == 0) g_savestate();
        if (way == 1) g_reset();
        if (way == 2) { g_cpu.gpr[5] = 0u; hook(CAMERA_START); }
        g_writes = 0u;
        hook(CAMERA_END);
        CHECK(g_writes == 0u, "stale points, way %d", way);
    }
    /* Switched off during the call: still put back. */
    reset_test();
    set_player(0u, 0u, 0u, 1u);
    ram_write_word(CAMERA0 + 0x9Cu, 77u);
    hook(CAMERA_START);
    g_original = 1;
    g_option_changed("mode", "original");
    hook(CAMERA_END);
    CHECK(ram_word(CAMERA0 + 0x9Cu) == 77u, "points put back after switching off");
}

static void test_solid_duke(void)
{
    static const struct { int distance; int want; } cases[] = {
        {0, 0}, {299, 299}, {300, 1024}, {1023, 1024}, {1024, 1024}, {5000, 5000}, {-5, -5}};
    for (unsigned mode = 0u; mode < 11u; ++mode) {
        for (int way = 0; way < 5; ++way) {
            for (unsigned i = 0u; i < 7u; ++i) {
                reset_test();
                g_original_aim = way == 1;
                g_original = way == 2;
                g_option_changed("mode", "");
                set_player(1u, 0u, 0u, (uint8_t)mode);
                g_cpu.gpr[20] = way == 3 ? 0x80120000u : PLAYER1; /* 3: another character */
                ram_write_byte(0x80120000u + 0x24Au, (uint8_t)mode);
                if (way == 4) { /* switched off by the debug command */
                    g_command("0", NULL, 0);
                    hook(CAMERA_START);
                    hook(CAMERA_END);
                }
                g_cpu.gpr[16] = (uint32_t)cases[i].distance;
                hook(NEAR_TEST);
                const int want = mode == 1u && !way ? cases[i].want : cases[i].distance;
                CHECK((int32_t)g_cpu.gpr[16] == want, "mode %u way %d distance %d", mode, way, cases[i].distance);
                g_cpu.gpr[2] = 0x12F00102u;
                hook(MARK_TEST);
                CHECK(g_cpu.gpr[2] == (mode == 1u && !way ? 0x12D00102u : 0x12F00102u), "aim mark, mode %u way %d", mode, way);
            }
        }
    }
}

static void test_pitch(void)
{
    reset_test();
    set_player(0u, 1000u, 100u, 2u);
    set_stick(0u, 0, -127);
    for (unsigned i = 0u; i < 30u; ++i) {
        g_cpu.gpr[5] = PLAYER0;
        hook(CAMERA_START);
        CHECK(s_players[0].pitch <= 250 && s_players[0].pitch >= -250,
              "pitch limit call %d value %d", i, s_players[0].pitch);
        hook(CAMERA_END);
    }
    CHECK(s_players[0].pitch == 250, "pitch reaches limit %d", s_players[0].pitch);
    set_stick(0u, 0, 0);
    hook(CAMERA_START);
    CHECK(s_players[0].pitch < 250 && s_players[0].pitch == 219, "pitch releases first %d",
          s_players[0].pitch);
    hook(CAMERA_END);

    set_stick(0u, 0, 127);
    for (unsigned i = 0u; i < 40u; ++i) {
        hook(CAMERA_START);
        hook(CAMERA_END);
    }
    CHECK(s_players[0].pitch == -250, "lower pitch limit %d", s_players[0].pitch);
}

static void test_view_modes(void)
{
    reset_test();
    set_player(0u, 1000u, 100u, 2u);
    set_stick(0u, 127, -127);
    g_cpu.gpr[5] = PLAYER0;
    for (unsigned i = 0u; i < 12u; ++i) {
        ram_write_byte(PLAYER0 + 0x24Au, i % 2u ? 3u : 7u);
        const unsigned reads = g_reads;
        hook(CAMERA_START);
        hook(CAMERA_END);
        CHECK(g_reads > reads, "view mode read");
    }
    CHECK(s_players[0].yaw == 0 && s_players[0].pitch == 0,
          "view offsets return %d %d", s_players[0].yaw, s_players[0].pitch);
    ram_write_byte(PLAYER0 + 0x24Au, 2u);
    hook(CAMERA_START);
    CHECK(s_players[0].yaw != 0 || s_players[0].pitch != 0, "stick works after mode 2");
    hook(CAMERA_END);
}

/* The game's own angles at the ends of 16 bits. Only four bytes change, and only during the call. */
static void test_angle_limits(void)
{
    static const uint16_t values[] = {0u, 32767u, 32768u, 65535u, 4095u};
    static uint8_t before[DNLB_RAM_BYTES];
    for (unsigned i = 0u; i < 5u; ++i) {
        for (int side = -1; side <= 1; side += 2) {
            reset_test();
            for (unsigned k = 0u; k < 0x96Cu; ++k) g_ram[ram_address(PLAYER0 + k)] = (uint8_t)(k * 7u + 1u);
            set_player(0u, values[i], values[i], 2u);
            set_stick(0u, 127 * side, -127 * side);
            memcpy(before, g_ram, sizeof before);
            const CPUState cpu = g_cpu;
            hook(CAMERA_START);
            CHECK(ram_half(PLAYER0 + 0x890u) == (uint16_t)(values[i] + 96 * side), "yaw sum %u %d", i, side);
            CHECK(ram_half(PLAYER0 + 0x892u) == (uint16_t)(values[i] + 36 * side), "pitch sum %u %d", i, side);
            unsigned changed = 0u;
            for (uint32_t k = 0u; k < DNLB_RAM_BYTES; ++k)
                changed += before[k] != g_ram[k] &&
                           (k < ram_address(PLAYER0 + 0x890u) || k > ram_address(PLAYER0 + 0x893u));
            CHECK(changed == 0u, "%u other bytes changed", changed);
            hook(CAMERA_END);
            CHECK(memcmp(before, g_ram, sizeof before) == 0, "RAM as before the call");
            CHECK(memcmp(&cpu, &g_cpu, sizeof cpu) == 0, "registers untouched");
        }
    }
}

/* Cut off between start and end. */
static void test_cut_off(void)
{
    reset_test();
    set_player(0u, 1000u, 100u, 2u);
    set_stick(0u, 127, 0);
    hook(CAMERA_START);
    g_savestate();
    set_player(0u, 3000u, 300u, 2u); /* the loaded game */
    hook(CAMERA_END);
    CHECK(ram_half(PLAYER0 + 0x890u) == 3000u && ram_half(PLAYER0 + 0x892u) == 300u, "load: old angles forgotten");

    reset_test();
    set_player(0u, 1000u, 100u, 2u);
    set_stick(0u, 127, 0);
    hook(CAMERA_START);
    g_original = 1;
    g_option_changed("mode", "original");
    hook(CAMERA_END);
    CHECK(ram_half(PLAYER0 + 0x890u) == 1000u, "switched off during the call: angles still put back");
    hook(CAMERA_START);
    CHECK(ram_half(PLAYER0 + 0x890u) == 1000u, "off: camera behind Duke");
    g_original = 0;
    g_option_changed("mode", "on");
    set_stick(0u, 0, 0);
    hook(CAMERA_START);
    CHECK(ram_half(PLAYER0 + 0x890u) == 1000u, "on again: starts from the middle");
    hook(CAMERA_END);

    /* A load keeps the counts, the options and the debug switch. */
    char reply[512];
    reset_test();
    g_speed = "fast";
    g_reset();
    g_activation();
    g_speed = "slow"; /* takes effect with the option callback only */
    set_player(0u, 1000u, 100u, 2u);
    set_stick(0u, 127, 0);
    hook(CAMERA_START);
    hook(CAMERA_END);
    g_command("0", reply, (int)sizeof reply);
    g_savestate();
    hook(CAMERA_START);
    CHECK(ram_half(PLAYER0 + 0x890u) == 1000u, "debug switch survives a load");
    CHECK(count_json("calls") == 1u && count_json("put_back") == 1u && count_json("on") == 0u,
          "counts survive a load");
    g_command("1", reply, (int)sizeof reply);
    hook(CAMERA_START);
    CHECK(ram_half(PLAYER0 + 0x890u) == 1128u, "speed survives a load");
    hook(CAMERA_END);
    g_reset();
    CHECK(count_json("calls") == 0u && count_json("on") == 0u, "session reset clears the counts and switches off");
}

static void test_speeds(void)
{
    static const char* speeds[] = {"slow", "normal", "fast"};
    static const int ysteps[] = {64, 96, 128};
    static const int psteps[] = {24, 36, 48};
    for (unsigned i = 0u; i < 3u; ++i) {
        reset_test();
        g_speed = speeds[i];
        g_option_changed("speed", g_speed);
        set_player(0u, 1000u, 100u, 2u);
        set_stick(0u, 127, -127);
        g_cpu.gpr[5] = PLAYER0;
        hook(CAMERA_START);
        CHECK(s_players[0].yaw == ysteps[i], "speed %s yaw %d", speeds[i], s_players[0].yaw);
        CHECK(s_players[0].pitch == psteps[i], "speed %s pitch %d", speeds[i], s_players[0].pitch);
        hook(CAMERA_END);
    }
}

static void test_two_players(void)
{
    reset_test();
    set_player(0u, 1000u, 100u, 2u);
    set_player(1u, 2000u, (uint16_t)(-100), 2u);
    set_stick(0u, 127, 0);
    set_stick(1u, 0, 127);
    g_cpu.gpr[5] = PLAYER0;
    hook(CAMERA_START);
    hook(CAMERA_END);
    g_cpu.gpr[5] = PLAYER1;
    hook(CAMERA_START);
    CHECK(s_players[0].yaw == 96 && s_players[0].pitch == 0, "player 0 state");
    CHECK(s_players[1].yaw == 0 && s_players[1].pitch == -36, "player 1 state");
    hook(CAMERA_END);

    g_writes = 0u;
    g_cpu.gpr[5] = 0x80012345u;
    hook(CAMERA_START);
    hook(CAMERA_END);
    CHECK(g_writes == 0u, "pointer outside player records writes");
}

static void test_lifecycle(void)
{
    reset_test();
    set_player(0u, 1000u, 100u, 2u);
    set_stick(0u, 127, 0);
    g_cpu.gpr[5] = PLAYER0;
    g_writes = 0u;
    hook(CAMERA_END);
    CHECK(g_writes == 0u, "end without start writes");

    hook(CAMERA_START);
    CHECK(s_record, "first start holds");
    hook(CAMERA_START);
    CHECK(count_json("forgotten") == 1u, "start twice forgot old hold");
    hook(CAMERA_END);

    g_reset();
    CHECK(!s_record && s_players[0].yaw == 0 && s_players[0].pitch == 0,
          "session reset clears offsets");
    g_reset();
    g_activation();
    set_stick(0u, 127, 0);
    g_cpu.gpr[5] = PLAYER0;
    hook(CAMERA_START);
    CHECK(s_record, "savestate setup holds offsets");
    g_savestate();
    CHECK(!s_record && s_players[0].yaw == 0 && s_players[0].pitch == 0,
          "savestate clears offsets");

    g_speed = "fast";
    g_invert_x = 1;
    g_option_changed("speed", "fast");
    CHECK(s_players[0].yaw == 0, "option change reset not required");
}

static void test_original_and_environment(void)
{
    reset_test();
    g_original = 1;
    g_environment = -1;
    g_reset();
    g_activation();
    set_player(0u, 1000u, 100u, 2u);
    set_stick(0u, 127, -127);
    g_writes = 0u;
    g_reads = 0u;
    g_cpu.gpr[5] = PLAYER0;
    hook(CAMERA_START);
    hook(CAMERA_END);
    CHECK(g_reads == 0u && g_writes == 0u, "original mode reads or writes");

    g_original = 0;
    g_environment = 0;
    g_reset();
    g_activation();
    g_reads = 0u;
    g_writes = 0u;
    hook(CAMERA_START);
    hook(CAMERA_END);
    CHECK(g_reads == 0u && g_writes == 0u, "environment 0 reads or writes");

    g_environment = 1;
    g_reset();
    g_activation();
    set_stick(0u, 127, 0);
    hook(CAMERA_START);
    CHECK(s_players[0].yaw == 96, "environment 1 yaw %d", s_players[0].yaw);
    hook(CAMERA_END);
}

static void test_debug(void)
{
    reset_test();
    char reply[512];
    char small[16];
    CHECK(g_command(NULL, reply, (int)sizeof reply) > 0, "debug JSON missing");
    CHECK(strstr(reply, "\"on\"") && strstr(reply, "\"speed\"") &&
          strstr(reply, "\"calls\"") && strstr(reply, "\"turned_calls\"") &&
          strstr(reply, "\"put_back\"") && strstr(reply, "\"other_view_calls\"") &&
          strstr(reply, "\"forgotten\"") && strstr(reply, "\"yaw\"") &&
          strstr(reply, "\"pitch\""), "debug JSON fields");
    CHECK(reply[strlen(reply) - 1u] == '}', "debug JSON complete");
    CHECK(g_command(NULL, small, (int)sizeof small) == 2 && !strcmp(small, "{}"), "small debug JSON");
    CHECK(g_command(NULL, small, 1) == 0 || small[0] == 0, "one byte reply");
    CHECK(g_command(NULL, NULL, 0) == 0, "no reply buffer");
    g_command("clear", reply, (int)sizeof reply);
    g_command("0", reply, (int)sizeof reply);
    g_cpu.gpr[5] = PLAYER0;
    set_stick(0u, 127, 0);
    CHECK(count_json("on") == 1u, "0 waits for the game's thread");
    set_player(0u, 1000u, 100u, 2u);
    g_reads = 0u;
    g_writes = 0u;
    hook(CAMERA_START);
    CHECK(g_reads == 0u && g_writes == 0u && count_json("on") == 0u, "debug 0 switches off");
    g_command("1", reply, (int)sizeof reply);
    CHECK(count_json("on") == 0u, "the switch waits for the game's thread");
    hook(CAMERA_START);
    CHECK(count_json("on") == 1u && count_json("turned_calls") == 1u, "debug 1 switches on");
    g_command(NULL, reply, (int)sizeof reply);
    CHECK(strstr(reply, "\"yaw\":[96,0],\"pitch\":[0,0],\"aim_distance\":0}") != NULL, "offsets in the reply");
    hook(CAMERA_END);
    CHECK(count_json("put_back") == 1u, "put back counted");
    ram_write_byte(PLAYER0 + 0x24Au, 1u);
    hook(CAMERA_START);
    hook(CAMERA_END);
    CHECK(count_json("other_view_calls") == 1u, "other view counted");
    g_command("clear", reply, (int)sizeof reply);
    hook(CAMERA_END);
    CHECK(count_json("calls") == 0u && count_json("put_back") == 0u && count_json("turned_calls") == 0u &&
          count_json("other_view_calls") == 0u && count_json("forgotten") == 0u, "clear");
}

static void test_small_steps(void)
{
    static const char* speeds[] = {"slow", "normal", "fast"};
    static const int first_x[] = {26, 26, 25}, first_y[] = {29, 28, 27};
    reset_test();
    for (int i = 0; i < 3; ++i) {
        g_speed = speeds[i];
        g_option_changed("speed", g_speed);
        char reply[512], field[40];
        g_command(NULL, reply, sizeof reply);
        snprintf(field, sizeof field, "\"speed\":\"%s\"", g_speed);
        CHECK(strstr(reply, field), "wrong speed name %s", g_speed);
        for (int sign = -1; sign <= 1; sign += 2) {
            for (int axis = 0; axis < 2; ++axis) {
                int first = axis ? first_y[i] : first_x[i];
                for (int raw = 24; raw <= first; ++raw) {
                    set_player(0, 1000, 100, 2);
                    s_players[0].yaw = s_players[0].pitch = 16;
                    set_stick(0, axis ? 0 : raw * sign, axis ? raw * sign : 0);
                    hook(CAMERA_START);
                    int base = raw == 24 ? 14 : 16;
                    int step = raw == first ? sign : 0;
                    CHECK(ram_half(PLAYER0 + 0x890u) == 1000 + 16 + (axis ? 0 : step) &&
                          ram_half(PLAYER0 + 0x892u) == 100 + base - (axis ? step : 0),
                          "%s axis %d raw %d", g_speed, axis, raw * sign);
                    hook(CAMERA_END);
                }
            }
        }
    }
}

static void test_interrupted_view(void)
{
    reset_test();
    set_player(0, 1000, 100, 2);
    set_stick(0, 127, -127);
    for (int i = 0; i < 32; ++i) {
        hook(CAMERA_START);
        hook(CAMERA_END);
    }
    ram_write_byte(PLAYER0 + 0x24Au, 7);
    hook(CAMERA_START);
    CHECK(s_players[0].yaw == -512 && s_players[0].pitch == 125, "mode 7 after half circle");
    hook(CAMERA_END);
    ram_write_byte(PLAYER0 + 0x24Au, 2);
    hook(CAMERA_START);
    CHECK(s_players[0].yaw == -416 && s_players[0].pitch == 161, "stick resumes after mode 7");
    set_player(0, 3000, 300, 2);
    g_cpu.gpr[5] = PLAYER1;
    set_player(1, 2000, 200, 2);
    set_stick(1, -127, 127);
    hook(CAMERA_START);
    g_cpu.gpr[5] = PLAYER0;
    hook(CAMERA_END);
    CHECK(ram_half(PLAYER0 + 0x890u) == 3000 && ram_half(PLAYER0 + 0x892u) == 300, "stale player 0 restore");
    CHECK(ram_half(PLAYER1 + 0x890u) == 2000 && ram_half(PLAYER1 + 0x892u) == 200, "player 1 restore");
    hook(CAMERA_START);
    g_reset();
    g_writes = 0;
    hook(CAMERA_END);
    CHECK(!g_writes, "restore after reset");
}

/* A lost end, then a call that turns nothing: its end must not restore the lost call's angles. */
static void test_lost_end(void)
{
    reset_test();
    set_player(0u, 1000u, 100u, 2u);
    set_player(1u, 2000u, 200u, 2u);
    set_stick(0u, 127, 0);
    hook(CAMERA_START);
    g_cpu.gpr[5] = PLAYER1;
    hook(CAMERA_START);
    g_writes = 0u;
    hook(CAMERA_END);
    CHECK(g_writes == 0u, "end of a call without a turn restores an older call");
}

/* The option and the debug switch across a load and a new session. */
static void test_switch_lifetime(void)
{
    reset_test();
    g_original = 1;
    g_option_changed("mode", "original");
    g_savestate();
    set_player(0u, 1000u, 100u, 2u);
    set_stick(0u, 127, 0);
    g_writes = 0u;
    hook(CAMERA_START);
    CHECK(g_writes == 0u && count_json("on") == 0u, "a load switches the camera on");

    reset_test();
    g_command("0", NULL, 0);
    g_reset();
    g_activation();
    set_player(0u, 1000u, 100u, 2u);
    set_stick(0u, 127, 0);
    hook(CAMERA_START);
    CHECK(ram_half(PLAYER0 + 0x890u) == 1096u, "a debug request of the old session reaches the new one");
    hook(CAMERA_END);
}

static void test_restart(void)
{
    for (int debug = 0; debug <= 2; ++debug) {
        reset_test();
        for (unsigned i = 0; i < 2; ++i) {
            g_cpu.gpr[5] = i ? PLAYER1 : PLAYER0;
            set_player(i, 1000, 100, 2);
            set_stick(i, 127, -127);
            hook(CAMERA_START);
            if (!i) hook(CAMERA_END);
            set_stick(i, 0, 0);
        }
        if (debug) {
            g_command("0", NULL, 0);
            if (debug == 2) hook(CAMERA_END);
            g_command("1", NULL, 0);
        } else {
            g_original = 1;
            g_option_changed("mode", "original");
            g_original = 0;
            g_option_changed("mode", "on");
        }
        if (debug != 2) hook(CAMERA_END);
        CHECK(ram_half(PLAYER1 + 0x890u) == 1000 && ram_half(PLAYER1 + 0x892u) == 100, "restore %d", debug);
        for (unsigned i = 0; i < 2; ++i) {
            g_cpu.gpr[5] = i ? PLAYER1 : PLAYER0;
            g_writes = 0;
            hook(CAMERA_START);
            hook(CAMERA_END);
            CHECK(!g_writes && count_json("on"), "stale offset after switch %d player %u", debug, i);
        }
    }
}

int main(void)
{
    test_hooks();
    test_start_end();
    test_dead_zone();
    test_stick_line();
    test_directions();
    test_full_circle();
    test_release();
    test_pitch();
    test_view_modes();
    test_turn_into_view();
    test_stick_aims();
    test_aim_takes_view();
    test_shoulder_view();
    test_solid_duke();
    test_angle_limits();
    test_cut_off();
    test_speeds();
    test_two_players();
    test_lifecycle();
    test_original_and_environment();
    test_debug();
    test_restart();
    test_small_steps();
    test_interrupted_view();
    test_lost_end();
    test_switch_lifetime();

    if (g_failures) {
        fprintf(stderr, "%u failures in %u checks\n", g_failures, g_checks);
        return 1;
    }
    printf("PASS: %u checks\n", g_checks);
    return 0;
}
