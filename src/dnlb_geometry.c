#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "cpu_state.h"
#include "mod_plugins.h"
#include "pgxp.h"

/* The console rounds every projected corner to a whole pixel. The game keeps the corners in a table and copies them
 * into packets. These hooks carry the exact corners along that way, for the renderer only. */

#define DNLB_PLUGIN_ID "dnlb.geometry"
#define DNLB_DEBUG_COMMAND "dnlb_geometry"

static const uint32_t DNLB_OBJECT_TABLE_STORE = 0x800101E8u; /* object table after three stores */
static const uint32_t DNLB_ROOM_TABLE_STORE = 0x80011EA8u; /* room table after three stores */
static const uint32_t DNLB_OBJECT_LINK = 0x8001070Cu; /* object draw list insertion */
static const uint32_t DNLB_ROOM_LINK = 0x80012344u; /* room draw list insertion */
static const uint32_t DNLB_FLIP = 0x80053BC4u; /* before presentation */
static const uint32_t DNLB_PHYSICAL = 0x1FFFFFFFu; /* strip the CPU segment bits */

static const uint32_t DNLB_OBJECT_TABLE_WORD = 0xADD20004u; /* instruction at the object store site */
static const uint32_t DNLB_ROOM_TABLE_WORD = 0x8CDF0070u; /* instruction at the room store site */
static const uint32_t DNLB_NEAR_CLIP_SLOT = 0x7FEu << 3; /* depth reserved for near clip walls */

static const uint32_t DNLB_ENTRY_SIZE = 8u; /* screen word followed by depth and flags */
static const uint32_t DNLB_QUAD = 0x08u; /* four corners in the GP0 command */
static const uint32_t DNLB_PACKET_COMMAND_OFFSET = 4u; /* GP0 after the packet tag */
static const uint32_t DNLB_PACKET_CORNER_OFFSET = 8u; /* first screen word after GP0 */
static const uint32_t DNLB_COLOUR_PER_CORNER = 0x10u; /* Gouraud shading */
static const uint32_t DNLB_TEXTURED = 0x04u; /* texture coordinates follow each corner */
static const uint32_t DNLB_BASE_CORNER_STRIDE = 4u; /* packed x and y */
static const uint32_t DNLB_TEXTURE_STRIDE = 4u; /* texture word */
static const uint32_t DNLB_COLOUR_STRIDE = 4u; /* next colour word */
static const uint32_t DNLB_SPLIT_CORNER_STRIDE = 12u; /* split walls are textured with a colour per corner */

/* The GTE stops at these screen positions. The true corner then lies elsewhere. */
static const int DNLB_SCREEN_MIN = -1024;
static const int DNLB_SCREEN_MAX = 1023;
/* The console does not draw a triangle with a longer side. */
static const int DNLB_MAX_WIDTH = 1023;
static const int DNLB_MAX_HEIGHT = 511;

/* The debug server runs on its own thread: it only leaves requests, and the next hook takes them. */
static atomic_int s_on;
static atomic_int s_switch_request = -1; /* -1 = none, 0 = off, 1 = on */
static atomic_int s_clear_request;

/* With light tracking a guest write does not clear an exact point. An old one could stick to a new packet at the same
 * address, so every published address is remembered. The game builds in two packet buffers in turn: one list each. */
enum { DNLB_LIST_SIZE = 65536 }; /* level 11 needs about 17,000 per picture */
static uint32_t s_written[2][DNLB_LIST_SIZE];
static unsigned s_used[2];
static int s_bank;
static int s_flipped;
static int s_paused; /* a debug pause can span table writes while light tracking stays on */

typedef struct {
    atomic_uint_least64_t saved;
    atomic_uint_least64_t lost;
    atomic_uint_least64_t packets;
    atomic_uint_least64_t whole;
    atomic_uint_least64_t not_whole;
    atomic_uint_least64_t differ;
    atomic_uint_least64_t other_commands;
    atomic_uint_least64_t near_clip_walls;
    atomic_uint_least64_t split_walls;
    atomic_uint_least64_t split_points;
    atomic_uint_least64_t split_walls_at_limit;
    atomic_uint_least64_t list_full;
    atomic_uint_least64_t too_close;
} Counts;

static Counts s_counts;

#define DNLB_C(u, v) ((u) + 8u * (v))
#define DNLB_Q(u, v, n) \
    {DNLB_C(u, v), DNLB_C((u) + (n), v), DNLB_C(u, (v) + (n)), DNLB_C((u) + (n), (v) + (n))}

/* Where the corners of the pieces of a split wall lie, in quarters of the wall: u + 8 * v. */
static const uint8_t s_quad5[4][4] = {
    DNLB_Q(0, 0, 2), DNLB_Q(2, 0, 2), DNLB_Q(0, 2, 2), DNLB_Q(2, 2, 2)
};
static const uint8_t s_quad17[16][4] = {
    DNLB_Q(0, 0, 1), DNLB_Q(1, 0, 1), DNLB_Q(0, 1, 1), DNLB_Q(1, 1, 1),
    DNLB_Q(2, 0, 1), DNLB_Q(3, 0, 1), DNLB_Q(2, 1, 1), DNLB_Q(3, 1, 1),
    DNLB_Q(0, 2, 1), DNLB_Q(1, 2, 1), DNLB_Q(0, 3, 1), DNLB_Q(1, 3, 1),
    DNLB_Q(2, 2, 1), DNLB_Q(3, 2, 1), DNLB_Q(2, 3, 1), DNLB_Q(3, 3, 1)
};
static const uint8_t s_tri5[4][4] = {
    {DNLB_C(0, 0), DNLB_C(2, 0), DNLB_C(0, 2)},
    {DNLB_C(0, 2), DNLB_C(2, 0), DNLB_C(2, 2)},
    {DNLB_C(2, 0), DNLB_C(4, 0), DNLB_C(2, 2)},
    {DNLB_C(0, 2), DNLB_C(2, 2), DNLB_C(0, 4)}
};
static const uint8_t s_tri17[16][4] = {
    {DNLB_C(0, 0), DNLB_C(1, 0), DNLB_C(0, 1)},
    {DNLB_C(0, 1), DNLB_C(1, 0), DNLB_C(1, 1)},
    {DNLB_C(1, 0), DNLB_C(2, 0), DNLB_C(1, 1)},
    {DNLB_C(0, 1), DNLB_C(1, 1), DNLB_C(0, 2)},
    {DNLB_C(2, 0), DNLB_C(3, 0), DNLB_C(2, 1)},
    {DNLB_C(2, 1), DNLB_C(3, 0), DNLB_C(3, 1)},
    {DNLB_C(3, 0), DNLB_C(4, 0), DNLB_C(3, 1)},
    {DNLB_C(2, 1), DNLB_C(3, 1), DNLB_C(2, 2)},
    {DNLB_C(0, 2), DNLB_C(1, 2), DNLB_C(0, 3)},
    {DNLB_C(0, 3), DNLB_C(1, 2), DNLB_C(1, 3)},
    {DNLB_C(1, 2), DNLB_C(2, 2), DNLB_C(1, 3)},
    {DNLB_C(0, 3), DNLB_C(1, 3), DNLB_C(0, 4)},
    {DNLB_C(0, 2), DNLB_C(1, 1), DNLB_C(1, 2)},
    {DNLB_C(1, 2), DNLB_C(1, 1), DNLB_C(2, 1)},
    {DNLB_C(1, 1), DNLB_C(2, 0), DNLB_C(2, 1)},
    {DNLB_C(1, 2), DNLB_C(2, 1), DNLB_C(2, 2)}
};

/* Only the emulation thread counts. A plain load and store is much cheaper than a locked add, and a level can have
 * 17,000 corners in a picture. */
static void count_more(atomic_uint_least64_t* counter, unsigned more)
{
    atomic_store_explicit(counter, atomic_load_explicit(counter, memory_order_relaxed) + more, memory_order_relaxed);
}

static void clear_counts(void)
{
    atomic_uint_least64_t* const all[] = {
        &s_counts.saved, &s_counts.lost, &s_counts.packets, &s_counts.whole, &s_counts.not_whole, &s_counts.differ,
        &s_counts.other_commands, &s_counts.near_clip_walls, &s_counts.split_walls, &s_counts.split_points,
        &s_counts.split_walls_at_limit, &s_counts.list_full, &s_counts.too_close
    };
    for (unsigned i = 0; i < sizeof all / sizeof all[0]; ++i) atomic_store_explicit(all[i], 0, memory_order_relaxed);
}

static void forget_lists(void)
{
    s_flipped = 0;
    s_bank = 0;
    s_used[0] = 0;
    s_used[1] = 0;
}

static void drop_points(int bank)
{
    while (s_used[bank]) pgxp_invalidate_word(s_written[bank][--s_used[bank]]);
}

static void take_requests(void)
{
    if (atomic_load_explicit(&s_clear_request, memory_order_relaxed) &&
        atomic_exchange_explicit(&s_clear_request, 0, memory_order_relaxed)) {
        clear_counts();
    }
    if (atomic_load_explicit(&s_switch_request, memory_order_relaxed) < 0) return;
    const int on = atomic_exchange_explicit(&s_switch_request, -1, memory_order_relaxed);
    s_paused = !on && (s_paused || atomic_load_explicit(&s_on, memory_order_relaxed));
    if (on) {
        pgxp_set_manual_transport(1);
    } else {
        drop_points(0);
        drop_points(1);
    }
    atomic_store_explicit(&s_on, on, memory_order_relaxed);
}

/* Flip runs before the picture is shown, so it only sets a mark. The first hook of the next picture drops the older
 * points: only then is that packet buffer free, and nothing new is in it. */
static int ready(void)
{
    take_requests();
    if (!atomic_load_explicit(&s_on, memory_order_relaxed) || !pgxp_active()) return 0;
    if (s_flipped) {
        s_flipped = 0;
        pgxp_set_manual_transport(1); /* the near clip may have switched it off */
        s_bank ^= 1;
        drop_points(s_bank);
    }
    return 1;
}

static int has_room(unsigned count)
{
    if (s_used[s_bank] + count <= DNLB_LIST_SIZE) return 1;
    count_more(&s_counts.list_full, 1);
    return 0;
}

/* Call has_room first. */
static void remember(uint32_t address)
{
    s_written[s_bank][s_used[s_bank]++] = address;
}

/* The game has just stored three projected corners in its table. */
static void table_corners(struct CPUState* cpu, uint32_t pc)
{
    static const unsigned gpr_table[3] = {17u, 19u, 21u};
    unsigned saved = 0;
    (void)pc;
    const int active = ready();
    if (!active && !(s_paused && pgxp_active())) return;

    for (unsigned i = 0; i < 3u; ++i) {
        const uint32_t address = cpu->gpr[14] + DNLB_ENTRY_SIZE * i;
        pgxp_invalidate_word(address);
        if (!active) continue;
        saved += pgxp_store_flagged_gte_sxy(address, (uint8_t)(12u + i), cpu->gte_data[12u + i],
                                            cpu->gpr[gpr_table[i]]) != 0;
    }
    if (!active) return;
    count_more(&s_counts.saved, saved);
    count_more(&s_counts.lost, 3u - saved);
}

static void flip(struct CPUState* cpu, uint32_t pc)
{
    (void)cpu;
    (void)pc;
    s_flipped = 1;
}

static int at_limit(uint32_t word)
{
    const int x = (int16_t)word;
    const int y = (int16_t)(word >> 16);
    return x <= DNLB_SCREEN_MIN || x >= DNLB_SCREEN_MAX || y <= DNLB_SCREEN_MIN || y >= DNLB_SCREEN_MAX;
}

static int too_large(uint32_t a, uint32_t b)
{
    const int width = (int16_t)a - (int16_t)b;
    const int height = (int16_t)(a >> 16) - (int16_t)(b >> 16);
    return width > DNLB_MAX_WIDTH || width < -DNLB_MAX_WIDTH || height > DNLB_MAX_HEIGHT || height < -DNLB_MAX_HEIGHT;
}

typedef enum { NORMAL, OVERSIZE, CLAMPED } ScreenBounds;

typedef struct {
    unsigned count;
    uint32_t destination[4];
    uint32_t words[4];
    PGXPNativeWord exact[4];
} Polygon;

/* Near clipping can expand a beam at the camera across the picture. Keep the console's rejection
 * for both triangles. Only clamping also spoils the inputs to the wall subdivision. */
static ScreenBounds screen_bounds(const Polygon* p)
{
    for (unsigned i = 0; i < p->count; ++i) {
        if (at_limit(p->words[i])) return CLAMPED;
    }
    for (unsigned i = 0; i < p->count; ++i) {
        for (unsigned k = i + 1u; k < p->count; ++k) {
            if (i == 0u && k == 3u) continue; /* absent from both 012 and 123 */
            if (too_large(p->words[i], p->words[k])) return OVERSIZE;
        }
    }
    return NORMAL;
}

/* The texture midpoint is halfway in the world. Undo perspective before averaging. */
static void place_corner(uint32_t address, const Polygon* p, unsigned cell)
{
    const unsigned u = cell & 7u, v = cell >> 3u;
    unsigned weights[4];
    if (p->count == 4u) {
        weights[0] = (4u - u) * (4u - v);
        weights[1] = u * (4u - v);
        weights[2] = (4u - u) * v;
        weights[3] = u * v;
    } else {
        weights[0] = 4u * (4u - u - v);
        weights[1] = 4u * u;
        weights[2] = 4u * v;
    }
    double x = 0, y = 0, z = 0;
    for (unsigned i = 0; i < p->count; ++i) {
        const double depth = weights[i] / 16.0 * p->exact[i].word.z;
        z += depth;
        x += depth * p->exact[i].word.x16;
        y += depth * p->exact[i].word.y16;
    }
    remember(address);
    psx_mod_pgxp_place_vertex(address, psx_mod_read_word(address), (int32_t)(x / z), (int32_t)(y / z), (float)z);
}

static void split_wall(const CPUState* cpu, const Polygon* p, unsigned total, int place)
{
    const uint32_t size = cpu->gpr[22]; /* s6 is the distance between packets */
    if (!size) return;
    const uint8_t (*map)[4] = p->count == 4u ? (total == 5u ? s_quad5 : s_quad17)
                                             : (total == 5u ? s_tri5 : s_tri17);
    const unsigned points = (total - 1u) * p->count;
    if (place) place = has_room(points); /* partial walls show cracks */
    for (unsigned k = 1; k < total; ++k) {
        const uint32_t first = cpu->gpr[2] + k * size + DNLB_PACKET_CORNER_OFFSET;
        for (unsigned i = 0; i < p->count; ++i) {
            const uint32_t address = first + DNLB_SPLIT_CORNER_STRIDE * i;
            if (place) place_corner(address, p, map[k - 1u][i]);
            else pgxp_invalidate_word(address);
        }
    }
    if (place) count_more(&s_counts.split_points, points);
}

/* s0 points to the byte indices, t6 to the table and v0 to the finished packet. */
static int match_words(const CPUState* cpu, uint32_t command, Polygon* p, uint32_t* source)
{
    const unsigned step = DNLB_BASE_CORNER_STRIDE +
                          ((command & DNLB_TEXTURED) ? DNLB_TEXTURE_STRIDE : 0u) +
                          ((command & DNLB_COLOUR_PER_CORNER) ? DNLB_COLOUR_STRIDE : 0u);
    const uint32_t indices = psx_mod_read_word(cpu->gpr[16]);
    p->count = (command & DNLB_QUAD) ? 4u : 3u;
    for (unsigned i = 0; i < p->count; ++i) {
        const unsigned corner = (indices >> (8u * i)) & 255u;
        source[i] = cpu->gpr[14] + DNLB_ENTRY_SIZE * corner;
        p->destination[i] = cpu->gpr[2] + DNLB_PACKET_CORNER_OFFSET + step * i;
        p->words[i] = psx_mod_read_word(source[i]);
        if (psx_mod_read_word(p->destination[i]) != p->words[i]) return 0;
    }
    return 1;
}

static int capture_exact(Polygon* p, const uint32_t* source)
{
    for (unsigned i = 0; i < p->count; ++i) pgxp_invalidate_word(p->destination[i]);
    if (!pgxp_native_capture_words(source, p->words, p->exact, p->count)) return 0;
    for (unsigned i = 0; i < p->count; ++i) {
        if (!p->exact[i].word.valid || !p->exact[i].word.z) return 0;
    }
    return 1;
}

static int publish(const Polygon* p)
{
    if (!has_room(p->count)) return 0;
    if (!pgxp_native_publish_words(p->destination, p->exact, p->count)) return 0;
    for (unsigned i = 0; i < p->count; ++i) remember(p->destination[i]);
    return 1;
}

static void packet_link(struct CPUState* cpu, uint32_t pc)
{
    if (!ready()) return;
    if (cpu->gpr[21] == DNLB_NEAR_CLIP_SLOT) {
        count_more(&s_counts.near_clip_walls, 1);
        return;
    }
    const uint32_t command = psx_mod_read_word(cpu->gpr[2] + DNLB_PACKET_COMMAND_OFFSET) >> 24;
    if ((command >> 5) != 1u) {
        count_more(&s_counts.other_commands, 1);
        return;
    }
    count_more(&s_counts.packets, 1);
    Polygon p;
    uint32_t source[4];
    if (!match_words(cpu, command, &p, source)) {
        count_more(&s_counts.differ, 1);
        return;
    }

    /* Only rooms use s7 as a packet count. Objects keep flags there. */
    const unsigned total = cpu->gpr[23];
    const int split = (pc & DNLB_PHYSICAL) == (DNLB_ROOM_LINK & DNLB_PHYSICAL) && (total == 5u || total == 17u);
    if (!capture_exact(&p, source)) {
        count_more(&s_counts.not_whole, 1);
        if (split) split_wall(cpu, &p, total, 0);
        return;
    }
    count_more(&s_counts.whole, 1);
    const ScreenBounds bounds = screen_bounds(&p);
    if (bounds != NORMAL) count_more(&s_counts.too_close, 1);
    const int allow_pieces = bounds == NORMAL ? publish(&p) : bounds == OVERSIZE;
    if (!split) return;
    if (allow_pieces || bounds == CLAMPED) count_more(&s_counts.split_walls, 1);
    if (bounds == CLAMPED) count_more(&s_counts.split_walls_at_limit, 1);
    split_wall(cpu, &p, total, allow_pieces);
}

/* A plan that omits this plugin never calls activate. */
static void session_reset(void)
{
    atomic_store_explicit(&s_on, 0, memory_order_relaxed);
    atomic_store_explicit(&s_switch_request, -1, memory_order_relaxed);
    s_paused = 0;
    forget_lists();
}

static void activate(void)
{
    session_reset();
    if (!psx_mod_option_bool(!psx_mod_option_is("mode", "original"), "DNLB_GEOMETRY")) return;
    pgxp_mod_request(1, 0, 0); /* no CPU mode, no exact culling: both need the full tracking */
    pgxp_set_manual_transport(1);
    atomic_store_explicit(&s_on, 1, memory_order_relaxed);
}

static unsigned long long count_value(const atomic_uint_least64_t* counter)
{
    return (unsigned long long)atomic_load_explicit(counter, memory_order_relaxed);
}

static int debug_command(const char* args, char* reply, int capacity)
{
    if (args && strcmp(args, "clear") == 0) {
        atomic_store_explicit(&s_clear_request, 1, memory_order_relaxed);
    } else if (args && strcmp(args, "0") == 0) {
        atomic_store_explicit(&s_switch_request, 0, memory_order_relaxed);
    } else if (args && strcmp(args, "1") == 0) {
        atomic_store_explicit(&s_switch_request, 1, memory_order_relaxed);
    }

    if (!reply || capacity <= 0) return 0;
    const int used = snprintf(reply, (size_t)capacity,
        "{\"on\":%d,\"corners_saved\":%llu,\"corners_lost\":%llu,\"packets\":%llu,"
        "\"whole\":%llu,\"not_whole\":%llu,\"different_words\":%llu,"
        "\"other_commands\":%llu,\"near_clip_walls\":%llu,\"split_walls\":%llu,"
        "\"split_points\":%llu,\"split_walls_at_limit\":%llu,\"list_full\":%llu,\"too_close\":%llu}",
        atomic_load_explicit(&s_on, memory_order_relaxed),
        count_value(&s_counts.saved), count_value(&s_counts.lost),
        count_value(&s_counts.packets), count_value(&s_counts.whole),
        count_value(&s_counts.not_whole), count_value(&s_counts.differ),
        count_value(&s_counts.other_commands), count_value(&s_counts.near_clip_walls),
        count_value(&s_counts.split_walls), count_value(&s_counts.split_points),
        count_value(&s_counts.split_walls_at_limit), count_value(&s_counts.list_full),
        count_value(&s_counts.too_close));
    if (used >= 0 && used < capacity) return used;
    /* Half a JSON object is of no use: reply with an empty one, or with nothing. */
    return snprintf(reply, (size_t)capacity, "%s", capacity > 2 ? "{}" : "");
}

PSX_MOD_CONSTRUCTOR(dnlb_register_geometry)
{
    (void)psx_mod_register_command(DNLB_DEBUG_COMMAND, debug_command);
    (void)psx_mod_register_activation_plugin(DNLB_PLUGIN_ID, activate);
    (void)psx_mod_register_session_reset_plugin(DNLB_PLUGIN_ID, session_reset);
    (void)psx_mod_register_savestate_plugin(DNLB_PLUGIN_ID, forget_lists); /* the framework drops the points */
    (void)psx_mod_register_instruction_plugin(DNLB_PLUGIN_ID, DNLB_OBJECT_TABLE_STORE,
                                               DNLB_OBJECT_TABLE_WORD, table_corners);
    (void)psx_mod_register_instruction_plugin(DNLB_PLUGIN_ID, DNLB_ROOM_TABLE_STORE,
                                               DNLB_ROOM_TABLE_WORD, table_corners);
    (void)psx_mod_register_function_entry_plugin(DNLB_PLUGIN_ID, DNLB_OBJECT_LINK, packet_link);
    (void)psx_mod_register_function_entry_plugin(DNLB_PLUGIN_ID, DNLB_ROOM_LINK, packet_link);
    (void)psx_mod_register_function_entry_plugin(DNLB_PLUGIN_ID, DNLB_FLIP, flip);
}
