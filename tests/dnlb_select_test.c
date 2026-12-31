/* Tests src/dnlb_select.c with made-up player records, without the game. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cpu_state.h"
#include "mod_plugins.h"

#define DNLB_RAM_BYTES (2u * 1024u * 1024u)

static uint8_t g_ram[DNLB_RAM_BYTES];
static CPUState g_cpu;
static PSXModFunctionEntryCallback g_entry, g_page;
static PSXModCommandFn g_command;
static PSXModActivationCallback g_activation, g_reset, g_savestate;
static PSXModOptionChangedCallback g_option_changed;
static int g_original;
static int g_environment = -1;
static unsigned g_checks, g_failures, g_writes, g_sounds;
static uint32_t g_unusable; /* bit per weapon */
static int g_extra_picture;

#define CHECK(condition, ...) do { \
    ++g_checks; \
    if (!(condition) && ++g_failures <= 30u) { \
        fprintf(stderr, "FAIL line %d: ", __LINE__); \
        fprintf(stderr, __VA_ARGS__); \
        fputc('\n', stderr); \
    } \
} while (0)

static uint32_t get(uint32_t address, unsigned bytes)
{
    uint32_t value = 0;
    for (unsigned i = 0; i < bytes; ++i) value |= (uint32_t)g_ram[(address + i) & (DNLB_RAM_BYTES - 1u)] << (8u * i);
    return value;
}

static void put(uint32_t address, unsigned bytes, uint32_t value)
{
    for (unsigned i = 0; i < bytes; ++i) g_ram[(address + i) & (DNLB_RAM_BYTES - 1u)] = (uint8_t)(value >> (8u * i));
}

uint8_t psx_mod_read_byte(uint32_t address) { return (uint8_t)get(address, 1u); }
uint16_t psx_mod_read_half(uint32_t address) { return (uint16_t)get(address, 2u); }
uint32_t psx_mod_read_word(uint32_t address) { return get(address, 4u); }
void psx_mod_write_byte(uint32_t address, uint8_t value) { ++g_writes; put(address, 1u, value); }
void psx_mod_write_half(uint32_t address, uint16_t value) { ++g_writes; put(address, 2u, value); }
void psx_mod_write_word(uint32_t address, uint32_t value) { ++g_writes; put(address, 4u, value); }

static const uint32_t PLAYERS = 0x800E9D00u, PLAYER_BYTES = 0x96Cu;

uint32_t psx_mod_call_guest(struct CPUState* cpu, uint32_t function, uint32_t return_address, uint32_t a0, uint32_t a1,
                            uint32_t a2, uint32_t a3)
{
    CHECK(cpu == &g_cpu && a2 == 0 && a3 == 0, "arguments of %08x", function);
    if (function == 0x80057898u) {
        CHECK(return_address == 0x800366B4u && a0 == (uint32_t)-7, "sound %08x from %08x", a0, return_address);
        ++g_sounds;
        return 1u;
    }
    CHECK(a0 == PLAYERS || a0 == PLAYERS + PLAYER_BYTES, "player %08x", a0);
    if (function == 0x8007EDA8u) {
        CHECK(return_address == 0x80036704u && a1 < 17u, "weapon id of %u from %08x", a1, return_address);
        return 100u + a1;
    }
    CHECK(function == 0x800362C0u && return_address == 0x80036728u, "call of %08x", function);
    CHECK(a1 >= 100u && a1 < 117u, "usable test of id %u", a1);
    return (g_unusable >> (a1 - 100u)) & 1u ? 0u : 1u;
}

static int same_id(const char* id)
{
    CHECK(!strcmp(id, "dnlb.select"), "plugin id %s", id);
    return 1;
}
int psx_mod_register_command(const char* name, PSXModCommandFn call)
{
    CHECK(!strcmp(name, "dnlb_select"), "command name %s", name);
    g_command = call;
    return 1;
}
int psx_mod_register_activation_plugin(const char* id, PSXModActivationCallback call)
{
    g_activation = call;
    return same_id(id);
}
int psx_mod_register_session_reset_plugin(const char* id, PSXModActivationCallback call)
{
    g_reset = call;
    return same_id(id);
}
int psx_mod_register_savestate_plugin(const char* id, PSXModActivationCallback call)
{
    g_savestate = call;
    return same_id(id);
}
int psx_mod_register_option_changed_plugin(const char* id, PSXModOptionChangedCallback call)
{
    g_option_changed = call;
    return same_id(id);
}
int psx_mod_register_function_entry_plugin(const char* id, uint32_t address, PSXModFunctionEntryCallback call)
{
    CHECK(address == 0x80082194u, "entry hook %08x", address);
    g_entry = call;
    return same_id(id);
}
int psx_mod_register_instruction_plugin(const char* id, uint32_t address, uint32_t expected,
                                        PSXModFunctionEntryCallback call)
{
    CHECK(address == 0x80082408u && expected == 0x30510003u, "instruction hook %08x %08x", address, expected);
    g_page = call;
    return same_id(id);
}
int psx_mod_option_is(const char* option, const char* value)
{
    CHECK(!strcmp(option, "mode") && !strcmp(value, "original"), "option %s %s", option, value);
    return g_original;
}
int psx_mod_option_bool(int choice, const char* environment)
{
    CHECK(!strcmp(environment, "DNLB_SELECT"), "environment %s", environment);
    return g_environment >= 0 ? g_environment : choice;
}

int dnlb_smooth_extra_picture(void) { return g_extra_picture; }

#include "../src/dnlb_select.c"

enum { UP, PRESSED, RELEASED, HELD };
static const uint32_t POINTERS = 0x801091A8u, STATES = 0x80108000u, PADS = 0x80108FE0u, FIELDS = 0x80073DD4u;
static const uint32_t ANIMATIONS = 0x8006E1ACu;

static uint32_t player(unsigned index) { return PLAYERS + PLAYER_BYTES * index; }
static unsigned chosen(unsigned index) { return get(player(index) + 0x47Eu, 1u); }
static uint32_t flags(unsigned index) { return get(player(index) + 0x240u, 4u); }

static void own(unsigned index, uint32_t weapons)
{
    for (unsigned i = 0; i < 17u; ++i) put(player(index) + 0x308u + 8u * i, 2u, 0xFF00u | ((weapons >> i) & 1u));
}

static void start(void)
{
    g_original = 0;
    g_environment = -1;
    g_unusable = 0;
    g_extra_picture = 0;
    memset(g_ram, 0, sizeof g_ram);
    put(0x80070024u, 2u, (uint32_t)-7);
    for (unsigned i = 0; i < 2u; ++i) {
        put(POINTERS + 4u * i, 4u, STATES + 4u * i);
        put(player(i) + 0x24Fu, 1u, i);
        put(player(i) + 0x47Cu, 1u, 2u); /* weapon in the hand */
        put(player(i) + 0x5Cu, 2u, 3u + i);
        own(i, 0x1FFFFu);
    }
    g_reset();
    g_activation();
    g_writes = g_sounds = 0;
}

/* One update of one player, two fields long. The rest of the state word holds other bits. Returns: the page opens. */
static int update(unsigned index, unsigned state)
{
    put(FIELDS, 4u, get(FIELDS, 4u) + 2u);
    put(STATES + 4u * index, 4u, 0xABCD00u | state);
    g_cpu.gpr[4] = player(index);
    g_entry(&g_cpu, 0x80082194u);
    CHECK(g_cpu.gpr[4] == player(index), "a0 changed");
    g_cpu.gpr[16] = player(index);
    g_cpu.gpr[2] = 0xABCD00u | state;
    g_page(&g_cpu, 0x80082408u);
    CHECK((g_cpu.gpr[2] & ~3u) == 0xABCD00u, "other bits changed");
    return (g_cpu.gpr[2] & 3u) == PRESSED;
}

static int hold(unsigned index, unsigned updates)
{
    int pages = update(index, PRESSED);
    for (unsigned i = 1; i < updates; ++i) pages += update(index, HELD);
    return pages;
}

static int tap(unsigned index)
{
    int pages = hold(index, 3u);
    pages += update(index, RELEASED);
    pages += update(index, UP);
    return pages;
}

/* The game draws the chosen weapon. */
static void game_draws(unsigned index)
{
    put(player(index) + 0x47Du, 1u, chosen(index));
    put(player(index) + 0x240u, 4u, flags(index) & ~4u);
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

static void test_tap_takes_every_weapon(void)
{
    start();
    CHECK(g_entry && g_page && g_command && g_activation && g_reset && g_savestate && g_option_changed, "callbacks");
    for (unsigned i = 1; i <= 20u; ++i) {
        CHECK(tap(0) == 0, "a tap opened the page");
        CHECK(chosen(0) == i % 17u, "tap %u: weapon %u", i, chosen(0));
        CHECK(flags(0) == 4u, "tap %u: flags %x", i, flags(0));
        CHECK(g_sounds == i, "%u sounds", g_sounds);
        game_draws(0);
    }
    CHECK(value("taps") == 20 && value("changes") == 20 && value("pages") == 0, "counts");
    CHECK(chosen(1) == 0 && flags(1) == 0, "the other player changed");
}

static void test_nothing_before_the_release(void)
{
    start();
    CHECK(hold(0, 5u) == 0 && g_writes == 0 && g_sounds == 0, "%u writes while held", g_writes);
    update(0, UP); /* the release itself was not seen */
    CHECK(chosen(0) == 1 && flags(0) == 4u, "weapon %u", chosen(0));
    start();
    for (int i = 0; i < 40; ++i) CHECK(update(0, UP) == 0, "page");
    for (int i = 0; i < 40; ++i) CHECK(update(0, HELD) == 0, "page without a press");
    CHECK(update(0, RELEASED) == 0 && g_writes == 0, "a release without a press did something");
}

static void test_skips_weapons(void)
{
    start();
    own(0, 1u << 2 | 1u << 5 | 1u << 9 | 1u << 16);
    g_unusable = 1u << 9;
    put(player(0) + 0x47Eu, 1u, 2u);
    const unsigned expected[] = {5, 16, 2, 5};
    for (unsigned i = 0; i < 4u; ++i) {
        tap(0);
        CHECK(chosen(0) == expected[i], "weapon %u instead of %u", chosen(0), expected[i]);
        game_draws(0);
    }
    start();
    own(0, 1u << 4);
    put(player(0) + 0x47Eu, 1u, 4u);
    put(player(0) + 0x47Du, 1u, 4u);
    tap(0);
    CHECK(chosen(0) == 4u && g_writes == 0 && g_sounds == 0, "a single weapon: %u writes", g_writes);
    CHECK(value("taps") == 1 && value("changes") == 0, "counts of a single weapon");
    start();
    put(player(0) + 0x47Eu, 1u, 17u);
    tap(0);
    CHECK(chosen(0) == 17u && g_writes == 0, "a wrong weapon number was used");
}

static void test_hold_opens_the_page_once(void)
{
    start();
    CHECK(hold(0, 9u) == 0, "page after 16 fields");
    CHECK(update(0, HELD) == 1, "no page after 18 fields");
    for (int i = 0; i < 40; ++i) CHECK(update(0, HELD) == 0, "a second page");
    update(0, RELEASED);
    update(0, UP);
    CHECK(chosen(0) == 0 && g_writes == 0 && value("pages") == 1 && value("taps") == 0, "the hold changed something");
    CHECK(hold(0, 10u) == 1, "the second hold");
    CHECK(value("pages") == 2, "page count");
}

static void test_hold_time_in_fields(void)
{
    for (unsigned fields = 1; fields < 40u; ++fields) {
        start();
        update(0, PRESSED);
        put(FIELDS, 4u, get(FIELDS, 4u) + fields - 2u);
        CHECK(update(0, HELD) == (fields >= 18u), "page after %u fields", fields);
        /* The same time, but the game was too slow to see the hold. */
        start();
        update(0, PRESSED);
        put(FIELDS, 4u, get(FIELDS, 4u) + fields - 2u);
        CHECK(update(0, RELEASED) == 0 && chosen(0) == 1u, "release after %u fields", fields);
    }
}

static void test_page_answer_is_for_this_update_only(void)
{
    start();
    hold(0, 9u);
    put(FIELDS, 4u, get(FIELDS, 4u) + 2u);
    g_cpu.gpr[4] = player(0);
    g_entry(&g_cpu, 0); /* the game does not reach its page test in this update */
    CHECK(update(0, HELD) == 0, "the page opened later");
    start();
    put(FIELDS, 4u, 0xFFFFFFF8u); /* the field counter starts again at 0 */
    CHECK(hold(0, 9u) == 0 && update(0, HELD) == 1, "counter overflow");
}

static void test_when_the_game_forbids_it(void)
{
    static const struct { uint32_t offset; unsigned bytes; uint32_t value; } blocks[] = {
        {0x240u, 4u, 0x1u}, {0x240u, 4u, 0x40u}, {0x240u, 4u, 0x200u}, {0x248u, 1u, 8u}, {0x2A9u, 1u, 1u},
        {0x14u, 4u, 0x19u << 3}};
    for (unsigned i = 0; i <= sizeof blocks / sizeof blocks[0]; ++i) {
        const int global = i == sizeof blocks / sizeof blocks[0];
        const uint32_t address = global ? 0x8007018Cu : player(0) + blocks[i].offset;
        const unsigned bytes = global ? 2u : blocks[i].bytes;
        const uint32_t block = global ? 0x100u : blocks[i].value;
        start();
        put(address, bytes, block);
        tap(0);
        CHECK(hold(0, 30u) == 0, "block %u: page", i);
        update(0, RELEASED);
        CHECK(g_writes == 0, "block %u: %u writes", i, g_writes);
        /* It begins while Select is down. */
        start();
        hold(0, 3u);
        put(address, bytes, block);
        update(0, RELEASED);
        CHECK(g_writes == 0, "block %u at the release: %u writes", i, g_writes);
        /* It ends while Select is down: this press closed the page. */
        start();
        put(address, bytes, block);
        update(0, PRESSED);
        put(address, bytes, 0);
        CHECK(update(0, HELD) == 0, "block %u ended", i);
        update(0, RELEASED);
        CHECK(g_writes == 0, "block %u ended: %u writes", i, g_writes);
    }
    start();
    put(player(0) + 0x240u, 4u, 0xFFFFFDBEu & ~4u); /* all other flags allow it and stay */
    put(player(0) + 0x14u, 4u, 0x18u << 3 | 7u | 0x600u);
    put(player(0) + 0x248u, 1u, 7u);
    put(0x8007018Cu, 2u, 0xFEFFu);
    tap(0);
    CHECK(chosen(0) == 1u && flags(0) == 0xFFFFFDBEu, "flags %x", flags(0));
}

static void test_waits_for_the_animation(void)
{
    start();
    put(ANIMATIONS + 4u * 3u, 4u, 0x20u);
    tap(0);
    tap(0);
    CHECK(chosen(0) == 2u && flags(0) == 0, "during the animation: weapon %u, flags %x", chosen(0), flags(0));
    put(ANIMATIONS + 4u * 3u, 4u, 0xFFFFFFDFu);
    update(0, UP);
    CHECK(flags(0) == 4u && value("changes") == 1, "after the animation: flags %x", flags(0));
    game_draws(0);
    for (int i = 0; i < 5; ++i) update(0, UP);
    CHECK(flags(0) == 0, "asked twice");
    /* Back at the weapon in the hand before the animation ended. */
    start();
    own(0, 3u);
    put(ANIMATIONS + 4u * 3u, 4u, 0x20u);
    tap(0);
    tap(0);
    put(ANIMATIONS + 4u * 3u, 4u, 0);
    update(0, UP);
    CHECK(chosen(0) == 0 && flags(0) == 0, "drew the weapon in the hand");
    /* The same, but his hands are empty. */
    put(player(0) + 0x47Cu, 1u, 0);
    put(ANIMATIONS + 4u * 3u, 4u, 0x20u);
    tap(0);
    tap(0);
    put(ANIMATIONS + 4u * 3u, 4u, 0);
    CHECK(chosen(0) == 0, "weapon %u", chosen(0));
    update(0, UP);
    CHECK(flags(0) == 4u, "empty hands stay empty");
    /* The game forbids a change when the animation ends. */
    start();
    put(ANIMATIONS + 4u * 3u, 4u, 0x20u);
    tap(0);
    put(ANIMATIONS + 4u * 3u, 4u, 0);
    put(player(0) + 0x2A9u, 1u, 1u);
    update(0, UP);
    CHECK(flags(0) == 0, "drew although it is forbidden");
    put(player(0) + 0x2A9u, 1u, 0);
    update(0, UP);
    CHECK(flags(0) == 4u, "forgot the weapon");
    /* The quick bar draws the weapon itself. */
    start();
    put(ANIMATIONS + 4u * 3u, 4u, 0x20u);
    tap(0);
    put(player(0) + 0x240u, 4u, 0x200u);
    update(0, UP);
    put(player(0) + 0x240u, 4u, 0);
    put(ANIMATIONS + 4u * 3u, 4u, 0);
    update(0, UP);
    CHECK(flags(0) == 0, "asked again after the quick bar");
    /* Animation numbers are signed. */
    start();
    put(player(0) + 0x5Cu, 2u, 0xFFFFu);
    put(ANIMATIONS - 4u, 4u, 0x20u);
    tap(0);
    CHECK(flags(0) == 0, "animation -1");
}

static void test_other_buttons(void)
{
    const uint32_t offsets[] = {8u, 16u};
    for (unsigned i = 0; i < 2u; ++i) {
        for (unsigned state = 0; state < 4u; ++state) {
            start();
            update(0, PRESSED);
            put(PADS + offsets[i], 4u, 0xF0u | state);
            update(0, HELD);
            put(PADS + offsets[i], 4u, 0xF0u);
            for (int k = 0; k < 3; ++k) update(0, HELD);
            update(0, RELEASED);
            CHECK(chosen(0) == (state & 1u ? 0u : 1u), "button %u state %u: weapon %u", i, state, chosen(0));
        }
        start();
        put(PADS + 0x54u + offsets[i], 4u, 1u); /* the other pad */
        tap(0);
        CHECK(chosen(0) == 1u, "the other pad stopped it");
        tap(1);
        CHECK(chosen(1) == 0u, "pad 2 did not stop player 2");
    }
    start();
    for (unsigned word = 0; word < 21u; ++word) if (word != 2u && word != 4u) put(PADS + 4u * word, 4u, 3u);
    tap(0);
    CHECK(chosen(0) == 1u, "some other button stopped it");
}

static void test_extra_picture_changes_nothing(void)
{
    start();
    /* Every update is drawn twice, first for the extra picture. The field counter is the same in both. */
    const unsigned states[] = {PRESSED, HELD, RELEASED, UP};
    for (unsigned i = 0; i < 4u; ++i) {
        g_extra_picture = 1;
        const unsigned writes = g_writes;
        CHECK(update(0, states[i]) == 0 && g_writes == writes && g_sounds == 0, "extra picture %u", i);
        g_extra_picture = 0;
        put(FIELDS, 4u, get(FIELDS, 4u) - 2u);
        CHECK(update(0, states[i]) == 0, "page %u", i);
        if (i == 2u) g_sounds = 0;
    }
    CHECK(chosen(0) == 1u && flags(0) == 4u && value("taps") == 1, "the tap was lost");
    unsigned extra = 0, real = 0;
    for (int i = 0; i < 20; ++i) {
        g_extra_picture = 1;
        extra += (unsigned)update(0, i ? HELD : PRESSED);
        g_extra_picture = 0;
        put(FIELDS, 4u, get(FIELDS, 4u) - 2u);
        real += (unsigned)update(0, i ? HELD : PRESSED);
    }
    CHECK(extra == 0 && real == 1u, "pages %u %u", extra, real);
}

static void test_two_players(void)
{
    start();
    own(1, 1u << 0 | 1u << 7);
    update(0, PRESSED);
    update(1, PRESSED);
    update(0, RELEASED);
    CHECK(update(1, HELD) == 0, "page");
    CHECK(chosen(0) == 1u && chosen(1) == 0u, "weapons %u %u", chosen(0), chosen(1));
    update(1, RELEASED);
    CHECK(chosen(0) == 1u && chosen(1) == 7u && flags(1) == 4u, "weapons %u %u", chosen(0), chosen(1));
    start();
    put(player(0) + 0x24Fu, 1u, 2u);
    CHECK(tap(0) == 0 && g_writes == 0, "a third player");
    start();
    put(POINTERS, 4u, 0);
    put(0x80000000u, 4u, PRESSED);
    update(0, UP);
    put(0x80000000u, 4u, UP);
    update(0, UP);
    CHECK(g_writes == 0, "no pointer");
}

static void test_original_and_switching(void)
{
    char reply[256];
    start();
    g_original = 1;
    CHECK(g_option_changed("mode", "original") == 1, "the change was refused");
    CHECK(update(0, PRESSED) == 1, "original: the page must open at once");
    CHECK(update(0, HELD) == 0 && (g_cpu.gpr[2] & 3u) == HELD, "original: state changed");
    update(0, RELEASED);
    CHECK((g_cpu.gpr[2] & 3u) == RELEASED && g_writes == 0 && value("on") == 0, "original: %u writes", g_writes);
    g_original = 0;
    update(0, PRESSED);
    g_option_changed("mode", "weapon");
    update(0, RELEASED);
    CHECK(g_writes == 0, "a press from before the switch counted");
    tap(0);
    CHECK(chosen(0) == 1u, "back on");
    hold(0, 3u);
    g_option_changed("mode", "weapon");
    update(0, RELEASED);
    CHECK(chosen(0) == 1u, "a press survived the option change");
    g_command("0", reply, (int)sizeof reply);
    CHECK(value("on") == 0 && update(0, PRESSED) == 1, "command 0");
    g_command("1", reply, (int)sizeof reply);
    CHECK(value("on") == 1 && update(0, PRESSED) == 0, "command 1");
    g_environment = 0;
    g_activation();
    CHECK(value("on") == 0, "environment off");
    g_original = 1;
    g_environment = 1;
    g_activation();
    CHECK(value("on") == 1, "environment on");
}

static void test_load_and_reset(void)
{
    for (int reset = 0; reset < 2; ++reset) {
        start();
        put(ANIMATIONS + 4u * 3u, 4u, 0x20u);
        tap(0);
        hold(0, 3u);
        if (reset) { g_reset(); g_activation(); } else g_savestate();
        put(ANIMATIONS + 4u * 3u, 4u, 0);
        put(player(0) + 0x47Eu, 1u, 5u);
        g_writes = 0;
        CHECK(update(0, HELD) == 0, "page after a load");
        update(0, RELEASED);
        CHECK(g_writes == 0 && chosen(0) == 5u, "an old press went into the loaded game");
        CHECK(value("on") == 1 && value("taps") == (reset ? 0u : 1u), "state after a load");
    }
    start();
    g_reset();
    CHECK(value("on") == 0, "on after a reset");
}

static void test_debug_reply(void)
{
    char reply[256];
    start();
    const int used = g_command(NULL, reply, (int)sizeof reply);
    CHECK(used == (int)strlen(reply) && reply[0] == '{' && reply[used - 1] == '}', "reply %s", reply);
    CHECK(g_command(NULL, reply, 5) == 2 && !strcmp(reply, "{}"), "short reply %s", reply);
    CHECK(g_command(NULL, reply, 2) == 0 && !reply[0], "two bytes");
    CHECK(g_command(NULL, NULL, 0) == 0, "no buffer");
}

int main(void)
{
    test_tap_takes_every_weapon();
    test_nothing_before_the_release();
    test_skips_weapons();
    test_hold_opens_the_page_once();
    test_hold_time_in_fields();
    test_page_answer_is_for_this_update_only();
    test_when_the_game_forbids_it();
    test_waits_for_the_animation();
    test_other_buttons();
    test_extra_picture_changes_nothing();
    test_two_players();
    test_original_and_switching();
    test_load_and_reset();
    test_debug_reply();
    if (g_failures) {
        fprintf(stderr, "%u failures in %u checks\n", g_failures, g_checks);
        return 1;
    }
    printf("PASS: %u checks\n", g_checks);
    return 0;
}
