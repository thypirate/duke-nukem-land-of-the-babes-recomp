#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cpu_state.h"
#include "mod_plugins.h"
#include "dnlb_blend.h"
#include "dnlb_smooth.h"

#define DNLB_PLUGIN_ID "dnlb.smooth"
#define DNLB_RAM_BYTES 0x200000u

/* Some scenes flip without calling Draw. */
static const uint32_t DNLB_DRAW = 0x800CAC94u;
/* closes the open drawing layer before the flip. */
static const uint32_t DNLB_PRE_FLIP = 0x80053A94u;
/* waits for fields and presents a picture. */
static const uint32_t DNLB_FLIP = 0x80053BC4u;
/* code immediately after the real flip. */
static const uint32_t DNLB_AFTER_FLIP = 0x80055564u;
/* VSync(n). -1 returns the field count, 0 waits for the next field. */
static const uint32_t DNLB_VSYNC = 0x8005A124u;
/* return address of the one VSync call in Flip that waits for the second field. */
static const uint32_t DNLB_FLIP_WAIT_RETURN = 0x80053C98u;
/* return address of a VSync(-1) call in Flip, used for our own query. */
static const uint32_t DNLB_FIELD_QUERY_RETURN = 0x80053C4Cu;
/* 0x80057898 and 0x80057ED0: sound start/setup calls skipped for extra draws. */
static const uint32_t DNLB_SOUND_START = 0x80057898u;
static const uint32_t DNLB_SOUND_SETUP = 0x80057ED0u;
/* match clock, countdown and score text routine. */
static const uint32_t DNLB_TEXT = 0x80028CCCu;
/* selects the text layer. It is called with argument 5. */
static const uint32_t DNLB_TEXT_LAYER = 0x80053B38u;
/* a word that makes a late Flip wait for the next field. */
static const uint32_t DNLB_FLIP_WAITS_LONGER = 0x800729B8u;
/* selects the normal drawing layer at the main-loop top. */
static const uint32_t DNLB_DRAW_LAYER = 0x80053D84u;

/* The draw list: 2048 slots of two words, the first and the last packet. A bit per slot, highest bit first, marks a slot
 * in use. Closing a layer empties the list. */
static const uint32_t DNLB_LIST_SLOTS = 0x80104F08u;
static const uint32_t DNLB_LIST_USED = 0x80104E08u;
/* puts packet a1 at the start of slot a0. */
static const uint32_t DNLB_ADD_PACKET = 0x8004208Cu;
/* where the next packet goes, and the end of the packet memory. */
static const uint32_t DNLB_NEXT_PACKET = 0x80108F10u;
static const uint32_t DNLB_PACKET_END = 0x80108F18u;

/* Logic uses five units per field between real flips, capped at eight fields. */
static const uint32_t DNLB_TIME_STEP = 0x80072988u;
/* ring position, a 16-bit value from 0 through 31. */
static const uint32_t DNLB_RING_POSITION = 0x80072986u;
/* field count at the last flip, real or extra. */
static const uint32_t DNLB_LAST_FLIP_FIELD = 0x800729A4u;
/* 32-entry ring of 32-bit time steps. */
static const uint32_t DNLB_TIME_RING = 0x8010B560u;
/* seconds in 4096ths derived from the time step. */
static const uint32_t DNLB_SECONDS_X4096 = 0x8010B4E0u;
/* milliseconds derived from the time step. */
static const uint32_t DNLB_MILLISECONDS = 0x8010B4F0u;

/* Camera and player records. */
static const uint32_t DNLB_FOLLOW_CAMERA = 0x8010A6B8u;
static const uint32_t DNLB_SCRIPT_CAMERA = 0x8010A818u;
static const uint32_t DNLB_PLAYER = 0x800E9D00u;
static const uint32_t DNLB_PLAYER_STRIDE = 0x96Cu;
static const uint32_t DNLB_CAMERA_STRIDE = 0xB0u;
static const uint32_t DNLB_PLAYER_COUNT = 0x800E7490u;
static const uint32_t DNLB_CAMERA_MODE_BIT = 0x240u;

/* Level data and objects run from the word at 0x80108F1C up to here; the stack is above. */
static const uint32_t DNLB_LEVEL_DATA_END = 0x801FF000u;

/* Object list heads and level data pointer. */
static const uint32_t DNLB_OBJECT_LIST_1 = 0x800702C4u;
static const uint32_t DNLB_OBJECT_LIST_2 = 0x800702C8u;
/* The program's own variables, with the object lists. In the middle lies the state of the scene stream, which the disc
 * interrupt writes. */
static const uint32_t DNLB_VARIABLES = 0x8006E1A0u;
static const uint32_t DNLB_STREAM_STATE = 0x800702A4u;
static const uint32_t DNLB_STREAM_STATE_END = 0x800702BCu;
static const uint32_t DNLB_VARIABLES_END = 0x80070608u;
/* Heads of the five effect lists (laser beams, sparks, glows), two words each, and the count of free effects. */
static const uint32_t DNLB_EFFECT_LISTS = 0x801098A0u;
static const uint32_t DNLB_EFFECT_LISTS_END = 0x801098CCu;
static const uint32_t DNLB_LEVEL_DATA_START_WORD = 0x80108F1Cu;
static const uint32_t DNLB_RANDOM_STATE = 0x80115DB8u;

/* Both page halfwords must be zero for play. */
static const uint32_t DNLB_PAGE_1 = 0x800E8202u;
static const uint32_t DNLB_PAGE_2 = 0x800EEA4Eu;
/* A level change invalidates the previous picture. */
static const uint32_t DNLB_LEVEL_NUMBER = 0x8006E1A4u;

/* Scenes made with the 3D engine (the opening of level 1) have their own loop at 0x800B0900. The disc delivers their
 * frames: camera, positions and the rotation of every limb, 150 / 8 = 18.75 times a second. */
static const uint32_t DNLB_WORLD = 0x8004BB28u;
static const uint32_t DNLB_SCENE_WORLD_RETURN = 0x800B0A3Cu;
static const uint32_t DNLB_SCENE_FLIP_RETURN = 0x800B0A84u;
static const uint32_t DNLB_SCENE_CAMERA = 0x800EB190u;
/* reads the camera of a scene frame. The wait for the disc is just over. */
static const uint32_t DNLB_SCENE_READ = 0x800AFFFCu;
/* number of the frame on screen, and the byte that tells that the next one is in memory. */
static const uint32_t DNLB_SCENE_FRAME = 0x800EB186u;
static const uint32_t DNLB_SCENE_NEXT_READY = 0x800702B0u;
/* The disc interrupt writes the next scene frames here, eight buffers of 0x80C bytes with their state in front. */
static const uint32_t DNLB_SCENE_BUFFERS = 0x801000E0u;
static const uint32_t DNLB_SCENE_BUFFERS_END = 0x80104150u;
/* pointers to the characters and objects of the scene, by number, 128 to 255. */
static const uint32_t DNLB_SCENE_CAST = 0x800EEA58u;
/* finds the room of a position: a0 position, a1 room before. */
static const uint32_t DNLB_FIND_ROOM = 0x800D8A0Cu;
/* makes the screen matrix at camera + 0x20. */
static const uint32_t DNLB_CAMERA_MATRIX = 0x80019DA0u;
/* a0 character, a1 matrices: works out Duke's limbs. The others get theirs while they are drawn. */
static const uint32_t DNLB_LIMBS = 0x800403CCu;
/* two routines that the scene loop calls after the world. */
static const uint32_t DNLB_SCENE_AFTER_WORLD = 0x80026884u;
static const uint32_t DNLB_SCENE_LAST_DRAW = 0x8004BF68u;
/* type records: offsets by type number, and the records. Bit 0 of the first word marks a character. */
static const uint32_t DNLB_TYPE_OFFSETS = 0x8010A978u;
static const uint32_t DNLB_TYPE_RECORDS = 0x8010A97Cu;
/* one scene frame in 1024ths, per field of 1/60 second: 1024 / 3.2. */
static const int32_t DNLB_SCENE_STEP = 320;
/* a turn of more than about 20 degrees between two frames is a camera cut. */
static const int32_t DNLB_SCENE_TURN_LIMIT = 1400;

/* An update needs less than this many fields with the gate open. Later than that the game waits for the disc. */
static const uint32_t DNLB_GATE_FIELDS = 2u;

/* Named jump limits: 1500 units for every camera, player and object axis. */
static const uint32_t DNLB_CAMERA_JUMP_LIMIT = 1500u;
static const uint32_t DNLB_OBJECT_JUMP_LIMIT = 1500u;

uint8_t* memory_get_ram_ptr(void);

static uint8_t* s_prev;
static uint8_t* s_cur;
static atomic_int s_on;
static atomic_int s_request = -1;
static int s_pending_flip;
static int s_fast;      /* the CPU gate and the GPU scale are ours */
static uint32_t s_gate_fields; /* fields since the gate was opened */
static int s_have_prev; /* s_prev holds the update before this one: extra pictures run */
static int s_nested;    /* an extra picture is being made */
static int s_drawn;     /* Draw ran since the last real flip */
static int s_two_flips; /* this update has an extra picture, so each of its flips may go after one field */
static uint32_t s_previous_level;
static uint32_t s_previous_player_count;
static uint32_t s_last_real_field;
static uint32_t s_last_flip;
static _Atomic uint64_t s_updates;
static _Atomic uint64_t s_extra_pictures;
static _Atomic uint64_t s_jumps;
static _Atomic uint64_t s_waits;
static _Atomic uint64_t s_blended_objects;
static _Atomic uint64_t s_real_fields[10];
static _Atomic uint64_t s_extra_fields[10];

struct DNLBText {
    uint32_t args[4];
    uint32_t stack_args[3];
};
static struct DNLBText s_texts[8];
static uint32_t s_text_count;

/* What the logic step has drawn: messages, hints. */
struct DNLBPacket {
    uint32_t slot;
    uint32_t first_word;
    uint32_t words;
};
static struct DNLBPacket s_packets[512];
static uint32_t s_packet_count;
static uint32_t s_packet_words[8192];

static int s_scene;         /* s_prev holds the scene frame before this one */
static int s_scene_pending; /* the game's own picture of the scene is being drawn */
static int32_t s_scene_part; /* where the last picture was between two scene frames, in 1024ths */
static uint32_t s_scene_extras;
struct DNLBRange {
    uint32_t begin;
    uint32_t end;
};
static struct DNLBRange s_blended[4096];
static uint32_t s_blended_count;
static _Atomic uint64_t s_scene_updates;
static _Atomic uint64_t s_scene_pictures;
static _Atomic uint64_t s_scene_cuts;
static _Atomic uint64_t s_scene_fields[10];

static uint32_t ram_read_word(const uint8_t* memory, uint32_t address)
{
    uint32_t value;
    memcpy(&value, memory + (address & 0x1FFFFFu), sizeof value);
    return value;
}

static uint16_t ram_read_half(const uint8_t* memory, uint32_t address)
{
    uint16_t value;
    memcpy(&value, memory + (address & 0x1FFFFFu), sizeof value);
    return value;
}

static uint32_t last_flip_field(void)
{
    return ram_read_word(memory_get_ram_ptr(), DNLB_LAST_FLIP_FIELD);
}

static int game_loaded(void)
{
    return ram_read_word(memory_get_ram_ptr(), DNLB_DRAW) == 0x27BDFFB8u;
}

/* Play, and not a page (pause, map, end of level). Nothing moves on a page. */
static int in_play(void)
{
    const uint8_t* memory = memory_get_ram_ptr();
    const uint32_t count = ram_read_word(memory, DNLB_PLAYER_COUNT);
    const uint32_t level_start = ram_read_word(memory, DNLB_LEVEL_DATA_START_WORD);
    return ram_read_half(memory, DNLB_PAGE_1) == 0 && ram_read_half(memory, DNLB_PAGE_2) == 0 &&
           (count == 1u || count == 2u) &&
           (level_start & 3u) == 0 && level_start >= 0x80110000u && level_start <= 0x801F0000u;
}

static int far_position(const uint8_t* previous, const uint8_t* current,
                        uint32_t address, uint32_t limit)
{
    for (uint32_t i = 0; i < 3u; ++i) {
        if (dnlb_far_axis(ram_read_word(previous, address + i * 4u),
                          ram_read_word(current, address + i * 4u), limit)) {
            return 1;
        }
    }
    return 0;
}

static void write_half(uint32_t address, uint16_t value)
{
    psx_mod_write_half(0x80000000u | address, value);
}

static void write_word(uint32_t address, uint32_t value)
{
    psx_mod_write_word(0x80000000u | address, value);
}

static void blend_matrix(uint32_t address)
{
    for (uint32_t i = 0; i < 9u; ++i) {
        write_half(address + i * 2u,
                   dnlb_halfmatrix(ram_read_half(s_prev, address + i * 2u),
                                   ram_read_half(s_cur, address + i * 2u)));
    }
}

static void blend_position(uint32_t address)
{
    for (uint32_t at = address; at < address + 12u; at += 4u) {
        write_word(at, dnlb_halfword(ram_read_word(s_prev, at), ram_read_word(s_cur, at)));
    }
}

static int valid_node(uint32_t node)
{
    return (node >> 24) == 0x80u && !(node & 3u) && (node & 0x1FFFFFu) <= DNLB_RAM_BYTES - 12u;
}

static int object_was_in_previous_list(const uint8_t* previous,
                                       uint32_t list_address, uint32_t object)
{
    uint32_t node = ram_read_word(previous, list_address);
    for (uint32_t visited = 0; visited < 256u; ++visited) {
        if (!valid_node(node)) break;
        if ((ram_read_word(previous, node + 8u) & 0x1FFFFFu) == object) return 1;
        node = ram_read_word(previous, node + 4u);
    }
    return 0;
}

static void blend_player(uint32_t player)
{
    uint32_t address = DNLB_PLAYER + player * DNLB_PLAYER_STRIDE;
    const uint32_t position = address + 4u;
    if (far_position(s_prev, s_cur, position, DNLB_OBJECT_JUMP_LIMIT)) {
        ++s_jumps;
        return;
    }
    blend_position(position);

    for (uint32_t joint = 0; joint < 19u; ++joint) {
        const uint32_t joint_address = address + 0x480u + joint * 0x20u;
        if (!far_position(s_prev, s_cur, joint_address + 0x14u,
                          DNLB_OBJECT_JUMP_LIMIT)) {
            blend_matrix(joint_address);
            blend_position(joint_address + 0x14u);
        } else {
            ++s_jumps;
        }
    }
}

static int blend_cameras(uint32_t player_count)
{
    int cut = 0;
    for (uint32_t player = 0; player < player_count; ++player) {
        const uint32_t player_address = DNLB_PLAYER + player * DNLB_PLAYER_STRIDE;
        const uint32_t mode_previous = ram_read_word(s_prev, player_address + DNLB_CAMERA_MODE_BIT);
        const uint32_t mode_current = ram_read_word(s_cur, player_address + DNLB_CAMERA_MODE_BIT);
        if ((mode_previous ^ mode_current) & 0x20000000u) {
            ++s_jumps;
            cut = 1;
            continue;
        }

        const uint32_t base = (mode_current & 0x20000000u) ? DNLB_SCRIPT_CAMERA : DNLB_FOLLOW_CAMERA;
        const uint32_t camera = base + player * DNLB_CAMERA_STRIDE;
        /* Draw copies the eye to +0x14 and +0x34. */
        if (far_position(s_prev, s_cur, camera + 0x64u, DNLB_CAMERA_JUMP_LIMIT)) {
            ++s_jumps;
            cut = 1;
            continue;
        }
        blend_matrix(camera);
        blend_matrix(camera + 0x20u);
        blend_position(camera + 0x64u);
    }
    return cut;
}

static void blend_objects(void)
{
    const uint32_t lists[2] = {DNLB_OBJECT_LIST_1, DNLB_OBJECT_LIST_2};
    /* Only objects in the put-back range: a blend elsewhere would stay in the game. */
    const uint32_t first = ram_read_word(s_cur, DNLB_LEVEL_DATA_START_WORD) & 0x1FFFFFu;
    const uint32_t last = (DNLB_LEVEL_DATA_END & 0x1FFFFFu) - 0x30u;
    for (uint32_t list_index = 0; list_index < 2u; ++list_index) {
        uint32_t node = ram_read_word(s_cur, lists[list_index]);
        for (uint32_t visited = 0; visited < 256u; ++visited) {
            if (!valid_node(node)) break;
            const uint32_t object = ram_read_word(s_cur, node + 8u) & 0x1FFFFFu;
            node = ram_read_word(s_cur, node + 4u);
            if (object < first || object > last || (object & 3u) != 0u ||
                ram_read_word(s_cur, object + 0x2Cu) !=
                    ram_read_word(s_prev, object + 0x2Cu)) {
                continue;
            }
            if (!object_was_in_previous_list(s_prev, lists[list_index], object)) continue;
            if (far_position(s_prev, s_cur, object + 4u, DNLB_OBJECT_JUMP_LIMIT)) {
                ++s_jumps;
                continue;
            }
            ++s_blended_objects;
            blend_position(object + 4u);
            for (uint32_t i = 0; i < 4u; ++i) {
                const uint32_t at = object + 0x1Cu + i * 2u;
                write_half(at, dnlb_halfangle(ram_read_half(s_prev, at),
                                              ram_read_half(s_cur, at)));
            }
        }
    }
}

static void put_back(uint32_t begin, uint32_t end)
{
    const uint8_t* memory = memory_get_ram_ptr();
    for (uint32_t address = begin; address < end; address += 4u) {
        const uint32_t value = ram_read_word(s_cur, address);
        if (ram_read_word(memory, address) != value) write_word(address, value);
    }
}

/* Draw steps timers, marks rooms and uses random numbers. It can also hurt or kill the player: the electric arcs of
 * level 1 do. The list heads and the list nodes must go back together. With only the nodes put back, the death in the
 * game's own Draw linked the player to himself, and the game walked that list forever. The effect lists had the same
 * fault: shards made inside Draw turned the list into a ring when a laser broke something. This also undoes the blend.
 * Outside these ranges lie the drawing buffer, the stack, sound and disc state, and data that interrupts write. */
static void put_back_draw_changes(void)
{
    put_back(DNLB_VARIABLES, DNLB_STREAM_STATE);
    put_back(DNLB_STREAM_STATE_END, DNLB_VARIABLES_END);
    /* game variables, players, HUD, level code data */
    put_back(DNLB_PLAYER_COUNT, DNLB_SCENE_BUFFERS);
    put_back(DNLB_SCENE_BUFFERS_END, DNLB_LIST_USED);
    put_back(DNLB_EFFECT_LISTS, DNLB_EFFECT_LISTS_END);
    put_back(DNLB_FOLLOW_CAMERA, 0x8010AE18u); /* cameras */
    put_back(DNLB_RANDOM_STATE, DNLB_RANDOM_STATE + 4u);
    put_back(ram_read_word(s_cur, DNLB_LEVEL_DATA_START_WORD), DNLB_LEVEL_DATA_END);
}

/* The extra flip counts as a flip for the game: take its time step out again. */
static void put_back_time(void)
{
    put_back(DNLB_TIME_RING, DNLB_TIME_RING + 32u * 4u);
    write_half(DNLB_RING_POSITION, ram_read_half(s_cur, DNLB_RING_POSITION));
    put_back(DNLB_TIME_STEP, DNLB_TIME_STEP + 4u);
    put_back(DNLB_SECONDS_X4096, DNLB_SECONDS_X4096 + 4u);
    put_back(DNLB_MILLISECONDS, DNLB_MILLISECONDS + 4u);
}

static void record_fields(_Atomic uint64_t buckets[10], uint32_t fields)
{
    buckets[fields < 9u ? fields : 9u]++;
}

static void repeat_texts(struct CPUState* cpu)
{
    psx_mod_call_guest(cpu, DNLB_TEXT_LAYER, 0x800A678Cu, 5u, 0u, 0u, 0u);
    for (uint32_t i = 0; i < s_text_count; ++i) {
        for (uint32_t k = 0; k < 3u; ++k) {
            psx_mod_write_word(cpu->gpr[29] + 16u + k * 4u, s_texts[i].stack_args[k]);
        }
        psx_mod_call_guest(cpu, DNLB_TEXT, 0x800A6A80u,
                           s_texts[i].args[0], s_texts[i].args[1],
                           s_texts[i].args[2], s_texts[i].args[3]);
    }
}

/* The logic step draws messages before Draw. They are in the picture that is flipped first, the extra one. */
static void copy_logic_packets(void)
{
    const uint8_t* memory = memory_get_ram_ptr();
    uint32_t words = 0;
    s_packet_count = 0;
    for (uint32_t slot = 0; slot < 2048u; ++slot) {
        const uint32_t used = ram_read_word(memory, DNLB_LIST_USED + (slot >> 5) * 4u);
        if (!(used & (0x80000000u >> (slot & 31u)))) continue;
        uint32_t packet = ram_read_word(memory, DNLB_LIST_SLOTS + slot * 8u);
        const uint32_t last = ram_read_word(memory, DNLB_LIST_SLOTS + slot * 8u + 4u);
        for (;;) {
            const uint32_t address = packet & 0x1FFFFCu;
            const uint32_t link = ram_read_word(memory, address);
            const uint32_t size = (link >> 24) + 1u;
            if (s_packet_count >= sizeof s_packets / sizeof s_packets[0] ||
                words + size > sizeof s_packet_words / sizeof s_packet_words[0] ||
                address + size * 4u > DNLB_RAM_BYTES) {
                return;
            }
            s_packets[s_packet_count++] = (struct DNLBPacket){slot, words, size};
            memcpy(&s_packet_words[words], memory + address, size * 4u);
            words += size;
            if (address == (last & 0x1FFFFCu)) break;
            packet = link;
        }
    }
}

/* The game's own picture gets the same packets in the same order. */
static void repeat_logic_packets(struct CPUState* cpu)
{
    uint32_t address = psx_mod_read_word(DNLB_NEXT_PACKET);
    const uint32_t end = psx_mod_read_word(DNLB_PACKET_END);
    for (uint32_t i = s_packet_count; i-- > 0u;) {
        const struct DNLBPacket* packet = &s_packets[i];
        if (address + packet->words * 4u > end) break;
        for (uint32_t k = 0; k < packet->words; ++k) {
            psx_mod_write_word(address + k * 4u, s_packet_words[packet->first_word + k]);
        }
        psx_mod_call_guest(cpu, DNLB_ADD_PACKET, 0x80028C04u, packet->slot, address, 0u, 0u);
        address += packet->words * 4u;
    }
    psx_mod_write_word(DNLB_NEXT_PACKET, address);
}

/* Two pictures in two fields need more CPU and GPU time than the console had. */
static void run_fast(void)
{
    psx_mod_set_guest_cycle_scale_gate(1);
    psx_mod_set_gpu_time_scale(64u);
    s_fast = 1;
    s_gate_fields = 0;
}

/* Once per field. A wait for the disc lasts the same console time with an open gate, but costs the PC eight times the
 * work: the picture stood still for seconds and the sound ran dry. The next Draw or Flip opens the gate again. */
static void field_passed(void)
{
    if (!s_fast || ++s_gate_fields != DNLB_GATE_FIELDS) return;
    psx_mod_set_guest_cycle_scale_gate(0);
    ++s_waits;
}

/* Back to the game's own rhythm. The next update has no older state to blend with. */
static void stop(void)
{
    if (s_fast) {
        psx_mod_set_guest_cycle_scale_gate(0);
        psx_mod_set_gpu_time_scale(1u);
        s_fast = 0;
    }
    s_drawn = 0;
    s_have_prev = 0;
    s_two_flips = 0;
    s_text_count = 0;
    s_scene = 0;
    s_scene_pending = 0;
    s_scene_part = 0;
}

static void switch_on(int on)
{
    s_on = on && s_prev && s_cur;
    if (!s_on) stop();
}

static void apply_option(void)
{
    s_request = -1;
    switch_on(psx_mod_option_bool(!psx_mod_option_is("frame_rate", "original"), "DNLB_60FPS"));
}

static void reset_state(void)
{
    stop();
    s_pending_flip = 0;
    s_nested = 0;
    s_last_real_field = last_flip_field();
}

/* The savestate holds the gate as it was when it was made, so a load can open it behind our back. */
static void after_load(void)
{
    s_fast = 1; /* stop() then closes the gate in every case */
    reset_state();
}

static void activate(void)
{
    if (!s_prev) s_prev = (uint8_t*)malloc(DNLB_RAM_BYTES);
    if (!s_cur) s_cur = (uint8_t*)malloc(DNLB_RAM_BYTES);
    reset_state();
    apply_option();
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
    /* The debug server may request a stop. Only the emulation thread owns the gate. */
    if (args && strcmp(args, "on") == 0) {
        s_request = 1;
    } else if (args && strcmp(args, "off") == 0) {
        s_request = 0;
    } else if (args && strcmp(args, "clear") == 0) {
        s_updates = s_extra_pictures = s_jumps = s_blended_objects = s_waits = 0u;
        s_scene_updates = s_scene_pictures = s_scene_cuts = 0u;
        for (int i = 0; i < 10; ++i) {
            s_scene_fields[i] = 0;
            s_real_fields[i] = 0;
            s_extra_fields[i] = 0;
        }
    }

    if (!reply || capacity <= 0) return 0;
    const int request = s_request;
    int used = snprintf(reply, (size_t)capacity,
        "{\"on\":%d,\"updates\":%llu,\"extra_pictures\":%llu,"
        "\"jumps\":%llu,\"blended_objects\":%llu,\"waits\":%llu,"
        "\"scene_updates\":%llu,\"scene_pictures\":%llu,\"scene_cuts\":%llu,"
        "\"real_fields\":[",
        request < 0 ? s_on : request, (unsigned long long)s_updates, (unsigned long long)s_extra_pictures,
        (unsigned long long)s_jumps, (unsigned long long)s_blended_objects, (unsigned long long)s_waits,
        (unsigned long long)s_scene_updates, (unsigned long long)s_scene_pictures,
        (unsigned long long)s_scene_cuts);
    for (int group = 0; group < 3; ++group) {
        for (int i = 0; i <= 10; ++i) {
            if (used < 0) return 0;
            if (used >= capacity) return capacity - 1;
            const size_t left = (size_t)(capacity - used);
            int n;
            if (i == 10) {
                n = snprintf(reply + used, left, "%s",
                             group == 0 ? "],\"extra_fields\":[" : group == 1 ? "],\"scene_fields\":[" : "]}");
            } else {
                const uint64_t value = group == 0 ? s_real_fields[i]
                                     : group == 1 ? s_extra_fields[i] : s_scene_fields[i];
                n = snprintf(reply + used, left, "%s%llu", i ? "," : "", (unsigned long long)value);
            }
            if (n < 0) return used;
            used += n;
        }
    }
    return used < capacity ? used : capacity - 1;
}

int dnlb_smooth_extra_picture(void) { return s_nested; }

static void make_extra_picture(struct CPUState* cpu, uint32_t player_count)
{
    s_nested = 1;
    s_two_flips = 1;
    copy_logic_packets();
    /* Both views share one set of players and objects in Draw. */
    if (!blend_cameras(player_count)) {
        for (uint32_t player = 0; player < player_count; ++player) blend_player(player);
        blend_objects();
    }

    /* No time passes in the extra picture, so animations inside the drawing code stand still. */
    write_word(DNLB_TIME_STEP, 0u);
    write_word(DNLB_SECONDS_X4096, 0u);
    write_word(DNLB_MILLISECONDS, 0u);
    psx_mod_call_guest(cpu, DNLB_DRAW, 0x800A677Cu, 0u, 0u, 0u, 0u);
    put_back_draw_changes();

    repeat_texts(cpu);
    psx_mod_call_guest(cpu, DNLB_PRE_FLIP, 0x800A6BF0u, 0u, 0u, 0u, 0u);
    psx_mod_call_guest(cpu, DNLB_FLIP, 0x800A6BF8u, 1u, 0u, 0u, 0u);
    if (!s_nested) return; /* A restore replaced RAM while Flip waited. */
    record_fields(s_extra_fields, last_flip_field() - s_last_real_field);
    put_back_time();
    /* Flip closed the gate. Reopen it for the game's Draw unless the option changed. */
    if (s_have_prev) run_fast();
    s_nested = 0;
    ++s_extra_pictures;

    /* The game's own Draw expects the layer that the loop selects at its top. */
    psx_mod_call_guest(cpu, DNLB_DRAW_LAYER, 0x800A64D4u, 2u, 0u, 0u, 0u);
    repeat_logic_packets(cpu);
}

/* ---- Scenes ---- */

static void remember_blend(uint32_t begin, uint32_t end)
{
    if (s_blended_count < sizeof s_blended / sizeof s_blended[0]) {
        s_blended[s_blended_count++] = (struct DNLBRange){begin, end};
    }
}

/* Only the blended values go back. What the game's own drawing changes has to stay. */
static void undo_blend(void)
{
    for (uint32_t i = 0; i < s_blended_count; ++i) put_back(s_blended[i].begin, s_blended[i].end);
    s_blended_count = 0;
}

static int room_to_remember(uint32_t ranges)
{
    return s_blended_count + ranges <= sizeof s_blended / sizeof s_blended[0];
}

static int valid_record(uint32_t pointer, uint32_t size)
{
    return pointer >= 0x80010000u && !(pointer & 3u) && pointer <= 0x80200000u - size;
}

static int scene_camera_cut(void)
{
    if (far_position(s_prev, s_cur, DNLB_SCENE_CAMERA + 0x64u, DNLB_CAMERA_JUMP_LIMIT)) return 1;
    for (uint32_t i = 0; i < 9u; ++i) {
        const int32_t d = (int16_t)ram_read_half(s_cur, DNLB_SCENE_CAMERA + i * 2u) -
                          (int16_t)ram_read_half(s_prev, DNLB_SCENE_CAMERA + i * 2u);
        if (d > DNLB_SCENE_TURN_LIMIT || d < -DNLB_SCENE_TURN_LIMIT) return 1;
    }
    return 0;
}

static void part_position(uint32_t address, int32_t part)
{
    for (uint32_t at = address; at < address + 12u; at += 4u) {
        write_word(at, dnlb_partword(ram_read_word(s_prev, at), ram_read_word(s_cur, at), part));
    }
}

static void blend_scene_camera(struct CPUState* cpu, int32_t part)
{
    remember_blend(DNLB_SCENE_CAMERA, DNLB_SCENE_CAMERA + 0x94u);
    for (uint32_t i = 0; i < 9u; ++i) {
        const uint32_t at = DNLB_SCENE_CAMERA + i * 2u;
        write_half(at, dnlb_partmatrix(ram_read_half(s_prev, at), ram_read_half(s_cur, at), part));
    }
    part_position(DNLB_SCENE_CAMERA + 0x64u, part);
    const uint32_t room = psx_mod_call_guest(cpu, DNLB_FIND_ROOM, 0x800B0100u, DNLB_SCENE_CAMERA + 0x64u,
                                             ram_read_word(s_prev, DNLB_SCENE_CAMERA + 0x90u), 0u, 0u);
    write_word(DNLB_SCENE_CAMERA + 0x90u, room);
    psx_mod_call_guest(cpu, DNLB_CAMERA_MATRIX, 0x800B0110u, DNLB_SCENE_CAMERA, DNLB_SCENE_CAMERA + 0x20u, 0u, 0u);
}

static int is_character(uint32_t type)
{
    const uint32_t offsets = ram_read_word(s_cur, DNLB_TYPE_OFFSETS);
    const uint32_t records = ram_read_word(s_cur, DNLB_TYPE_RECORDS);
    if (!valid_record(offsets, 0x10000u) || !valid_record(records, 0x10000u)) return 0;
    const uint32_t offset = ram_read_half(s_cur, offsets + type * 2u);
    return ram_read_word(s_cur, records + (offset == 0xFFFFu ? 0u : offset)) & 1u;
}

static void blend_limbs(struct CPUState* cpu, uint32_t character, uint32_t type, int32_t part)
{
    const uint32_t skeleton = ram_read_word(s_cur, character + 60u);
    if (!valid_record(skeleton, 0x1000u) || skeleton != ram_read_word(s_prev, character + 60u)) return;
    const uint32_t limbs = ram_read_word(s_cur, skeleton) & 0xFFu;
    if (limbs > 64u || !room_to_remember(limbs + 2u)) return;
    for (uint32_t limb = 0; limb < limbs; ++limb) {
        const uint32_t at = skeleton + 72u + limb * 40u;
        int32_t before[4], now[4], mixed[4];
        for (uint32_t i = 0; i < 4u; ++i) {
            before[i] = (int32_t)ram_read_word(s_prev, at + i * 4u);
            now[i] = (int32_t)ram_read_word(s_cur, at + i * 4u);
        }
        if (memcmp(before, now, sizeof now) == 0) continue;
        dnlb_partrotation(before, now, part, mixed);
        remember_blend(at, at + 16u);
        for (uint32_t i = 0; i < 4u; ++i) write_word(at + i * 4u, (uint32_t)mixed[i]);
    }
    const uint32_t matrices = ram_read_word(s_cur, character + 56u);
    if (type != 1u || !valid_record(matrices, limbs * 32u)) return;
    remember_blend(matrices, matrices + limbs * 32u);
    remember_blend(character + 16u, character + 20u);
    psx_mod_call_guest(cpu, DNLB_LIMBS, 0x800B06F0u, character, matrices, 0u, 0u);
}

static void blend_scene(struct CPUState* cpu, int32_t part)
{
    s_blended_count = 0;
    blend_scene_camera(cpu, part);
    for (uint32_t number = 128u; number < 256u; ++number) {
        const uint32_t entry = DNLB_SCENE_CAST + number * 4u;
        const uint32_t actor = ram_read_word(s_cur, entry);
        if (!valid_record(actor, 0x40u) || actor != ram_read_word(s_prev, entry)) continue;
        const uint32_t type = ram_read_half(s_cur, actor + 0x2Cu);
        if (type != ram_read_half(s_prev, actor + 0x2Cu) || !room_to_remember(2u) ||
            far_position(s_prev, s_cur, actor + 4u, DNLB_OBJECT_JUMP_LIMIT)) {
            continue;
        }
        remember_blend(actor + 4u, actor + 16u);
        part_position(actor + 4u, part);
        remember_blend(actor + 0x1Cu, actor + 0x24u);
        for (uint32_t i = 0; i < 3u; ++i) {
            const uint32_t at = actor + 0x1Cu + i * 2u;
            write_half(at, dnlb_partangle(ram_read_half(s_prev, at), ram_read_half(s_cur, at), part));
        }
        if (is_character(type)) blend_limbs(cpu, actor, type, part);
    }
}

/* Returns 0 after a restore replaced RAM while Flip waited. */
static int make_scene_picture(struct CPUState* cpu, int32_t part, int cut)
{
    s_nested = 1;
    s_two_flips = 1;
    if (!cut) blend_scene(cpu, part);
    write_word(DNLB_TIME_STEP, 0u);
    write_word(DNLB_SECONDS_X4096, 0u);
    write_word(DNLB_MILLISECONDS, 0u);
    if (psx_mod_call_guest(cpu, DNLB_WORLD, DNLB_SCENE_WORLD_RETURN, DNLB_SCENE_CAMERA, 0u, 0u, 0u)) {
        psx_mod_call_guest(cpu, DNLB_TEXT_LAYER, 0x800B0A4Cu, 0u, 0u, 0u, 0u);
        psx_mod_call_guest(cpu, DNLB_SCENE_AFTER_WORLD, 0x800B0A54u, DNLB_SCENE_CAMERA, 0u, 0u, 0u);
    }
    psx_mod_call_guest(cpu, DNLB_SCENE_LAST_DRAW, 0x800B0A5Cu, 0u, 0u, 0u, 0u);
    undo_blend();
    put_back_draw_changes();
    psx_mod_call_guest(cpu, DNLB_FLIP, DNLB_SCENE_FLIP_RETURN, 1u, 0u, 0u, 0u);
    if (!s_nested) return 0;
    put_back_time();
    if (s_scene) run_fast();
    s_nested = 0;
    s_two_flips = 0;
    ++s_scene_pictures;
    ++s_scene_extras;
    psx_mod_call_guest(cpu, DNLB_DRAW_LAYER, 0x800B0950u, 2u, 0u, 0u, 0u);
    repeat_logic_packets(cpu);
    return s_scene;
}

/* The scene loop is about to draw a new scene frame. The pictures move from the frame before to this one at an even
 * speed, and the last of them is the game's own. */
static void world_entry(struct CPUState* cpu, uint32_t address)
{
    (void)address;
    if (s_nested || cpu->gpr[31] != DNLB_SCENE_WORLD_RETURN || !game_loaded()) return;
    const int request = atomic_exchange(&s_request, -1);
    if (request >= 0) switch_on(request);
    if (!s_on) return;
    if (s_have_prev) stop();

    memcpy(s_cur, memory_get_ram_ptr(), DNLB_RAM_BYTES);
    ++s_scene_updates;
    s_pending_flip = 0;
    s_two_flips = 0;
    s_scene_extras = 0;
    s_blended_count = 0;
    uint32_t shown = last_flip_field();
    uint32_t last_shown = shown;
    if (s_scene) record_fields(s_scene_fields, shown - s_last_flip);
    s_last_real_field = shown;
    s_last_flip = shown;
    if (s_scene && s_previous_level == ram_read_word(s_cur, DNLB_LEVEL_NUMBER)) {
        const int cut = scene_camera_cut();
        s_scene_cuts += (uint64_t)cut;
        run_fast();
        copy_logic_packets();
        /* A frame too late: the next one is there already. */
        int32_t step = DNLB_SCENE_STEP;
        if (psx_mod_read_byte(DNLB_SCENE_NEXT_READY)) step += step / 8;
        /* Time spent waiting for the disc does not count. So one late frame gives a reserve for the next ones. */
        uint32_t fields = 1u;
        s_last_flip = psx_mod_call_guest(cpu, DNLB_VSYNC, DNLB_FIELD_QUERY_RETURN, 0xFFFFFFFFu, 0u, 0u, 0u);
        for (;;) {
            s_scene_part += step * (int32_t)fields;
            if (s_scene_part > 1024) s_scene_part = 1024;
            if (s_scene_part + step > 1024 + 8) break;
            if (!make_scene_picture(cpu, s_scene_part, cut)) return;
            shown = last_flip_field();
            fields = shown - s_last_flip;
            record_fields(s_scene_fields, shown - last_shown);
            s_last_flip = last_shown = shown;
            if (fields < 1u) fields = 1u;
            if (fields > 3u) fields = 3u;
        }
        if (!cut) blend_scene(cpu, s_scene_part);
        s_scene_part -= 1024;
    }
    run_fast();
    s_scene = 1;
    s_scene_pending = 1;
    s_previous_level = ram_read_word(s_cur, DNLB_LEVEL_NUMBER);
}

/* The loop's own work until the world is drawn must fit into the same field. */
static void scene_read(struct CPUState* cpu, uint32_t address)
{
    (void)cpu;
    (void)address;
    if (s_scene && !s_nested) run_fast();
}

/* The game's own picture of a scene frame is drawn. Its time step must hold all fields since its last one. */
static void scene_flip(struct CPUState* cpu)
{
    s_scene_pending = 0;
    undo_blend();
    psx_mod_set_guest_cycle_scale_gate(0);
    if (s_scene_extras) {
        if (psx_mod_call_guest(cpu, DNLB_VSYNC, DNLB_FIELD_QUERY_RETURN, 0xFFFFFFFFu, 0u, 0u, 0u) ==
            last_flip_field()) {
            psx_mod_call_guest(cpu, DNLB_VSYNC, DNLB_FIELD_QUERY_RETURN, 0u, 0u, 0u, 0u);
        }
        /* Two fields or more since the last flip: with this word set, Flip waits for one field more and counts it. The
         * filter below skips that wait. */
        const uint32_t waits = psx_mod_read_word(DNLB_FLIP_WAITS_LONGER) != 0u;
        write_word(DNLB_LAST_FLIP_FIELD, s_last_real_field + waits);
        s_two_flips = 1;
    }
    uint8_t* const older = s_prev;
    s_prev = s_cur;
    s_cur = older;
}

/* The logic of this update is done and nothing is drawn yet. */
static void draw_entry(struct CPUState* cpu, uint32_t address)
{
    (void)address;
    if (s_nested || !game_loaded()) return;
    if (s_pending_flip) {
        /* A missing after-flip hook leaves no reliable interval for the next pair. */
        reset_state();
    }
    const int request = atomic_exchange(&s_request, -1);
    if (request >= 0) switch_on(request);
    if (s_scene) stop();
    ++s_updates;
    s_drawn = 1;
    if (!s_on || !in_play()) {
        stop();
        return;
    }

    memcpy(s_cur, memory_get_ram_ptr(), DNLB_RAM_BYTES);
    const uint32_t count = ram_read_word(s_cur, DNLB_PLAYER_COUNT);
    const uint32_t level = ram_read_word(s_cur, DNLB_LEVEL_NUMBER);
    run_fast();
    if (s_have_prev && s_previous_level == level && s_previous_player_count == count) {
        make_extra_picture(cpu, count);
        if (!s_have_prev) return;
    }
    s_text_count = 0;

    uint8_t* const older = s_prev;
    s_prev = s_cur;
    s_cur = older;
    s_have_prev = 1;
    s_previous_level = level;
    s_previous_player_count = count;
}

/* The library's wait loops count passes and give up too early on a faster CPU, so the flip runs at the normal speed.
 * Scenes with their own loop (the opening of level 1) flip without Draw: they keep the game's own rhythm. */
static void flip_entry(struct CPUState* cpu, uint32_t address)
{
    (void)address;
    if (s_scene) {
        if (s_nested) {
            psx_mod_set_guest_cycle_scale_gate(0);
            return;
        }
        if (s_scene_pending && cpu->gpr[31] == DNLB_SCENE_FLIP_RETURN) {
            scene_flip(cpu);
            return;
        }
        stop();
    }
    const int drawn = s_drawn;
    if (!s_nested) {
        s_pending_flip = 1;
        s_drawn = 0;
    }
    if (!s_have_prev) return;
    if (!drawn || !game_loaded()) stop();
    else psx_mod_set_guest_cycle_scale_gate(0);
}

/* After the game's own flip: the time step holds only the fields since the extra flip. */
static void after_flip_entry(struct CPUState* cpu, uint32_t address)
{
    (void)cpu;
    (void)address;
    const uint8_t* memory = memory_get_ram_ptr();
    if (s_nested) return;
    const uint32_t field = last_flip_field();
    if (!s_pending_flip) {
        /* After a load inside Flip only this hook runs: the next interval starts here. */
        if (!s_have_prev) s_last_real_field = field;
        return;
    }
    s_pending_flip = 0;
    uint32_t fields = field - s_last_real_field;
    s_last_real_field = field;
    s_two_flips = 0;
    if (!game_loaded()) {
        stop();
        return;
    }
    record_fields(s_real_fields, fields);
    if (!s_have_prev) return;
    if (fields < 1u) fields = 1u;
    if (fields > 8u) fields = 8u;
    const uint32_t step = fields * 5u;
    const uint32_t position = ram_read_half(memory, DNLB_RING_POSITION) & 31u;
    write_word(DNLB_TIME_STEP, step);
    write_word(DNLB_TIME_RING + position * 4u, step);
    write_word(DNLB_SECONDS_X4096, (step << 12) / 300u);
    write_word(DNLB_MILLISECONDS, (step * 13653u) >> 12);
    run_fast(); /* The next logic step needs the gate open again. */
}

/* Flip waits for two fields. With an extra picture, both flips of the update may go after one. */
static int vsync_filter(struct CPUState* cpu, uint32_t address)
{
    (void)address;
    if (!s_two_flips || cpu->gpr[31] != DNLB_FLIP_WAIT_RETURN || !game_loaded()) return 0;
    const uint32_t now =
        psx_mod_call_guest(cpu, DNLB_VSYNC, DNLB_FIELD_QUERY_RETURN, 0xFFFFFFFFu, 0u, 0u, 0u);
    if (now - last_flip_field() >= 1u) {
        cpu->gpr[2] = now;
        return 1;
    }
    cpu->gpr[4] = 0u;
    return 0;
}

static int skip_sound(struct CPUState* cpu, uint32_t address)
{
    (void)address;
    if (!s_nested) return 0;
    cpu->gpr[2] = 0xFFFFFFFFu;
    return 1;
}

static int text_filter(struct CPUState* cpu, uint32_t address)
{
    (void)address;
    const uint32_t return_address = cpu->gpr[31];
    if (s_nested || !s_have_prev || s_text_count >= 8u ||
        return_address < 0x800A6950u || return_address > 0x800A6BE8u ||
        !game_loaded()) {
        return 0;
    }
    struct DNLBText* text = &s_texts[s_text_count++];
    text->args[0] = cpu->gpr[4];
    text->args[1] = cpu->gpr[5];
    text->args[2] = cpu->gpr[6];
    text->args[3] = cpu->gpr[7];
    for (uint32_t i = 0; i < 3u; ++i) {
        text->stack_args[i] =
            psx_mod_read_word(cpu->gpr[29] + 16u + i * 4u);
    }
    return 0;
}

/* The runtime accepts only one hook per address and plugin id. */
PSX_MOD_CONSTRUCTOR(dnlb_register_smooth) {
    (void)psx_mod_register_command("dnlb_smooth", debug_command);
    (void)psx_mod_register_activation_plugin(DNLB_PLUGIN_ID, activate);
    (void)psx_mod_register_option_changed_plugin(DNLB_PLUGIN_ID, option_changed);
    (void)psx_mod_register_savestate_plugin(DNLB_PLUGIN_ID, after_load);
    (void)psx_mod_register_vblank_plugin(DNLB_PLUGIN_ID, field_passed);
    (void)psx_mod_register_function_entry_plugin(DNLB_PLUGIN_ID, DNLB_DRAW, draw_entry);
    (void)psx_mod_register_function_entry_plugin(DNLB_PLUGIN_ID, DNLB_FLIP, flip_entry);
    (void)psx_mod_register_function_entry_plugin(DNLB_PLUGIN_ID, DNLB_WORLD, world_entry);
    (void)psx_mod_register_function_entry_plugin(DNLB_PLUGIN_ID, DNLB_SCENE_READ, scene_read);
    (void)psx_mod_register_function_entry_plugin(DNLB_PLUGIN_ID, DNLB_AFTER_FLIP,
                                                 after_flip_entry);
    (void)psx_mod_register_function_filter_plugin(DNLB_PLUGIN_ID, DNLB_VSYNC,
                                                   vsync_filter);
    (void)psx_mod_register_function_filter_plugin(DNLB_PLUGIN_ID, DNLB_SOUND_START,
                                                   skip_sound);
    (void)psx_mod_register_function_filter_plugin(DNLB_PLUGIN_ID, DNLB_SOUND_SETUP,
                                                   skip_sound);
    (void)psx_mod_register_function_filter_plugin(DNLB_PLUGIN_ID, DNLB_TEXT,
                                                   text_filter);
}
