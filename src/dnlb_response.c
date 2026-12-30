#include "cpu_state.h"
#include "mod_plugins.h"

#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* Duke's controls answer about one and a half times as fast. The game slows them down in two ways:
 * - His heading and aim go a quarter of the way to their target per update. Here they go a third of the way.
 * - Turning starts slowly and gets faster. Here it reaches full speed in two thirds of the time and starts one and a
 *   half times as fast.
 * The full speed stays the same. */

#define DNLB_PLUGIN_ID "dnlb.response"
#define DNLB_DEBUG_COMMAND "dnlb_response"

/* Part of a distance: a0 distance, a1 divisor. Many routines use it, the return address tells which one. */
static const uint32_t DNLB_EASE = 0x8002D47Cu;
static const uint32_t DNLB_HEADING_RETURN = 0x8009BCACu;
static const uint32_t DNLB_AIM_HEIGHT_RETURN = 0x8009BCF0u;
static const uint32_t DNLB_LEAN_RETURN = 0x8009BD10u;
static const uint32_t DNLB_FAST_DIVISOR = 3u;

/* The game's turn settings: time to full speed, first speed, full speed. Halfwords, only the first two change. */
typedef struct {
    uint32_t address;
    uint16_t time, first_speed;
    uint16_t fast_time, fast_first_speed;
} TurnSetting;

static const TurnSetting s_settings[] = {
    {0x80072868u, 100u, 400u, 67u, 600u},  /* turn on the spot */
    {0x8007286Eu, 200u, 500u, 133u, 750u}, /* turn while moving */
    {0x8007287Au, 150u, 130u, 100u, 195u}, /* aim up and down */
};

static _Atomic unsigned long long s_eased, s_settings_written;
static _Atomic int s_on;

/* The settings are in the game's RAM and so in its savestates. Checking them at every update also covers a load. */
static void write_settings(int fast)
{
    for (unsigned i = 0; i < sizeof s_settings / sizeof s_settings[0]; ++i) {
        const TurnSetting* setting = &s_settings[i];
        const uint16_t time = fast ? setting->fast_time : setting->time;
        if (psx_mod_read_half(setting->address) == time) continue;
        psx_mod_write_half(setting->address, time);
        psx_mod_write_half(setting->address + 2u, fast ? setting->fast_first_speed : setting->first_speed);
        ++s_settings_written;
    }
}

static void ease(struct CPUState* cpu, uint32_t address)
{
    (void)address;
    const uint32_t caller = cpu->gpr[31];
    if (caller != DNLB_HEADING_RETURN && caller != DNLB_AIM_HEIGHT_RETURN && caller != DNLB_LEAN_RETURN) return;
    const int fast = s_on;
    if (caller == DNLB_HEADING_RETURN) write_settings(fast);
    if (!fast) return;
    cpu->gpr[5] = DNLB_FAST_DIVISOR;
    ++s_eased;
}

static void reset_session(void)
{
    s_eased = s_settings_written = 0;
    s_on = 0;
}

static void apply_option(void)
{
    s_on = psx_mod_option_bool(!psx_mod_option_is("mode", "original"), "DNLB_RESPONSE");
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
    const int used = snprintf(reply, (size_t)capacity, "{\"on\":%d,\"eased\":%llu,\"settings_written\":%llu}",
                              s_on, s_eased, s_settings_written);
    if (used >= 0 && used < capacity) return used;
    return snprintf(reply, (size_t)capacity, "%s", capacity > 2 ? "{}" : "");
}

PSX_MOD_CONSTRUCTOR(dnlb_register_response)
{
    (void)psx_mod_register_command(DNLB_DEBUG_COMMAND, debug_command);
    (void)psx_mod_register_activation_plugin(DNLB_PLUGIN_ID, apply_option);
    (void)psx_mod_register_session_reset_plugin(DNLB_PLUGIN_ID, reset_session);
    (void)psx_mod_register_option_changed_plugin(DNLB_PLUGIN_ID, option_changed);
    (void)psx_mod_register_function_entry_plugin(DNLB_PLUGIN_ID, DNLB_EASE, ease);
}
