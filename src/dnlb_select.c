#include "cpu_state.h"
#include "dnlb_smooth.h"
#include "mod_plugins.h"

#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* A short press of Select takes the next weapon. Select held for 0.3 seconds opens the inventory page, which the game
 * opens at once. The next weapon is found and drawn in the same way as with the game's own quick bar (Circle). */

#define DNLB_PLUGIN_ID "dnlb.select"
#define DNLB_DEBUG_COMMAND "dnlb_select"
#define DNLB_PLAYERS 2u
#define DNLB_WEAPONS 17u

/* Runs once per player in every Draw, a0 = player record. Smooth Motion draws twice per update. */
static const uint32_t DNLB_PLAYER_ITEMS = 0x80082194u;
/* In that routine: andi s1,v0,3. v0 is the state of Select, s0 the player record. The page opens if s1 is 1. */
static const uint32_t DNLB_PAGE_TEST = 0x80082408u;
static const uint32_t DNLB_PAGE_TEST_WORD = 0x30510003u;

/* Per player a pointer to the state of Select. Bits 0 and 1: 0 up, 1 just pressed, 2 just released, 3 held. */
static const uint32_t DNLB_SELECT_POINTERS = 0x801091A8u;
/* Decoded pad words, 0x54 bytes per player. The states of L3 and Start are words 2 and 4. */
static const uint32_t DNLB_PADS = 0x80108FE0u;
static const uint32_t DNLB_PAD_BYTES = 0x54u;
static const uint32_t DNLB_FIELD_COUNTER = 0x80073DD4u;
static const uint32_t DNLB_GAME_STATE = 0x8007018Cu; /* halfword, bit 0x100: no quick bar */
static const uint32_t DNLB_WEAPON_SOUND = 0x80070024u;
static const uint32_t DNLB_ANIMATION_FLAGS = 0x8006E1ACu; /* one word per animation, bit 0x20: no weapon change */

/* The game's own routines, with the return addresses of its next-weapon loop. */
static const uint32_t DNLB_WEAPON_ID = 0x8007EDA8u; /* a0 player, a1 weapon */
static const uint32_t DNLB_WEAPON_ID_RETURN = 0x80036704u;
static const uint32_t DNLB_WEAPON_USABLE = 0x800362C0u; /* a0 player, a1 id */
static const uint32_t DNLB_WEAPON_USABLE_RETURN = 0x80036728u;
static const uint32_t DNLB_PLAY_SOUND = 0x80057898u;
static const uint32_t DNLB_PLAY_SOUND_RETURN = 0x800366B4u;

/* Player record. */
enum {
    DNLB_MODE = 0x14,          /* bits 3 to 8 */
    DNLB_ANIMATION = 0x5C,
    DNLB_FLAGS = 0x240,
    DNLB_STATE = 0x248,
    DNLB_INDEX = 0x24F,
    DNLB_LOCKED = 0x2A9,
    DNLB_WEAPON = 0x308,       /* 8 bytes per weapon, bit 0: Duke has it */
    DNLB_WEAPON_STATE = 0x47C, /* 2: in the hand */
    DNLB_WEAPON_IN_HAND = 0x47D,
    DNLB_WEAPON_CHOSEN = 0x47E,
};
#define DNLB_FLAG_DRAW 0x4u    /* draw the chosen weapon */
#define DNLB_FLAGS_BUSY 0x241u /* inventory page, quick bar */
#define DNLB_FLAG_QUICK_BAR 0x200u
#define DNLB_HOLD_FIELDS 18u

enum { DNLB_UP, DNLB_PRESSED, DNLB_RELEASED, DNLB_HELD };

static struct {
    uint32_t pressed_at;
    uint8_t armed;     /* Select is down, and neither the weapon nor the page was asked for yet */
    uint8_t open_page; /* the page test of this update answers "pressed" */
    uint8_t draw;      /* the chosen weapon still has to be drawn */
} s_player[DNLB_PLAYERS];
static _Atomic unsigned long long s_taps, s_changes, s_pages;
static _Atomic int s_on;

static unsigned select_state(unsigned index)
{
    const uint32_t pointer = psx_mod_read_word(DNLB_SELECT_POINTERS + 4u * index);
    return pointer ? psx_mod_read_word(pointer) & 3u : DNLB_UP;
}

static int other_button_down(unsigned index)
{
    const uint32_t pad = DNLB_PADS + DNLB_PAD_BYTES * index;
    return ((psx_mod_read_word(pad + 8u) | psx_mod_read_word(pad + 16u)) & 1u) != 0;
}

/* The rules of the game for its quick bar. */
static int may_change_weapon(uint32_t player)
{
    return (psx_mod_read_word(player + DNLB_FLAGS) & DNLB_FLAGS_BUSY) == 0 &&
           (psx_mod_read_half(DNLB_GAME_STATE) & 0x100u) == 0 && psx_mod_read_byte(player + DNLB_STATE) != 8u &&
           psx_mod_read_byte(player + DNLB_LOCKED) == 0 &&
           ((psx_mod_read_word(player + DNLB_MODE) >> 3) & 0x3Fu) != 0x19u;
}

static int choose_next_weapon(struct CPUState* cpu, uint32_t player)
{
    const unsigned chosen = psx_mod_read_byte(player + DNLB_WEAPON_CHOSEN);
    if (chosen >= DNLB_WEAPONS) return 0;
    for (unsigned step = 1u; step < DNLB_WEAPONS; ++step) {
        const unsigned weapon = (chosen + step) % DNLB_WEAPONS;
        if ((psx_mod_read_half(player + DNLB_WEAPON + 8u * weapon) & 1u) == 0) continue;
        const uint32_t id = psx_mod_call_guest(cpu, DNLB_WEAPON_ID, DNLB_WEAPON_ID_RETURN, player, weapon, 0u, 0u);
        if (psx_mod_call_guest(cpu, DNLB_WEAPON_USABLE, DNLB_WEAPON_USABLE_RETURN, player, id, 0u, 0u) == 0) continue;
        const uint32_t sound = (uint32_t)(int32_t)(int16_t)psx_mod_read_half(DNLB_WEAPON_SOUND);
        psx_mod_call_guest(cpu, DNLB_PLAY_SOUND, DNLB_PLAY_SOUND_RETURN, sound, 0u, 0u, 0u);
        psx_mod_write_byte(player + DNLB_WEAPON_CHOSEN, (uint8_t)weapon);
        return 1;
    }
    return 0;
}

/* The game drops the wish for another weapon while an animation forbids the change. Here it waits for the end. */
static void draw_chosen_weapon(uint32_t player, unsigned index)
{
    const uint32_t flags = psx_mod_read_word(player + DNLB_FLAGS);
    if (flags & DNLB_FLAG_QUICK_BAR) s_player[index].draw = 0; /* the bar does it when it closes */
    if (!s_player[index].draw || !may_change_weapon(player)) return;
    const int32_t animation = (int16_t)psx_mod_read_half(player + DNLB_ANIMATION);
    if (psx_mod_read_word(DNLB_ANIMATION_FLAGS + 4u * (uint32_t)animation) & 0x20u) return;
    s_player[index].draw = 0;
    if (psx_mod_read_byte(player + DNLB_WEAPON_STATE) == 2u &&
        psx_mod_read_byte(player + DNLB_WEAPON_IN_HAND) == psx_mod_read_byte(player + DNLB_WEAPON_CHOSEN))
        return;
    psx_mod_write_word(player + DNLB_FLAGS, flags | DNLB_FLAG_DRAW);
    ++s_changes;
}

static void player_items_entry(struct CPUState* cpu, uint32_t address)
{
    (void)address;
    const uint32_t player = cpu->gpr[4];
    const unsigned index = psx_mod_read_byte(player + DNLB_INDEX);
    if (index >= DNLB_PLAYERS) return;
    s_player[index].open_page = 0;
    if (!s_on || dnlb_smooth_extra_picture()) return; /* changes made there would be lost */
    const unsigned state = select_state(index);
    const uint32_t now = psx_mod_read_word(DNLB_FIELD_COUNTER);
    if (state == DNLB_PRESSED) {
        s_player[index].armed = may_change_weapon(player);
        s_player[index].pressed_at = now;
    }
    /* Select + L3 opens the menu of this port, Start + Select restarts the game. */
    if (other_button_down(index)) s_player[index].armed = 0;
    if (s_player[index].armed && state == DNLB_HELD && now - s_player[index].pressed_at >= DNLB_HOLD_FIELDS) {
        s_player[index].armed = 0;
        s_player[index].open_page = 1;
    }
    if (s_player[index].armed && (state == DNLB_RELEASED || state == DNLB_UP)) {
        s_player[index].armed = 0;
        ++s_taps;
        if (may_change_weapon(player) && choose_next_weapon(cpu, player)) s_player[index].draw = 1;
    }
    draw_chosen_weapon(player, index);
}

static void page_test(struct CPUState* cpu, uint32_t address)
{
    (void)address;
    if (!s_on) return;
    const unsigned index = psx_mod_read_byte(cpu->gpr[16] + DNLB_INDEX);
    const int open = index < DNLB_PLAYERS && s_player[index].open_page;
    cpu->gpr[2] = (cpu->gpr[2] & ~3u) | (open ? DNLB_PRESSED : DNLB_UP);
    if (open) ++s_pages;
}

static void forget_presses(void)
{
    memset(s_player, 0, sizeof s_player);
}

static void reset_session(void)
{
    forget_presses();
    s_taps = s_changes = s_pages = 0;
    s_on = 0;
}

static void apply_option(void)
{
    s_on = psx_mod_option_bool(!psx_mod_option_is("mode", "original"), "DNLB_SELECT");
    forget_presses();
}

static int option_changed(const char* option_id, const char* value)
{
    (void)option_id;
    (void)value;
    apply_option();
    return 1;
}

static int debug_command(const char* args, char* reply, int capacity)
{
    if (args && strcmp(args, "0") == 0) s_on = 0;
    if (args && strcmp(args, "1") == 0) s_on = 1;
    if (!reply || capacity <= 0) return 0;
    const int used = snprintf(reply, (size_t)capacity, "{\"on\":%d,\"taps\":%llu,\"changes\":%llu,\"pages\":%llu}",
                              s_on, s_taps, s_changes, s_pages);
    if (used >= 0 && used < capacity) return used;
    return snprintf(reply, (size_t)capacity, "%s", capacity > 2 ? "{}" : "");
}

PSX_MOD_CONSTRUCTOR(dnlb_register_select)
{
    (void)psx_mod_register_command(DNLB_DEBUG_COMMAND, debug_command);
    (void)psx_mod_register_activation_plugin(DNLB_PLUGIN_ID, apply_option);
    (void)psx_mod_register_session_reset_plugin(DNLB_PLUGIN_ID, reset_session);
    (void)psx_mod_register_savestate_plugin(DNLB_PLUGIN_ID, forget_presses);
    (void)psx_mod_register_option_changed_plugin(DNLB_PLUGIN_ID, option_changed);
    (void)psx_mod_register_function_entry_plugin(DNLB_PLUGIN_ID, DNLB_PLAYER_ITEMS, player_items_entry);
    (void)psx_mod_register_instruction_plugin(DNLB_PLUGIN_ID, DNLB_PAGE_TEST, DNLB_PAGE_TEST_WORD, page_test);
}
