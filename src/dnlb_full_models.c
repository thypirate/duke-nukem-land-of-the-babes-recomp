#include "cpu_state.h"
#include "mod_plugins.h"

#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* The game gives some characters a simpler model when they are far away. One routine per character and update compares
 * the character's distance with the limits of its type. This plugin shows that routine a distance of 0, so the game
 * itself goes back to the full model, and then puts the true distance back. */

#define DNLB_PLUGIN_ID "dnlb.full-models"
#define DNLB_DEBUG_COMMAND "dnlb_full_models"

/* a0 points to the character. */
static const uint32_t DNLB_CHOICE_START = 0x80041600u;
/* Every exit passes through this instruction. */
static const uint32_t DNLB_CHOICE_END = 0x80041744u;
/* lw ra, 28(sp) restores the return address. */
static const uint32_t DNLB_CHOICE_END_WORD = 0x8FBF001Cu;
/* Distance to the camera, a signed halfword that the draw code stores. */
static const uint32_t DNLB_DISTANCE_OFFSET = 0x25Cu;

/* The routine never calls itself. a0 does not survive it. */
static uint32_t s_character;
static uint16_t s_distance;

static _Atomic unsigned long long s_calls, s_put_back, s_forgotten;
static _Atomic int s_on;

static void put_back(void)
{
    if (!s_character) return;
    psx_mod_write_half(s_character + DNLB_DISTANCE_OFFSET, s_distance);
    s_character = 0;
    ++s_put_back;
}

static void choice_start(struct CPUState* cpu, uint32_t address)
{
    (void)address;
    /* A second entry means the previous call was abandoned. Its RAM may have been replaced. */
    if (s_character) {
        ++s_forgotten;
        s_character = 0;
    }
    if (!s_on) return;
    const uint32_t character = cpu->gpr[4];
    const uint16_t distance = psx_mod_read_half(character + DNLB_DISTANCE_OFFSET);
    ++s_calls;
    if (!distance) return;
    s_character = character;
    s_distance = distance;
    psx_mod_write_half(character + DNLB_DISTANCE_OFFSET, 0);
}

static void choice_end(struct CPUState* cpu, uint32_t address)
{
    (void)cpu;
    (void)address;
    put_back();
}

/* The loaded game has its own distances. */
static void savestate_loaded(void)
{
    s_character = 0;
}

static void reset_session(void)
{
    savestate_loaded();
    s_calls = s_put_back = s_forgotten = 0;
    s_on = 0;
}

/* Switched off, the game chooses by distance again at its next update. */
static void apply_option(void)
{
    s_on = psx_mod_option_bool(!psx_mod_option_is("mode", "original"), "DNLB_FULL_MODELS");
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
    const int used = snprintf(reply, (size_t)capacity,
        "{\"on\":%d,\"calls\":%llu,\"put_back\":%llu,\"forgotten\":%llu}", s_on, s_calls, s_put_back, s_forgotten);
    if (used >= 0 && used < capacity) return used;
    return snprintf(reply, (size_t)capacity, "%s", capacity > 2 ? "{}" : "");
}

PSX_MOD_CONSTRUCTOR(dnlb_register_full_models)
{
    (void)psx_mod_register_command(DNLB_DEBUG_COMMAND, debug_command);
    (void)psx_mod_register_activation_plugin(DNLB_PLUGIN_ID, apply_option);
    (void)psx_mod_register_session_reset_plugin(DNLB_PLUGIN_ID, reset_session);
    (void)psx_mod_register_savestate_plugin(DNLB_PLUGIN_ID, savestate_loaded);
    (void)psx_mod_register_option_changed_plugin(DNLB_PLUGIN_ID, option_changed);
    (void)psx_mod_register_function_entry_plugin(DNLB_PLUGIN_ID, DNLB_CHOICE_START, choice_start);
    (void)psx_mod_register_instruction_plugin(DNLB_PLUGIN_ID, DNLB_CHOICE_END,
                                               DNLB_CHOICE_END_WORD, choice_end);
}
