/* Tests src/dnlb_full_models.c with made-up characters and a copy of the game's model choice. No disc is needed. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cpu_state.h"
#include "mod_plugins.h"

#define RAM_BYTES (2u * 1024u * 1024u)

static uint8_t g_ram[RAM_BYTES];
static CPUState g_cpu;
static PSXModFunctionEntryCallback g_start, g_end;
static PSXModCommandFn g_command;
static PSXModActivationCallback g_activation, g_reset, g_savestate;
static PSXModOptionChangedCallback g_option_changed;
static int g_original, g_environment = -1;
static unsigned g_checks, g_failures, g_writes;

#define CHECK(condition, ...) do { \
    ++g_checks; \
    if (!(condition) && ++g_failures <= 30u) { \
        fprintf(stderr, "FAIL line %d: ", __LINE__); \
        fprintf(stderr, __VA_ARGS__); \
        fputc('\n', stderr); \
    } \
} while (0)

static uint16_t half(uint32_t address)
{
    const uint32_t i = address & (RAM_BYTES - 1u);
    return (uint16_t)(g_ram[i] | g_ram[i + 1u] << 8);
}

static void set_half(uint32_t address, uint16_t value)
{
    const uint32_t i = address & (RAM_BYTES - 1u);
    g_ram[i] = (uint8_t)value;
    g_ram[i + 1u] = (uint8_t)(value >> 8);
}

uint16_t psx_mod_read_half(uint32_t address) { return half(address); }
void psx_mod_write_half(uint32_t address, uint16_t value) { ++g_writes; set_half(address, value); }

static void check_id(const char* id) { CHECK(!strcmp(id, "dnlb.full-models"), "plugin id %s", id); }

int psx_mod_register_command(const char* name, PSXModCommandFn call)
{
    CHECK(!strcmp(name, "dnlb_full_models"), "command name %s", name);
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
    CHECK(address == 0x80041600u, "start hook at %08X", (unsigned)address);
    g_start = call;
    return 1;
}

int psx_mod_register_instruction_plugin(const char* id, uint32_t address, uint32_t word,
                                        PSXModFunctionEntryCallback call)
{
    check_id(id);
    CHECK(address == 0x80041744u, "end hook at %08X", (unsigned)address);
    CHECK(word == 0x8FBF001Cu, "end word %08X", (unsigned)word);
    g_end = call;
    return 1;
}

int psx_mod_option_is(const char* option, const char* value)
{
    CHECK(!strcmp(option, "mode"), "option %s", option);
    return g_original && !strcmp(value, "original");
}

int psx_mod_option_bool(int choice, const char* name)
{
    CHECK(!strcmp(name, "DNLB_FULL_MODELS"), "environment name %s", name);
    return g_environment >= 0 ? g_environment : choice;
}

#include "../src/dnlb_full_models.c"

static const uint32_t CHARACTER = 0x80120000u, OTHER = 0x80121000u;
static const uint32_t DISTANCE = 604u;

/* A character type with three models: the second beyond 10 units of 1024, the third beyond 16. */
typedef struct {
    uint32_t address;
    int model;
} Character;

static const int k_limits[2] = {10, 16};

/* What the game's routine does between the two hooks. */
static void game_choice(Character* character)
{
    const int distance = (int16_t)half(character->address + DISTANCE);
    if (character->model < 2 && distance > k_limits[character->model] * 1024 + 256) ++character->model;
    if (character->model > 0 && distance < k_limits[character->model - 1] * 1024 - 256) --character->model;
}

static void update(Character* character)
{
    g_cpu.gpr[4] = character->address;
    g_start(&g_cpu, 0x80041600u);
    game_choice(character);
    g_cpu.gpr[4] = 0xDEADBEEFu; /* The game has used a0 for something else by now. */
    g_end(&g_cpu, 0x80041744u);
}

static void reset_test(void)
{
    g_original = 0;
    g_environment = -1;
    memset(g_ram, 0, sizeof g_ram);
    g_reset();
    g_activation();
    g_writes = 0;
}

static unsigned long long value(const char* name)
{
    char reply[256], key[32];
    g_command(NULL, reply, (int)sizeof reply);
    snprintf(key, sizeof key, "\"%s\":", name);
    const char* at = strstr(reply, key);
    CHECK(at != NULL, "debug reply lacks %s", name);
    return at ? strtoull(at + strlen(key), NULL, 10) : 0;
}

static void test_registered(void)
{
    CHECK(g_start && g_end && g_command && g_activation && g_reset && g_savestate && g_option_changed,
          "a callback is missing");
}

static void test_every_distance(void)
{
    for (int distance = -32768; distance <= 32767; distance += 97) {
        for (int model = 0; model < 3; ++model) {
            reset_test();
            Character c = {CHARACTER, model};
            set_half(CHARACTER + DISTANCE, (uint16_t)distance);
            for (int i = 0; i < 3; ++i) {
                update(&c);
                CHECK(half(CHARACTER + DISTANCE) == (uint16_t)distance, "distance %d was not put back", distance);
            }
            CHECK(c.model == 0, "distance %d, model %d stays at %d", distance, model, c.model);
        }
    }
}

static void test_distance_is_hidden_only_inside(void)
{
    reset_test();
    set_half(CHARACTER + DISTANCE, 20000);
    set_half(CHARACTER + DISTANCE - 2u, 0x1234);
    set_half(CHARACTER + DISTANCE + 2u, 0x5678);
    g_cpu.gpr[4] = CHARACTER;
    g_start(&g_cpu, 0);
    CHECK(half(CHARACTER + DISTANCE) == 0, "the game still sees the distance");
    CHECK(g_cpu.gpr[4] == CHARACTER, "a0 changed");
    g_end(&g_cpu, 0);
    CHECK(half(CHARACTER + DISTANCE) == 20000, "distance not put back");
    CHECK(half(CHARACTER + DISTANCE - 2u) == 0x1234 && half(CHARACTER + DISTANCE + 2u) == 0x5678, "neighbours changed");
    CHECK(g_writes == 2, "%u writes", g_writes);
    g_end(&g_cpu, 0);
    CHECK(g_writes == 2, "a second end wrote again");
    CHECK(value("calls") == 1 && value("put_back") == 1 && value("forgotten") == 0, "counts");
}

static void test_near_character_costs_no_write(void)
{
    reset_test();
    Character c = {CHARACTER, 0};
    update(&c);
    CHECK(g_writes == 0, "%u writes at distance 0", g_writes);
    CHECK(value("calls") == 1 && value("put_back") == 0, "counts at distance 0");
}

static void test_two_characters(void)
{
    reset_test();
    Character a = {CHARACTER, 2}, b = {OTHER, 1};
    set_half(CHARACTER + DISTANCE, 21000);
    set_half(OTHER + DISTANCE, 12000);
    for (int i = 0; i < 3; ++i) { update(&a); update(&b); }
    CHECK(a.model == 0 && b.model == 0, "models %d %d", a.model, b.model);
    CHECK(half(CHARACTER + DISTANCE) == 21000 && half(OTHER + DISTANCE) == 12000, "distances mixed up");
}

static void test_original_and_switching(void)
{
    reset_test();
    Character c = {CHARACTER, 0};
    set_half(CHARACTER + DISTANCE, 20000);
    g_original = 1;
    CHECK(g_option_changed("mode", "original") == 1, "the change was refused");
    for (int i = 0; i < 3; ++i) update(&c);
    CHECK(c.model == 2 && g_writes == 0, "original: model %d, %u writes", c.model, g_writes);
    CHECK(value("on") == 0 && value("calls") == 0, "original counts");
    g_original = 0;
    g_option_changed("mode", "full");
    for (int i = 0; i < 2; ++i) update(&c);
    CHECK(c.model == 0, "back on: model %d", c.model);

    g_environment = 0;
    g_activation();
    CHECK(value("on") == 0, "environment off");
    g_original = 1;
    g_environment = 1;
    g_activation();
    CHECK(value("on") == 1, "environment on");
}

static void test_switched_off_inside(void)
{
    char reply[256];
    reset_test();
    set_half(CHARACTER + DISTANCE, 15000);
    g_cpu.gpr[4] = CHARACTER;
    g_start(&g_cpu, 0);
    g_command("0", reply, (int)sizeof reply);
    g_end(&g_cpu, 0);
    CHECK(half(CHARACTER + DISTANCE) == 15000, "switching off inside loses the distance");
    CHECK(value("on") == 0, "still on");
    g_command("1", reply, (int)sizeof reply);
    CHECK(value("on") == 1, "still off");
}

static void test_load_and_reset_inside(void)
{
    for (int reset = 0; reset < 2; ++reset) {
        reset_test();
        set_half(CHARACTER + DISTANCE, 15000);
        g_cpu.gpr[4] = CHARACTER;
        g_start(&g_cpu, 0);
        if (reset) g_reset(); else g_savestate();
        set_half(CHARACTER + DISTANCE, 777); /* the loaded game's own value */
        g_end(&g_cpu, 0);
        CHECK(half(CHARACTER + DISTANCE) == 777, "the old distance went into the loaded game");
        CHECK(value("on") == (reset ? 0u : 1u), "on after %s", reset ? "reset" : "load");
    }
}

static void test_abandoned_call(void)
{
    reset_test();
    set_half(CHARACTER + DISTANCE, 15000);
    set_half(OTHER + DISTANCE, 16000);
    g_cpu.gpr[4] = CHARACTER;
    g_start(&g_cpu, 0);
    set_half(CHARACTER + DISTANCE, 888);
    g_cpu.gpr[4] = OTHER;
    g_start(&g_cpu, 0);
    g_end(&g_cpu, 0);
    CHECK(half(CHARACTER + DISTANCE) == 888, "an abandoned call wrote later");
    CHECK(half(OTHER + DISTANCE) == 16000, "the new call was not put back");
    CHECK(value("forgotten") == 1, "forgotten count");
    g_reset();
    CHECK(value("calls") == 0 && value("put_back") == 0 && value("forgotten") == 0, "counts after reset");
}

static void test_debug_reply(void)
{
    char reply[256];
    reset_test();
    const int used = g_command(NULL, reply, (int)sizeof reply);
    CHECK(used == (int)strlen(reply) && reply[0] == '{' && reply[used - 1] == '}', "reply %s", reply);
    CHECK(g_command(NULL, reply, 5) == 2 && !strcmp(reply, "{}"), "short reply %s", reply);
    CHECK(g_command(NULL, reply, 2) == 0 && !reply[0], "two bytes");
    CHECK(g_command(NULL, reply, 1) == 0 && !reply[0], "one byte");
    CHECK(g_command(NULL, NULL, 0) == 0, "no buffer");
}

int main(void)
{
    test_registered();
    test_every_distance();
    test_distance_is_hidden_only_inside();
    test_near_character_costs_no_write();
    test_two_characters();
    test_original_and_switching();
    test_switched_off_inside();
    test_load_and_reset_inside();
    test_abandoned_call();
    test_debug_reply();
    if (g_failures) {
        fprintf(stderr, "%u failures in %u checks\n", g_failures, g_checks);
        return 1;
    }
    printf("PASS: %u checks\n", g_checks);
    return 0;
}
