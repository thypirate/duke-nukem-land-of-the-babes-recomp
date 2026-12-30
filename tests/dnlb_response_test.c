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
static PSXModOptionChangedCallback g_option_changed;
static int g_original;
static int g_environment = -1;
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
    CHECK(!strcmp(name, "dnlb_response"), "command name %s", name);
    g_command = call;
    return 1;
}

int psx_mod_register_activation_plugin(const char* id, PSXModActivationCallback call)
{
    CHECK(!strcmp(id, "dnlb.response"), "activation id %s", id);
    g_activation = call;
    return 1;
}

int psx_mod_register_session_reset_plugin(const char* id, PSXModActivationCallback call)
{
    CHECK(!strcmp(id, "dnlb.response"), "reset id %s", id);
    g_reset = call;
    return 1;
}

int psx_mod_register_option_changed_plugin(const char* id, PSXModOptionChangedCallback call)
{
    CHECK(!strcmp(id, "dnlb.response"), "option id %s", id);
    g_option_changed = call;
    return 1;
}

int psx_mod_register_function_entry_plugin(const char* id, uint32_t address,
                                           PSXModFunctionEntryCallback call)
{
    CHECK(!strcmp(id, "dnlb.response"), "entry id %s", id);
    g_hooks[g_hook_count].address = address;
    g_hooks[g_hook_count].word = 0u;
    g_hooks[g_hook_count].call = call;
    ++g_hook_count;
    return 1;
}

int psx_mod_option_is(const char* option, const char* value)
{
    return !strcmp(option, "mode") && g_original && !strcmp(value, "original");
}

int psx_mod_option_bool(int choice, const char* name)
{
    CHECK(!strcmp(name, "DNLB_RESPONSE"), "environment name %s", name);
    return g_environment >= 0 ? g_environment : choice;
}

#include "../src/dnlb_response.c"

static const uint32_t HEADING = 0x8009BCACu, HEIGHT = 0x8009BCF0u, LEAN = 0x8009BD10u;
static const uint32_t FIRST = 0x80072868u;
/* The game's halfwords from 0x80072868: on the spot, moving, mode 9, up and down, lean, side. */
static const uint16_t GAME[18] = {100, 400, 1600, 200, 500, 1750, 500, 800, 800, 150, 130, 1300, 150, 130, 1300, 100, 300, 3000};
static const uint16_t QUICK[18] = {67, 600, 1600, 133, 750, 1750, 500, 800, 800, 100, 195, 1300, 150, 130, 1300, 100, 300, 3000};

static void reset_test(void)
{
    g_original = 0;
    g_environment = -1;
    memset(g_ram, 0, sizeof g_ram);
    for (uint32_t i = 0u; i < 18u; ++i) ram_write_half(FIRST + i * 2u, GAME[i]);
    g_reset();
    g_activation();
}

static uint32_t divisor(uint32_t caller)
{
    memset(&g_cpu, 0, sizeof g_cpu);
    g_cpu.gpr[4] = 1234u;
    g_cpu.gpr[5] = 4u;
    g_cpu.gpr[31] = caller;
    CPUState before = g_cpu;
    g_hooks[0].call(&g_cpu, g_hooks[0].address);
    before.gpr[5] = g_cpu.gpr[5];
    CHECK(!memcmp(&before, &g_cpu, sizeof before), "another register changed");
    return g_cpu.gpr[5];
}

static void check_settings(const uint16_t* want, const char* what)
{
    for (uint32_t i = 0u; i < 18u; ++i)
        CHECK(ram_half(FIRST + i * 2u) == want[i], "%s: setting %u is %u", what, (unsigned)i, ram_half(FIRST + i * 2u));
}

int main(void)
{
    char reply[256], small[8];
    CHECK(g_hook_count == 1u && g_hooks[0].address == 0x8002D47Cu, "one hook at the divide routine");
    CHECK(g_command && g_activation && g_reset && g_option_changed, "callbacks missing");

    reset_test();
    CHECK(divisor(0x8009BBE4u) == 4u && divisor(0u) == 4u && divisor(0x8004E628u) == 4u, "other callers");
    check_settings(GAME, "before the first turn");
    CHECK(divisor(HEADING) == 3u && divisor(HEIGHT) == 3u && divisor(LEAN) == 3u, "a third of the way per update");
    check_settings(QUICK, "quick");
    g_writes = 0u;
    CHECK(divisor(HEADING) == 3u && !g_writes, "settings written twice");

    /* A savestate with the game's settings, then one with ours while the option is off. */
    for (uint32_t i = 0u; i < 18u; ++i) ram_write_half(FIRST + i * 2u, GAME[i]);
    divisor(HEADING);
    check_settings(QUICK, "after a load");
    g_original = 1;
    CHECK(g_option_changed("mode", "original") == 1, "live change");
    CHECK(divisor(HEIGHT) == 4u && divisor(LEAN) == 4u && divisor(HEADING) == 4u, "original divisor");
    check_settings(GAME, "original");
    g_writes = 0u;
    divisor(HEADING);
    CHECK(!g_writes, "original writes settings that are right");

    reset_test();
    g_original = 1;
    g_reset();
    g_activation();
    g_writes = 0u;
    CHECK(divisor(HEADING) == 4u && !g_writes, "original from the start");
    g_original = 0;
    g_environment = 0;
    g_activation();
    CHECK(divisor(HEADING) == 4u && !g_writes, "environment 0");
    g_environment = 1;
    g_activation();
    CHECK(divisor(HEADING) == 3u, "environment 1");

    reset_test();
    divisor(HEADING);
    CHECK(g_command(NULL, reply, (int)sizeof reply) > 0 &&
          !strcmp(reply, "{\"on\":1,\"eased\":1,\"settings_written\":3}"), "debug reply %s", reply);
    g_command("0", reply, (int)sizeof reply);
    CHECK(divisor(HEADING) == 4u, "debug off");
    g_command("1", reply, (int)sizeof reply);
    CHECK(divisor(HEADING) == 3u, "debug on");
    CHECK(g_command(NULL, small, (int)sizeof small) == 2 && !strcmp(small, "{}"), "small reply");
    CHECK(g_command(NULL, NULL, 0) == 0, "no reply buffer");
    g_reset();
    g_command(NULL, reply, (int)sizeof reply);
    CHECK(!strcmp(reply, "{\"on\":0,\"eased\":0,\"settings_written\":0}"), "after a reset %s", reply);

    if (g_failures) {
        fprintf(stderr, "%u failures in %u checks\n", g_failures, g_checks);
        return 1;
    }
    printf("PASS: %u checks\n", g_checks);
    return 0;
}
