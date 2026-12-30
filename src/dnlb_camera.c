#include "cpu_state.h"
#include "mod_plugins.h"

#include <math.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* The game's follow camera takes two angles from the player record. This plugin adds the right stick's offsets to them
 * while the camera routine runs and puts the old angles back.
 *
 * The view stays where the stick left it. When Duke moves or aims, he turns into the view: the offset goes into his
 * heading, and the view does not move. While he aims, the camera stands behind his shoulder. */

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
/* The left stick or the direction buttons. */
static const uint32_t DNLB_MOVE_X_WORD = 19u;
static const uint32_t DNLB_MOVE_Y_WORD = 20u;
/* Duke's heading and the heading that the game eases him towards, one turn per 4096 units. */
static const uint32_t DNLB_HEADING_OFFSET = 0x1Cu;
static const uint32_t DNLB_HEADING_TARGET_OFFSET = 0x24u;
/* The direction he aims in, a vector of length 4096, and the game's copy of it. The game makes the follow angles from it
 * at every update, but the vector itself only when a direction button is held. */
static const uint32_t DNLB_DIRECTION_OFFSET = 0x120u;
static const uint32_t DNLB_DIRECTION_COPY_OFFSET = 0x140u;
/* In the camera record: where it looks and where it stands, from Duke's place: right, down, ahead. */
static const uint32_t DNLB_LOOK_POINT_OFFSET = 0x84u;
static const uint32_t DNLB_EYE_POINT_OFFSET = 0x94u;
/* Follow yaw, one turn per 4096 units. */
static const uint32_t DNLB_YAW_OFFSET = 0x890u;
/* Follow pitch, also a halfword. */
static const uint32_t DNLB_PITCH_OFFSET = 0x892u;
/* One byte per player. R1 selects mode 1. */
static const uint32_t DNLB_VIEW_MODE_OFFSET = 0x24Au;
/* Only normal play accepts camera input. */
static const uint32_t DNLB_NORMAL_VIEW = 2u;
static const uint32_t DNLB_AIM_VIEW = 1u;

static const int DNLB_FULL_TURN = 4096;
static const int DNLB_HALF_TURN = DNLB_FULL_TURN / 2;
static const int DNLB_DEAD_ZONE = 24;
static const int DNLB_STICK_LIMIT = 127;
static const int DNLB_PITCH_LIMIT = 250;
static const int DNLB_RELEASE_DIVISOR = 8;
static const int DNLB_VIEW_DIVISOR = 2;
/* Duke turns into the view by half of what is left, at least this much, per update. */
static const int DNLB_ALIGN_STEP = 48;
static const double DNLB_DIRECTION_LENGTH = 4096.0;
/* Half a turn is 2048 units. */
static const double DNLB_UNITS_PER_RADIAN = 2048.0 / 3.14159265358979323846;
static const double DNLB_AIM_HEIGHT_LIMIT = 900.0;
/* The aim is finer than the view. */
static const int DNLB_AIM_DIVISOR = 2;
/* Behind the right shoulder. The game's own aim view stands at 0, -250, -768, inside Duke. */
static const int32_t DNLB_SHOULDER_EYE[3] = {300, -250, -1300};
static const int32_t DNLB_SHOULDER_LOOK[3] = {0, -250, 5120};

/* The game draws the player see-through when this close to his own camera: slti v0, s0, 1024. s0 is the distance, s4 the
 * player record. In the shoulder view Duke stays solid until the camera is really inside him. */
static const uint32_t DNLB_SEE_THROUGH_TEST = 0x80022CE0u;
static const uint32_t DNLB_SEE_THROUGH_WORD = 0x2A020400u;
static const int32_t DNLB_SEE_THROUGH_LIMIT = 1024;
static const int32_t DNLB_INSIDE_DUKE = 300;
/* The second reason: a mark that he is aiming. and v0, v0, v1 picks it out of the word at player + 0x240. */
static const uint32_t DNLB_AIM_MARK_TEST = 0x80022D70u;
static const uint32_t DNLB_AIM_MARK_WORD = 0x00431024u;
static const uint32_t DNLB_AIM_MARK = 0x00200000u;

typedef struct {
    const char* name;
    int yaw_step;
    int pitch_step;
} Speed;

static const Speed s_normal = {"normal", 96, 36};
static const Speed s_slow = {"slow", 64, 24};
static const Speed s_fast = {"fast", 128, 48};

typedef struct {
    _Atomic int yaw;
    _Atomic int pitch;
    /* The part of the turn that Duke's heading took over in the last update. */
    int taken;
} PlayerCamera;

static PlayerCamera s_players[DNLB_PLAYER_COUNT];
/* The game finishes one view before starting the next. a1 need not survive the call. */
static uint32_t s_record;
static uint16_t s_old_yaw, s_old_pitch;
/* The camera record with our points in it, and the game's own points. */
static uint32_t s_camera;
static uint32_t s_old_points[6];

static _Atomic unsigned long long s_calls, s_turned_calls, s_put_back, s_other_view_calls, s_forgotten;
static _Atomic(const Speed*) s_speed = &s_normal;
static _Atomic int s_invert_x, s_invert_y, s_on, s_shoulder;
/* Duke's distance in the last aim view, for the debug reply. */
static _Atomic int s_distance;
static _Atomic int s_clear_request, s_reset_offsets, s_switch_request;
enum { SWITCH_ON = 1, SWITCH_OFF = 2 };

static void clear_counts(void)
{
    s_calls = s_turned_calls = s_put_back = s_other_view_calls = s_forgotten = 0;
    s_distance = 0;
}

static void clear_offsets(void)
{
    for (unsigned i = 0; i < DNLB_PLAYER_COUNT; ++i) {
        s_players[i].yaw = 0;
        s_players[i].pitch = 0;
        s_players[i].taken = 0;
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

static void add_half(uint32_t address, int step)
{
    psx_mod_write_half(address, (uint16_t)(psx_mod_read_half(address) + step));
}

/* The view keeps its direction: from the next update on the follow angle holds this step. */
static void turn_duke(PlayerCamera* player, uint32_t record, int step)
{
    add_half(record + DNLB_HEADING_OFFSET, step);
    add_half(record + DNLB_HEADING_TARGET_OFFSET, step);
    player->taken = step;
}

static void write_direction(uint32_t record, uint32_t word, double value)
{
    const uint32_t bits = (uint32_t)(int32_t)lround(value * DNLB_DIRECTION_LENGTH);
    psx_mod_write_word(record + DNLB_DIRECTION_OFFSET + word * 4u, bits);
    psx_mod_write_word(record + DNLB_DIRECTION_COPY_OFFSET + word * 4u, bits);
}

/* Turn the aim to the side and up or down. A negative height is down, as in the game. */
static void turn_aim(uint32_t record, int turn, int raise)
{
    if (!turn && !raise) return;
    const double x = (int32_t)psx_mod_read_word(record + DNLB_DIRECTION_OFFSET);
    const double y = (int32_t)psx_mod_read_word(record + DNLB_DIRECTION_OFFSET + 4u);
    const double z = (int32_t)psx_mod_read_word(record + DNLB_DIRECTION_OFFSET + 8u);
    const double flat = hypot(x, z);
    if (flat < 1.0) return;
    const double heading = atan2(x, z) + turn / DNLB_UNITS_PER_RADIAN;
    double height = atan2(-y, flat) * DNLB_UNITS_PER_RADIAN;
    if (raise) height = fmin(fmax(height + raise, -DNLB_AIM_HEIGHT_LIMIT), DNLB_AIM_HEIGHT_LIMIT);
    height /= DNLB_UNITS_PER_RADIAN;
    write_direction(record, 0u, sin(heading) * cos(height));
    write_direction(record, 1u, -sin(height));
    write_direction(record, 2u, cos(heading) * cos(height));
}

/* Duke's body turns with the aim. */
static void aim(uint32_t record, int x, int y, const Speed* speed)
{
    const int turn = x * speed->yaw_step / (DNLB_STICK_LIMIT * DNLB_AIM_DIVISOR);
    const int raise = -y * speed->pitch_step / DNLB_STICK_LIMIT;
    if (turn) {
        add_half(record + DNLB_HEADING_OFFSET, turn);
        add_half(record + DNLB_HEADING_TARGET_OFFSET, turn);
    }
    turn_aim(record, turn, raise);
}

static void update_offsets(PlayerCamera* player, unsigned index, uint32_t record)
{
    if (player->taken) {
        player->yaw = wrap_yaw(player->yaw - player->taken);
        player->taken = 0;
    }
    const uint32_t mode = psx_mod_read_byte(record + DNLB_VIEW_MODE_OFFSET);
    const Speed* speed = s_speed;
    int x = stick_axis(index, DNLB_RIGHT_STICK_X_WORD);
    int y = stick_axis(index, DNLB_RIGHT_STICK_Y_WORD);
    if (s_invert_x) x = -x;
    if (s_invert_y) y = -y;
    if (mode != DNLB_NORMAL_VIEW) {
        ++s_other_view_calls;
        player->pitch = ease_to_zero(player->pitch, DNLB_VIEW_DIVISOR);
        if (mode != DNLB_AIM_VIEW) {
            player->yaw = ease_to_zero(player->yaw, DNLB_VIEW_DIVISOR);
            return;
        }
        if (player->yaw) {
            turn_duke(player, record, player->yaw);
            turn_aim(record, player->taken, 0);
        }
        if (s_shoulder) aim(record, x, y, speed);
        return;
    }
    if (x) player->yaw = wrap_yaw(player->yaw + x * speed->yaw_step / DNLB_STICK_LIMIT);
    if (y) {
        int pitch = player->pitch - y * speed->pitch_step / DNLB_STICK_LIMIT;
        if (pitch > DNLB_PITCH_LIMIT) pitch = DNLB_PITCH_LIMIT;
        if (pitch < -DNLB_PITCH_LIMIT) pitch = -DNLB_PITCH_LIMIT;
        player->pitch = pitch;
    } else if (!x) {
        player->pitch = ease_to_zero(player->pitch, DNLB_RELEASE_DIVISOR);
    }
    if (player->yaw && (stick_axis(index, DNLB_MOVE_X_WORD) || stick_axis(index, DNLB_MOVE_Y_WORD))) {
        int step = player->yaw / 2;
        if (step < DNLB_ALIGN_STEP && step > -DNLB_ALIGN_STEP) {
            step = player->yaw > DNLB_ALIGN_STEP ? DNLB_ALIGN_STEP :
                   player->yaw < -DNLB_ALIGN_STEP ? -DNLB_ALIGN_STEP : player->yaw;
        }
        turn_duke(player, record, step);
    }
}

static void stand_behind_shoulder(uint32_t camera, uint32_t record)
{
    if (!s_shoulder || psx_mod_read_byte(record + DNLB_VIEW_MODE_OFFSET) != DNLB_AIM_VIEW) return;
    s_camera = camera;
    for (uint32_t i = 0; i < 3u; ++i) {
        s_old_points[i] = psx_mod_read_word(camera + DNLB_LOOK_POINT_OFFSET + i * 4u);
        s_old_points[3u + i] = psx_mod_read_word(camera + DNLB_EYE_POINT_OFFSET + i * 4u);
        psx_mod_write_word(camera + DNLB_LOOK_POINT_OFFSET + i * 4u, (uint32_t)DNLB_SHOULDER_LOOK[i]);
        psx_mod_write_word(camera + DNLB_EYE_POINT_OFFSET + i * 4u, (uint32_t)DNLB_SHOULDER_EYE[i]);
    }
}

static void put_points_back(void)
{
    if (!s_camera) return;
    for (uint32_t i = 0; i < 3u; ++i) {
        psx_mod_write_word(s_camera + DNLB_LOOK_POINT_OFFSET + i * 4u, s_old_points[i]);
        psx_mod_write_word(s_camera + DNLB_EYE_POINT_OFFSET + i * 4u, s_old_points[3u + i]);
    }
    s_camera = 0;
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
    s_camera = 0;
    if (!s_on) return;
    const uint32_t record = cpu->gpr[5];
    const int index = player_index(record);
    if (index < 0) return;
    ++s_calls;
    PlayerCamera* player = &s_players[index];
    update_offsets(player, index, record);
    turn_camera(record, player);
    stand_behind_shoulder(cpu->gpr[4], record);
}

static void camera_end(struct CPUState* cpu, uint32_t address)
{
    (void)cpu;
    (void)address;
    take_requests();
    put_points_back();
    if (!s_record) return;
    psx_mod_write_half(s_record + DNLB_YAW_OFFSET, s_old_yaw);
    psx_mod_write_half(s_record + DNLB_PITCH_OFFSET, s_old_pitch);
    s_record = 0;
    ++s_put_back;
}

static int aims_over_shoulder(uint32_t record)
{
    return s_on && s_shoulder && player_index(record) >= 0 &&
           psx_mod_read_byte(record + DNLB_VIEW_MODE_OFFSET) == DNLB_AIM_VIEW;
}

/* s4 is still the player record. Only the register changes: other routines need the mark. */
static void aim_mark_test(struct CPUState* cpu, uint32_t address)
{
    (void)address;
    if (aims_over_shoulder(cpu->gpr[20])) cpu->gpr[2] &= ~DNLB_AIM_MARK;
}

static void see_through_test(struct CPUState* cpu, uint32_t address)
{
    (void)address;
    if (!aims_over_shoulder(cpu->gpr[20])) return;
    const int32_t distance = (int32_t)cpu->gpr[16];
    s_distance = distance;
    if (distance >= DNLB_INSIDE_DUKE && distance < DNLB_SEE_THROUGH_LIMIT) {
        cpu->gpr[16] = (uint32_t)DNLB_SEE_THROUGH_LIMIT;
    }
}

/* The loaded game has its own angles. Keep options, counts and pending debug requests. */
static void savestate_loaded(void)
{
    s_record = 0;
    s_camera = 0;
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
    s_shoulder = enabled && !psx_mod_option_is("aim_view", "original");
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
        "\"yaw\":[%d,%d],\"pitch\":[%d,%d],\"aim_distance\":%d}",
        s_on, speed->name, s_calls, s_turned_calls, s_put_back, s_other_view_calls, s_forgotten,
        (int)s_players[0].yaw, (int)s_players[1].yaw,
        (int)s_players[0].pitch, (int)s_players[1].pitch, (int)s_distance);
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
    (void)psx_mod_register_instruction_plugin(DNLB_PLUGIN_ID, DNLB_SEE_THROUGH_TEST,
                                               DNLB_SEE_THROUGH_WORD, see_through_test);
    (void)psx_mod_register_instruction_plugin(DNLB_PLUGIN_ID, DNLB_AIM_MARK_TEST,
                                               DNLB_AIM_MARK_WORD, aim_mark_test);
}
