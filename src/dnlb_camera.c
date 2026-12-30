#include "cpu_state.h"
#include "mod_plugins.h"

#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* The game's follow camera takes two angles from the player record. This plugin adds the right stick's offsets to them
 * while the camera routine runs and puts the old angles back, so the rest of the game never sees them. */

#define DNLB_PLUGIN_ID "dnlb.camera"
#define DNLB_DEBUG_COMMAND "dnlb_camera"

/* a1 points to the player whose camera the game updates. */
static const uint32_t DNLB_CAMERA_START = 0x8004E394u;
/* Every exit passes through this instruction. */
static const uint32_t DNLB_CAMERA_END = 0x8004EA30u;
/* lw ra, 0xb0(sp) restores the return address. */
static const uint32_t DNLB_CAMERA_END_WORD = 0x8FBF00B0u;
/* First player record. */
static const uint32_t DNLB_PLAYER_FIRST = 0x800E9D00u;
/* Distance between the two player records. */
static const uint32_t DNLB_PLAYER_STRIDE = 0x96Cu;
enum { DNLB_PLAYER_COUNT = 2 };
/* First decoded pad, 21 signed words per pad. */
static const uint32_t DNLB_DECODED_PADS = 0x80108FE0u;
/* Distance between decoded pads. */
static const uint32_t DNLB_PAD_STRIDE = 0x54u;
/* Right is positive. */
static const uint32_t DNLB_RIGHT_STICK_X_WORD = 17u;
/* Down is positive. */
static const uint32_t DNLB_RIGHT_STICK_Y_WORD = 18u;
/* Follow yaw, one turn per 4096 units. */
static const uint32_t DNLB_YAW_OFFSET = 0x890u;
/* Follow pitch, also a halfword. */
static const uint32_t DNLB_PITCH_OFFSET = 0x892u;
/* One byte per player. R1 selects mode 1. */
static const uint32_t DNLB_VIEW_MODE_OFFSET = 0x24Au;
/* Only normal play accepts camera input. */
static const uint32_t DNLB_NORMAL_VIEW = 2u;

static const int DNLB_FULL_TURN = 4096;
static const int DNLB_HALF_TURN = DNLB_FULL_TURN / 2;
static const int DNLB_DEAD_ZONE = 24;
static const int DNLB_STICK_LIMIT = 127;
static const int DNLB_PITCH_LIMIT = 250;
static const int DNLB_RELEASE_DIVISOR = 8;
static const int DNLB_VIEW_DIVISOR = 2;

typedef struct {
    const char* name;
    int yaw_step;
    int pitch_step;
} Speed;

static const Speed s_normal = {"normal", 64, 24};
static const Speed s_slow = {"slow", 40, 15};
static const Speed s_fast = {"fast", 96, 36};

typedef struct {
    _Atomic int yaw;
    _Atomic int pitch;
} PlayerCamera;

static PlayerCamera s_players[DNLB_PLAYER_COUNT];
/* The game finishes one view before starting the next. a1 need not survive the call. */
static uint32_t s_record;
static uint16_t s_old_yaw, s_old_pitch;

static _Atomic unsigned long long s_calls, s_turned_calls, s_put_back, s_other_view_calls, s_forgotten;
static _Atomic(const Speed*) s_speed = &s_normal;
static _Atomic int s_invert_x, s_invert_y, s_on;
static _Atomic int s_clear_request, s_reset_offsets, s_switch_request;
enum { SWITCH_ON = 1, SWITCH_OFF = 2 };

static void clear_counts(void)
{
    s_calls = s_turned_calls = s_put_back = s_other_view_calls = s_forgotten = 0;
}

static void clear_offsets(void)
{
    for (unsigned i = 0; i < DNLB_PLAYER_COUNT; ++i) {
        s_players[i].yaw = 0;
        s_players[i].pitch = 0;
    }
}

static void take_requests(void)
{
    if (atomic_exchange(&s_clear_request, 0)) clear_counts();
    const int request = atomic_exchange(&s_switch_request, 0);
    if (request) s_on = request & SWITCH_ON;
    /* Off then on between hooks still cancels both turns. Keep the saved angles until the end hook. */
    if (atomic_exchange(&s_reset_offsets, 0) || (request & SWITCH_OFF)) clear_offsets();
}

static int stick_axis(uint32_t player, uint32_t word)
{
    const uint32_t address = DNLB_DECODED_PADS +
        player * DNLB_PAD_STRIDE + word * 4u;
    const int32_t raw = (int32_t)psx_mod_read_word(address);
    int value = raw;
    if (value < -DNLB_STICK_LIMIT) value = -DNLB_STICK_LIMIT;
    if (value > DNLB_STICK_LIMIT) value = DNLB_STICK_LIMIT;
    const int magnitude = value < 0 ? -value : value;
    if (magnitude <= DNLB_DEAD_ZONE) return 0;
    int mapped = (magnitude - DNLB_DEAD_ZONE) * DNLB_STICK_LIMIT /
                 (DNLB_STICK_LIMIT - DNLB_DEAD_ZONE);
    if (value < 0) mapped = -mapped;
    return mapped;
}

static int ease_to_zero(int value, int divisor)
{
    if (!value) return 0;
    int step = value / divisor;
    if (!step) step = value > 0 ? 1 : -1;
    return value - step;
}

static int wrap_yaw(int yaw)
{
    return ((yaw + DNLB_HALF_TURN) & (DNLB_FULL_TURN - 1)) - DNLB_HALF_TURN;
}

static int player_index(uint32_t record)
{
    if (record == DNLB_PLAYER_FIRST) return 0;
    if (record == DNLB_PLAYER_FIRST + DNLB_PLAYER_STRIDE) return 1;
    return -1;
}

static void update_offsets(PlayerCamera* player, unsigned index, uint32_t record)
{
    int divisor = DNLB_RELEASE_DIVISOR;
    if (psx_mod_read_byte(record + DNLB_VIEW_MODE_OFFSET) != DNLB_NORMAL_VIEW) {
        ++s_other_view_calls;
        divisor = DNLB_VIEW_DIVISOR;
    } else {
        int x = stick_axis(index, DNLB_RIGHT_STICK_X_WORD);
        int y = stick_axis(index, DNLB_RIGHT_STICK_Y_WORD);
        /* Even a deflection too small for a whole step holds the other axis in place. */
        if (x || y) {
            const Speed* speed = s_speed;
            if (s_invert_x) x = -x;
            if (s_invert_y) y = -y;
            player->yaw = wrap_yaw(player->yaw + x * speed->yaw_step / DNLB_STICK_LIMIT);
            int pitch = player->pitch - y * speed->pitch_step / DNLB_STICK_LIMIT;
            if (pitch > DNLB_PITCH_LIMIT) pitch = DNLB_PITCH_LIMIT;
            if (pitch < -DNLB_PITCH_LIMIT) pitch = -DNLB_PITCH_LIMIT;
            player->pitch = pitch;
            return;
        }
    }
    player->yaw = ease_to_zero(player->yaw, divisor);
    player->pitch = ease_to_zero(player->pitch, divisor);
}

static void turn_camera(uint32_t record, const PlayerCamera* player)
{
    if (!player->yaw && !player->pitch) return;
    s_record = record;
    s_old_yaw = psx_mod_read_half(record + DNLB_YAW_OFFSET);
    s_old_pitch = psx_mod_read_half(record + DNLB_PITCH_OFFSET);
    psx_mod_write_half(record + DNLB_YAW_OFFSET, (uint16_t)(s_old_yaw + player->yaw));
    psx_mod_write_half(record + DNLB_PITCH_OFFSET, (uint16_t)(s_old_pitch + player->pitch));
    ++s_turned_calls;
}

static void camera_start(struct CPUState* cpu, uint32_t address)
{
    (void)address;
    take_requests();
    /* A second entry means the previous call was abandoned. Its RAM may have been replaced. */
    if (s_record) {
        ++s_forgotten;
        s_record = 0;
    }
    if (!s_on) return;
    const uint32_t record = cpu->gpr[5];
    const int index = player_index(record);
    if (index < 0) return;
    ++s_calls;
    PlayerCamera* player = &s_players[index];
    update_offsets(player, index, record);
    turn_camera(record, player);
}

static void camera_end(struct CPUState* cpu, uint32_t address)
{
    (void)cpu;
    (void)address;
    take_requests();
    if (!s_record) return;
    psx_mod_write_half(s_record + DNLB_YAW_OFFSET, s_old_yaw);
    psx_mod_write_half(s_record + DNLB_PITCH_OFFSET, s_old_pitch);
    s_record = 0;
    ++s_put_back;
}

/* The loaded game has its own angles. Keep options, counts and pending debug requests. */
static void savestate_loaded(void)
{
    s_record = 0;
    clear_offsets();
}

static void reset_session(void)
{
    savestate_loaded();
    clear_counts();
    s_switch_request = s_clear_request = s_reset_offsets = s_on = 0;
}

static void apply_option(void)
{
    const int enabled = psx_mod_option_bool(!psx_mod_option_is("mode", "original"), "DNLB_CAMERA");
    if (!enabled) s_reset_offsets = 1;
    s_on = enabled;
    s_speed = psx_mod_option_is("speed", "slow") ? &s_slow :
              psx_mod_option_is("speed", "fast") ? &s_fast : &s_normal;
    s_invert_x = psx_mod_option_is("invert_x", "true");
    s_invert_y = psx_mod_option_is("invert_y", "true");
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
    if (args && strcmp(args, "clear") == 0) {
        s_clear_request = 1;
    } else if (args && strcmp(args, "0") == 0) {
        s_switch_request = SWITCH_OFF;
    } else if (args && strcmp(args, "1") == 0) {
        atomic_fetch_or(&s_switch_request, SWITCH_ON);
    }

    if (!reply || capacity <= 0) return 0;
    const Speed* speed = s_speed;
    const int used = snprintf(reply, (size_t)capacity,
        "{\"on\":%d,\"speed\":\"%s\",\"calls\":%llu,\"turned_calls\":%llu,"
        "\"put_back\":%llu,\"other_view_calls\":%llu,\"forgotten\":%llu,"
        "\"yaw\":[%d,%d],\"pitch\":[%d,%d]}",
        s_on, speed->name, s_calls, s_turned_calls, s_put_back, s_other_view_calls, s_forgotten,
        (int)s_players[0].yaw, (int)s_players[1].yaw,
        (int)s_players[0].pitch, (int)s_players[1].pitch);
    if (used >= 0 && used < capacity) return used;
    return snprintf(reply, (size_t)capacity, "%s", capacity > 2 ? "{}" : "");
}

PSX_MOD_CONSTRUCTOR(dnlb_register_camera)
{
    (void)psx_mod_register_command(DNLB_DEBUG_COMMAND, debug_command);
    (void)psx_mod_register_activation_plugin(DNLB_PLUGIN_ID, apply_option);
    (void)psx_mod_register_session_reset_plugin(DNLB_PLUGIN_ID, reset_session);
    (void)psx_mod_register_savestate_plugin(DNLB_PLUGIN_ID, savestate_loaded);
    (void)psx_mod_register_option_changed_plugin(DNLB_PLUGIN_ID, option_changed);
    (void)psx_mod_register_function_entry_plugin(DNLB_PLUGIN_ID, DNLB_CAMERA_START, camera_start);
    (void)psx_mod_register_instruction_plugin(DNLB_PLUGIN_ID, DNLB_CAMERA_END,
                                               DNLB_CAMERA_END_WORD, camera_end);
}
