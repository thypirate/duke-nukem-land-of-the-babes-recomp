#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "cpu_state.h"
#include "mod_plugins.h"
#include "dnlb_near_clip.h"

/* The framework draws a margin at both sides of the 512x240 picture, but the game leaves out everything outside its own
 * view rectangle. This plugin widens that rectangle while the game draws the level, and puts it back for the HUD. */

#define DNLB_PLUGIN_ID "dnlb.widescreen"

/* x, y, width and height of the view, signed halfwords. The game writes them again before every world draw. */
static const uint32_t DNLB_VIEW_RECT = 0x8010B558u;
/* word: 0 one view, 1 vertical, 2 horizontal, 3 diagonal split. */
static const uint32_t DNLB_VIEW_SPLIT = 0x8010ADA8u;
/* word: goes up by one per field (1/60 second). */
static const uint32_t DNLB_FIELD_COUNTER = 0x80073DD4u;
/* draws rooms, objects and effects of one view. */
static const uint32_t DNLB_WORLD_RENDERER = 0x8004BB28u;
/* the next routine that Draw calls. HUD and texts follow it. */
static const uint32_t DNLB_AFTER_WORLD = 0x800549E0u;
/* waits for fields and presents a picture. */
static const uint32_t DNLB_FLIP = 0x80053BC4u;
/* return address of the Flip before the first picture of a scene. Nothing was drawn for it. */
static const uint32_t DNLB_SCENE_START_RETURN = 0x800B08D8u;
/* Draw is part of the game code. The menu code uses the same memory. */
static const uint32_t DNLB_DRAW = 0x800CAC94u;
static const uint32_t DNLB_DRAW_FIRST_WORD = 0x27BDFFB8u;
/* PutDispEnv: puts a picture on screen. Flip does it from one place, the loading picture and the logos from others. */
static const uint32_t DNLB_SHOW_PICTURE = 0x8005C700u;
static const uint32_t DNLB_FLIP_SHOW_RETURN = 0x800520C0u;
/* The packet memory has two halves. When the game enters the half that the GPU still draws, it calls this routine,
 * which waits for the GPU. The renderers do that in the middle of the world. */
static const uint32_t DNLB_GPU_WAIT = 0x80013C08u;
/* the first instruction after the wait: lw ra,68(sp). */
static const uint32_t DNLB_GPU_WAIT_END = 0x80013C7Cu;
static const uint32_t DNLB_GPU_WAIT_END_WORD = 0x8FBF0044u;

enum { FULL_X = -256, FULL_Y = -120, FULL_WIDTH = 512, FULL_HEIGHT = 240 };

/* A scene stays wide this many fields after its last picture. */
static const uint32_t DNLB_SCENE_FIELDS = 12u;

static int s_active;    /* an aspect wider than 4:3 is chosen */
static int s_widened;   /* the rectangle is ours until it is put back */
static int s_gate_ours; /* the CPU gate was shut and we opened it */
static int s_gate_paused; /* we shut it again while the game waits for the GPU */
static uint32_t s_scene_field; /* the field of the last wide world draw */
static int s_drawn_wide; /* the world was drawn in one full view since the last Flip */
static int s_shown_wide; /* the picture on screen is such a picture */

/* The debug server runs on its own thread and may not read guest RAM or the renderer: it reads only these. */
static atomic_int s_wide_scene; /* the last world draw was one full view */
static atomic_int s_debug_margin;
static atomic_int s_last_rectangle[4];
static _Atomic uint64_t s_pictures_widened;
static _Atomic uint64_t s_put_back_after_world;
static _Atomic uint64_t s_put_back_at_flip;
static _Atomic uint64_t s_gate_opened;
static _Atomic uint64_t s_gate_pauses;

static int game_loaded(void)
{
    return psx_mod_read_word(DNLB_DRAW) == DNLB_DRAW_FIRST_WORD;
}

static int in_wide_scene(void)
{
    return s_active && s_wide_scene && game_loaded() &&
           psx_mod_read_word(DNLB_FIELD_COUNTER) - s_scene_field <= DNLB_SCENE_FIELDS;
}

/* While the game loads, the last picture stays on screen for as long as the disc needs. It keeps its wide shape until
 * another picture takes its place. */
static int held_picture(void)
{
    if (in_wide_scene()) return PSX_MOD_SCENE_RELEASE;
    return s_active && s_shown_wide ? PSX_MOD_SCENE_HOLD : PSX_MOD_SCENE_UNTIL_FLIP;
}

static void close_our_gate(void)
{
    s_gate_paused = 0;
    if (!s_gate_ours) return;
    psx_mod_set_guest_cycle_scale_gate(0);
    s_gate_ours = 0;
}

static void world_entry(struct CPUState* cpu, uint32_t address)
{
    (void)cpu;
    (void)address;
    if (!s_active) return;
    /* Smooth Motion nests Draw and Flip. Each view starts with a fresh rectangle even after missed cleanup. */
    const int margin = psx_mod_widescreen_x_margin();
    s_debug_margin = margin;
    s_widened = 0;
    close_our_gate();
    s_wide_scene = 0;
    s_drawn_wide = 0;
    if (!game_loaded()) return;

    int rect[4];
    for (uint32_t i = 0; i < 4u; ++i) {
        rect[i] = (int16_t)psx_mod_read_half(DNLB_VIEW_RECT + i * 2u);
        s_last_rectangle[i] = rect[i];
    }
    if (rect[0] != FULL_X || rect[1] != FULL_Y || rect[2] != FULL_WIDTH || rect[3] != FULL_HEIGHT) return;
    if (psx_mod_read_word(DNLB_VIEW_SPLIT) != 0u) return;
    s_scene_field = psx_mod_read_word(DNLB_FIELD_COUNTER);
    s_wide_scene = 1;
    s_drawn_wide = 1;
    if (margin <= 0) return;
    psx_mod_write_half(DNLB_VIEW_RECT, (uint16_t)(FULL_X - margin));
    psx_mod_write_half(DNLB_VIEW_RECT + 4u, (uint16_t)(FULL_WIDTH + 2 * margin));
    s_widened = 1;
    ++s_pictures_widened;

    /* The wider view costs the game more CPU time: without help it updates less often.
     * When Smooth Motion holds the gate open, it is not ours to close. */
    if (psx_mod_guest_cycle_scale() <= 1u) {
        psx_mod_set_guest_cycle_scale_gate(1);
        s_gate_ours = 1;
        ++s_gate_opened;
    }
}

/* The wait has a fixed length in console time. With the gate open it would cost the PC eight times the work. */
static void gpu_wait_entry(struct CPUState* cpu, uint32_t address)
{
    (void)cpu;
    (void)address;
    if (!s_gate_ours) return;
    close_our_gate();
    s_gate_paused = 1;
    ++s_gate_pauses;
}

static void gpu_wait_end(struct CPUState* cpu, uint32_t address)
{
    (void)cpu;
    (void)address;
    if (!s_gate_paused) return;
    s_gate_paused = 0;
    if (psx_mod_guest_cycle_scale() > 1u) return;
    psx_mod_set_guest_cycle_scale_gate(1);
    s_gate_ours = 1;
}

/* The level 1 opening skips Draw and the routine after the world, but still calls Flip. */
static void cleanup_entry(struct CPUState* cpu, uint32_t address)
{
    if (!s_active) return;
    if (address == DNLB_FLIP) {
        dnlb_near_clip_flip();
        if (s_drawn_wide || cpu->gpr[31] != DNLB_SCENE_START_RETURN) s_shown_wide = s_drawn_wide;
        s_drawn_wide = 0;
    }
    if (!in_wide_scene()) s_wide_scene = 0;
    /* With the menu code loaded, the rectangle's address holds something else. */
    if (s_widened && game_loaded()) {
        psx_mod_write_half(DNLB_VIEW_RECT, (uint16_t)FULL_X);
        psx_mod_write_half(DNLB_VIEW_RECT + 4u, (uint16_t)FULL_WIDTH);
        if (address == DNLB_FLIP) ++s_put_back_at_flip;
        else ++s_put_back_after_world;
    }
    s_widened = 0;
    close_our_gate();
}

static void show_picture_entry(struct CPUState* cpu, uint32_t address)
{
    (void)address;
    if (cpu->gpr[31] != DNLB_FLIP_SHOW_RETURN) s_shown_wide = 0;
}

static void forget_picture(void)
{
    s_wide_scene = 0;
    s_drawn_wide = 0;
    s_shown_wide = 0;
    s_widened = 0;
    s_gate_ours = 0;
    s_gate_paused = 0;
}

/* The saved gate can be open even when the new session uses 4:3. */
static void after_load(void)
{
    forget_picture();
    psx_mod_set_guest_cycle_scale_gate(0);
    dnlb_near_clip_after_load();
}

/* A plan that omits this plugin never calls activate. Reset host state only. */
static void session_reset(void)
{
    forget_picture();
    s_active = 0;
    s_debug_margin = 0;
    dnlb_near_clip_reset();
}

static void activate(void)
{
    session_reset();
    s_active = psx_mod_apply_widescreen_options("DNLB_WIDESCREEN", "DNLB_SIDE_FILL", "DNLB_MOVIE_FIT", NULL);
    const int fill_gaps = psx_mod_option_bool(
        psx_mod_option_is("fill_gaps", "false") == 0, "DNLB_NEAR_CLIP");
    dnlb_near_clip_activate(s_active && fill_gaps);
    if (!s_active) return;
    psx_mod_set_world_scene_predicate(in_wide_scene);
    psx_mod_set_retained_scene_predicate(held_picture);
}

static int debug_command(const char* args, char* reply, int capacity)
{
    if (args && strcmp(args, "clear") == 0) {
        s_pictures_widened = 0;
        s_put_back_after_world = 0;
        s_put_back_at_flip = 0;
        s_gate_opened = 0;
        s_gate_pauses = 0;
    }
    if (!reply || capacity <= 0) return 0;
    const int used = snprintf(reply, (size_t)capacity,
        "{\"margin\":%d,\"scene\":%d,\"widened\":%llu,\"put_back_after_world\":%llu,\"put_back_at_flip\":%llu,"
        "\"gate_opened\":%llu,\"gate_pauses\":%llu,\"last_rectangle\":[%d,%d,%d,%d]}",
        (int)s_debug_margin, (int)s_wide_scene, (unsigned long long)s_pictures_widened,
        (unsigned long long)s_put_back_after_world, (unsigned long long)s_put_back_at_flip,
        (unsigned long long)s_gate_opened, (unsigned long long)s_gate_pauses, (int)s_last_rectangle[0],
        (int)s_last_rectangle[1], (int)s_last_rectangle[2], (int)s_last_rectangle[3]);
    if (used >= 0 && used < capacity) return used;
    /* Half a JSON object is of no use: reply with an empty one, or with nothing. */
    return snprintf(reply, (size_t)capacity, "%s", capacity > 2 ? "{}" : "");
}

PSX_MOD_CONSTRUCTOR(dnlb_register_widescreen) {
    (void)psx_mod_register_command("dnlb_widescreen", debug_command);
    (void)psx_mod_register_session_reset_plugin(DNLB_PLUGIN_ID, session_reset);
    (void)psx_mod_register_activation_plugin(DNLB_PLUGIN_ID, activate);
    (void)psx_mod_register_savestate_plugin(DNLB_PLUGIN_ID, after_load);
    /* The runtime accepts one hook per address per plugin id. Smooth Motion has its own id. */
    (void)psx_mod_register_function_entry_plugin(DNLB_PLUGIN_ID, DNLB_WORLD_RENDERER, world_entry);
    (void)psx_mod_register_function_entry_plugin(DNLB_PLUGIN_ID, DNLB_AFTER_WORLD, cleanup_entry);
    (void)psx_mod_register_function_entry_plugin(DNLB_PLUGIN_ID, DNLB_FLIP, cleanup_entry);
    (void)psx_mod_register_function_entry_plugin(DNLB_PLUGIN_ID, DNLB_SHOW_PICTURE, show_picture_entry);
    (void)psx_mod_register_function_entry_plugin(DNLB_PLUGIN_ID, DNLB_GPU_WAIT, gpu_wait_entry);
    (void)psx_mod_register_instruction_plugin(DNLB_PLUGIN_ID, DNLB_GPU_WAIT_END, DNLB_GPU_WAIT_END_WORD,
                                              gpu_wait_end);
}
