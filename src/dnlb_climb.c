#include "cpu_state.h"
#include "mod_plugins.h"

#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* The game sorts whole polygons by their middle. A fence panel is much larger than Duke's limbs, so its near half can
 * count as closer than his leg, and the wire is drawn over him while he climbs. Here his limbs go a few steps forward
 * in the draw list, as long as he holds on to a surface and the camera is on his side of it. */

#define DNLB_PLUGIN_ID "dnlb.climb"
#define DNLB_DEBUG_COMMAND "dnlb_climb"

static const uint32_t DNLB_OBJECT_DRAW = 0x80010000u; /* object renderer, one model */
static const uint32_t DNLB_LIMB_RETURN = 0x80023104u; /* called for one limb of a character: s4 is his record */
static const uint32_t DNLB_LIMB_CAMERA = 248u;        /* in that caller's stack: the camera of the view */
static const uint32_t DNLB_OBJECT_LINK = 0x8001070Cu; /* puts a finished packet in the draw list, depth in s5 */

static const uint32_t DNLB_PLAYER_FIRST = 0x800E9D00u;
static const uint32_t DNLB_PLAYER_STRIDE = 0x96Cu;
static const uint32_t DNLB_PLAYERS = 2u;
static const uint32_t DNLB_PLAYER_X = 4u, DNLB_PLAYER_Z = 12u;
static const uint32_t DNLB_PLAYER_YAW = 0x1Cu;     /* 4096 is a full turn, 0 looks along z */
static const uint32_t DNLB_PLAYER_SURFACE = 0x17Cu; /* what he holds on to, -1 for nothing */
static const uint32_t DNLB_CAMERA_X = 0x14u, DNLB_CAMERA_Z = 0x1Cu;

/* 16 places in the draw list: the renderer divides the depth by 8. 4 places were enough on the fence of level 1. */
static const uint32_t DNLB_FORWARD = 16u * 8u;

static int s_limb_forward;
static _Atomic unsigned long long s_limbs, s_packets;
static _Atomic int s_on;

/* A parabola is close enough to a sine: only the sign of the sum below counts. */
static int64_t wave(uint32_t angle)
{
    const int64_t a = angle & 2047u;
    const int64_t height = a * (2048 - a);
    return (angle & 2048u) ? -height : height;
}

/* Duke faces the surface. The camera is on his side when it looks the same way. */
static int camera_behind(uint32_t player, uint32_t camera)
{
    const int64_t x = (int32_t)(psx_mod_read_word(player + DNLB_PLAYER_X) - psx_mod_read_word(camera + DNLB_CAMERA_X));
    const int64_t z = (int32_t)(psx_mod_read_word(player + DNLB_PLAYER_Z) - psx_mod_read_word(camera + DNLB_CAMERA_Z));
    const uint32_t yaw = psx_mod_read_half(player + DNLB_PLAYER_YAW);
    return x * wave(yaw) + z * wave(yaw + 1024u) > 0;
}

static void object_draw(struct CPUState* cpu, uint32_t address)
{
    (void)address;
    s_limb_forward = 0;
    if (!s_on || cpu->gpr[31] != DNLB_LIMB_RETURN) return;
    const uint32_t player = cpu->gpr[20];
    if (player != DNLB_PLAYER_FIRST && player != DNLB_PLAYER_FIRST + (DNLB_PLAYERS - 1u) * DNLB_PLAYER_STRIDE) return;
    if (psx_mod_read_half(player + DNLB_PLAYER_SURFACE) == 0xFFFFu) return;
    if (!camera_behind(player, psx_mod_read_word(cpu->gpr[29] + DNLB_LIMB_CAMERA))) return;
    s_limb_forward = 1;
    ++s_limbs;
}

/* The game itself stops at the front of the list. */
static void object_link(struct CPUState* cpu, uint32_t address)
{
    (void)address;
    if (!s_limb_forward) return;
    cpu->gpr[21] -= DNLB_FORWARD;
    ++s_packets;
}

static void reset_session(void)
{
    s_limb_forward = 0;
    s_limbs = s_packets = 0;
    s_on = 0;
}

static void savestate_loaded(void)
{
    s_limb_forward = 0;
}

static void apply_option(void)
{
    s_on = psx_mod_option_bool(!psx_mod_option_is("mode", "original"), "DNLB_CLIMB");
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
    const int used = snprintf(reply, (size_t)capacity, "{\"on\":%d,\"limbs\":%llu,\"packets\":%llu}", s_on, s_limbs,
                              s_packets);
    if (used >= 0 && used < capacity) return used;
    return snprintf(reply, (size_t)capacity, "%s", capacity > 2 ? "{}" : "");
}

PSX_MOD_CONSTRUCTOR(dnlb_register_climb)
{
    (void)psx_mod_register_command(DNLB_DEBUG_COMMAND, debug_command);
    (void)psx_mod_register_activation_plugin(DNLB_PLUGIN_ID, apply_option);
    (void)psx_mod_register_session_reset_plugin(DNLB_PLUGIN_ID, reset_session);
    (void)psx_mod_register_savestate_plugin(DNLB_PLUGIN_ID, savestate_loaded);
    (void)psx_mod_register_option_changed_plugin(DNLB_PLUGIN_ID, option_changed);
    (void)psx_mod_register_function_entry_plugin(DNLB_PLUGIN_ID, DNLB_OBJECT_DRAW, object_draw);
    (void)psx_mod_register_function_entry_plugin(DNLB_PLUGIN_ID, DNLB_OBJECT_LINK, object_link);
}
