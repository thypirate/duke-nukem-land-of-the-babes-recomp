#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "cpu_state.h"
#include "gpu_gl_renderer.h"
#include "gpu_render.h"
#include "mod_plugins.h"
#include "pgxp.h"

#include "dnlb_near_clip.h"

/* The game drops room walls that cross the camera. Reproject them without screen clamps
 * and draw them behind the room so they fill only gaps in wide views.
 * It still draws a near wall with all corners in front of the camera, but the clamps pull its corners inwards: the wall
 * is too small and leaves a black gap beside it. Give that wall its true corners in the game's own place. */

#define DNLB_PLUGIN_ID "dnlb.widescreen"
#define DNLB_DEBUG_COMMAND "dnlb_near_clip"

static const uint32_t DNLB_TRIANGLE_TEST = 0x80011FE0u; /* Room triangle visibility filter */
static const uint32_t DNLB_QUAD_TEST = 0x80012100u; /* Room quad visibility filter */
static const uint32_t DNLB_LINK_ENTRY = 0x80012344u; /* Finished packet before ordering */
static const uint32_t DNLB_VIEW_WIDTH = 0x8010B55Cu; /* Signed width of the current view */
static const int DNLB_NORMAL_WIDTH = 512;           /* 4:3, and each view of a split screen: nothing to fill */

static const uint32_t DNLB_MESH_CORNER_OFFSET = 28u; /* First packed vertex in the mesh */
static const uint32_t DNLB_CONTEXT_LEFT_RIGHT = 28u; /* Signed horizontal bounds */
static const uint32_t DNLB_CONTEXT_TOP_BOTTOM = 32u; /* Signed vertical bounds */
static const uint32_t DNLB_CONTEXT_MODE = 84u; /* Room draw mode */
static const uint32_t DNLB_CONTEXT_DEPTH_LIMIT = 124u; /* Exclusive limit in s5 units */
static const uint32_t DNLB_PACKET_TRIANGLE_SIZE = 0x28u; /* Three textured vertices */
static const uint32_t DNLB_PACKET_QUAD_SIZE = 0x34u; /* Four textured vertices */
static const uint32_t DNLB_PACKET_SXY_OFFSET = 8u; /* First packed screen position */
static const uint32_t DNLB_PACKET_COMMAND_OFFSET = 4u; /* GPU command after the tag */
static const uint32_t DNLB_PACKET_CORNER_STRIDE = 12u; /* Position, texture and colour words */

static const uint32_t DNLB_VISIBLE_BOTH_SIDES = 0x200u;
static const uint32_t DNLB_LIMITS_COUNT = 0x80u;
static const uint32_t DNLB_REVERSE_VISIBLE_SIDE = 0x400u;
static const uint32_t DNLB_STATE_SIDES = 0xF0000u; /* left, right, above, below */
static const uint32_t DNLB_STATE_BEHIND = 0x100000u;
static const uint32_t DNLB_STATE_NEAR = 0x200000u;
static const uint32_t DNLB_STATE_FAR = 0x800000u;
static const uint32_t DNLB_BACK_SLOT = 0x7FEu << 3; /* draw list slot behind everything the game draws */

typedef struct {
    double x, y, z;
} Projection;

static atomic_int s_active; /* The debug server also reads the session switch. */
static atomic_int s_filling = 1;

/* The room renderer links a polygon right after its test, or skips it and tests the next one.
 * So a link can only bring the polygon tested last. */
static struct {
    unsigned count;
    int game_draws; /* the game draws this wall itself: keep its place in the draw list */
    Projection points[4];
    float near_z;
} s_pending;

/* The framework throws a marked packet away when it has no projection for it. With light tracking nothing takes the
 * mark off when the game builds another packet at the same address, so a normal polygon with the same command word
 * would be missing. The game builds in two buffers in turn: at a Flip, the packets of the picture before are drawn. */
enum { DNLB_MARKS_PER_PICTURE = 256 };
static struct {
    unsigned count;
    uint32_t word[DNLB_MARKS_PER_PICTURE];
} s_marks[2];
static unsigned s_picture; /* the list of the picture the game builds now */

static atomic_uint_least64_t s_tested, s_closer, s_filled, s_reshaped, s_linked;
static atomic_uint_least64_t s_attach_failures, s_other_sizes;

static void increment(atomic_uint_least64_t* counter)
{
    atomic_fetch_add_explicit(counter, 1, memory_order_relaxed);
}

static void forget_marks(void)
{
    s_marks[0].count = 0;
    s_marks[1].count = 0;
}

static int16_t lo16(uint32_t word)
{
    return (int16_t)word;
}

static int16_t hi16(uint32_t word)
{
    return (int16_t)(word >> 16);
}

static Projection project(const struct CPUState* cpu, uint32_t mesh_word)
{
    const uint32_t* ctrl = cpu->gte_ctrl;
    const int64_t x = (int16_t)((mesh_word & 255u) << 10);
    const int64_t y = (int16_t)((mesh_word >> 8 & 255u) << 7);
    const int64_t z = (int16_t)((mesh_word >> 16 & 255u) << 10);
    const int64_t vx = (((int64_t)(int32_t)ctrl[5] * 4096) +
                        lo16(ctrl[0]) * x + hi16(ctrl[0]) * y +
                        lo16(ctrl[1]) * z) >> 12;
    const int64_t vy = (((int64_t)(int32_t)ctrl[6] * 4096) +
                        hi16(ctrl[1]) * x + lo16(ctrl[2]) * y +
                        hi16(ctrl[2]) * z) >> 12;
    const int64_t vz = (((int64_t)(int32_t)ctrl[7] * 4096) +
                        lo16(ctrl[3]) * x + hi16(ctrl[3]) * y +
                        lo16(ctrl[4]) * z) >> 12;
    const double ox = (int32_t)ctrl[24] / 65536.0;
    const double oy = (int32_t)ctrl[25] / 65536.0;
    const double h = (uint16_t)ctrl[26];
    return (Projection){ox * vz + h * vx, oy * vz + h * vy, (double)vz};
}

static double determinant(const Projection* a, const Projection* b, const Projection* c)
{
    return a->x * (b->y * c->z - c->y * b->z)
         - a->y * (b->x * c->z - c->x * b->z)
         + a->z * (b->x * c->y - c->x * b->y);
}

static int64_t nclip(uint32_t a, uint32_t b, uint32_t c)
{
    return (int64_t)(lo16(b) - lo16(a)) * (hi16(c) - hi16(a))
         - (int64_t)(lo16(c) - lo16(a)) * (hi16(b) - hi16(a));
}

typedef struct {
    uint32_t offset[4], xy[4];
    uint32_t any_state, all_state, max_depth;
} Wall;

static int needs_projection(const struct CPUState* cpu, Wall* wall, unsigned count, unsigned h)
{
    const uint32_t indices = psx_mod_read_word(cpu->gpr[16]);
    const uint32_t projected = cpu->gpr[14];
    int looked_closer = 0;
    for (unsigned i = 0; i < count; ++i) {
        const uint32_t corner = indices >> (8u * i) & 255u;
        wall->offset[i] = corner * 8u;
        const uint32_t record = projected + wall->offset[i];
        wall->xy[i] = psx_mod_read_word(record);
        const uint32_t state = psx_mod_read_word(record + 4u);
        wall->any_state |= state;
        wall->all_state &= state;
        const uint32_t depth = state & 0xFFFFu;
        if (depth > wall->max_depth) wall->max_depth = depth;
        if (depth * 2u < h ||
            lo16(wall->xy[i]) <= -1024 || lo16(wall->xy[i]) >= 1023 ||
            hi16(wall->xy[i]) <= -1024 || hi16(wall->xy[i]) >= 1023) {
            looked_closer = 1;
        }
    }
    if (!looked_closer) return 0;
    increment(&s_closer);
    return (wall->all_state & DNLB_STATE_FAR) == 0;
}

static int intersects_view(const struct CPUState* cpu, const Wall* wall, unsigned count, unsigned h, uint32_t mode)
{
    const uint32_t mesh = cpu->gpr[4];
    const uint32_t context = cpu->gpr[6];
    double left = -512.0;
    double right = 512.0;
    double top = -120.0;
    double bottom = 120.0;
    if ((mode & DNLB_LIMITS_COUNT) != 0) {
        const uint32_t bx = psx_mod_read_word(context + DNLB_CONTEXT_LEFT_RIGHT);
        const uint32_t by = psx_mod_read_word(context + DNLB_CONTEXT_TOP_BOTTOM);
        left = lo16(bx);
        right = hi16(bx);
        top = lo16(by);
        bottom = hi16(by);
    }

    unsigned outside = 31u;
    for (unsigned i = 0; i < count; ++i) {
        s_pending.points[i] = project(
            cpu, psx_mod_read_word(mesh + DNLB_MESH_CORNER_OFFSET + wall->offset[i]));
        const Projection p = s_pending.points[i];
        outside &= (unsigned)(p.x < left * p.z)
                 | (unsigned)(p.x > right * p.z) << 1
                 | (unsigned)(p.y < top * p.z) << 2
                 | (unsigned)(p.y > bottom * p.z) << 3
                 | (unsigned)(p.z <= (double)h / 2.0) << 4;
    }
    return outside == 0;
}

/* Without this a marked packet is thrown away, or drawn with its clamped corners. */
static int can_draw_projected(void)
{
    return gr_backend() == GR_BACKEND_OPENGL && gl_renderer_projective_supported_any_target();
}

/* Is the wall really visible? Also finds out whether the game draws it. */
static int visible_face(const Wall* wall, unsigned count, uint32_t flags, uint32_t mode)
{
    /* Only ordinary quads get a second chance, with the opposite winding. */
    const int two_sided = (flags & DNLB_VISIBLE_BOTH_SIDES) != 0;
    const int reversed = (mode & DNLB_REVERSE_VISIBLE_SIDE) != 0;
    const Projection* p = s_pending.points;
    if (!two_sided) {
        const double det = determinant(&p[0], &p[1], &p[2]);
        int visible = reversed ? det < 0.0 : det > 0.0;
        if (!visible && count == 4u && !reversed) {
            visible = determinant(&p[3], &p[1], &p[2]) < 0.0;
        }
        if (!visible) return 0;
    }

    int game_draws = (wall->any_state & DNLB_STATE_BEHIND) == 0
                  && (wall->all_state & DNLB_STATE_SIDES) == 0;
    if (game_draws && !two_sided) {
        const int64_t det = nclip(wall->xy[0], wall->xy[1], wall->xy[2]);
        game_draws = reversed ? det < 0 : det > 0;
        if (!game_draws && count == 4u && !reversed) {
            game_draws = nclip(wall->xy[3], wall->xy[1], wall->xy[2]) < 0;
        }
    }
    s_pending.game_draws = game_draws;
    return 1;
}

static void accept_wall(struct CPUState* cpu, const Wall* wall, unsigned count, unsigned h)
{
    const uint32_t flags = cpu->gpr[23];
    for (unsigned i = 0; i < count; ++i) {
        cpu->gpr[9u + i] = wall->offset[i];
        cpu->gpr[17u + i] = wall->xy[i];
    }
    cpu->gpr[21] = wall->max_depth >> 2;
    cpu->gpr[23] = (flags | (wall->all_state & 0xFF000000u))
                 & ~(DNLB_STATE_BEHIND | DNLB_STATE_NEAR | DNLB_STATE_FAR);
    cpu->gpr[25] = 1u;
    s_pending.count = count;
    s_pending.near_z = h * 0.5f;
    increment(s_pending.game_draws ? &s_reshaped : &s_filled);
}

static int test_wall(struct CPUState* cpu, unsigned count)
{
    s_pending.count = 0;
    if (!s_active || !atomic_load(&s_filling)) return 0;
    if ((int16_t)psx_mod_read_half(DNLB_VIEW_WIDTH) <= DNLB_NORMAL_WIDTH) return 0;
    increment(&s_tested);

    Wall candidate = {.all_state = UINT32_MAX};
    const unsigned h = (uint16_t)cpu->gte_ctrl[26];
    if (!needs_projection(cpu, &candidate, count, h)) return 0;

    const uint32_t context = cpu->gpr[6];
    const uint32_t mode = psx_mod_read_word(context + DNLB_CONTEXT_MODE);
    if (!intersects_view(cpu, &candidate, count, h, mode)) return 0;
    const int32_t limit = (int32_t)psx_mod_read_word(context + DNLB_CONTEXT_DEPTH_LIMIT);
    if ((int32_t)(candidate.max_depth >> 2) >= limit) return 0;
    if (!visible_face(&candidate, count, cpu->gpr[23], mode)) return 0;
    /* The game's own version of a wall is better than none. */
    if (s_pending.game_draws && !can_draw_projected()) return 0;
    /* A wall whose mark cannot be remembered stays with the game. */
    if (s_marks[s_picture].count == DNLB_MARKS_PER_PICTURE) return 0;
    accept_wall(cpu, &candidate, count, h);
    return 1;
}

static int triangle(struct CPUState* cpu, uint32_t address)
{
    (void)address;
    return test_wall(cpu, 3u);
}

static int quad(struct CPUState* cpu, uint32_t address)
{
    (void)address;
    return test_wall(cpu, 4u);
}

static void link_entry(struct CPUState* cpu, uint32_t address)
{
    (void)address;
    const unsigned count = s_pending.count;
    if (!count) return;
    s_pending.count = 0;
    const uint32_t packet = cpu->gpr[2];
    const uint32_t size = count == 4u ? DNLB_PACKET_QUAD_SIZE : DNLB_PACKET_TRIANGLE_SIZE;
    if (cpu->gpr[22] != size) {
        increment(&s_other_sizes);
        return;
    }

    for (unsigned i = 0; i < count; ++i) {
        const uint32_t at = packet + DNLB_PACKET_SXY_OFFSET + DNLB_PACKET_CORNER_STRIDE * i;
        const uint32_t word = psx_mod_read_word(at);
        const Projection p = s_pending.points[i];
        if (!psx_mod_pgxp_attach_projection(at, word, (float)p.x, (float)p.y, (float)p.z, s_pending.near_z)) {
            increment(&s_attach_failures);
        }
    }
    const uint32_t command = packet + DNLB_PACKET_COMMAND_OFFSET;
    if (s_pending.game_draws) {
        /* Its clamped corners are still a wall: nothing to throw away. Only its first corner must be forgotten. */
        s_marks[s_picture].word[s_marks[s_picture].count++] = packet + DNLB_PACKET_SXY_OFFSET;
    } else {
        (void)psx_mod_pgxp_require_projection(command, psx_mod_read_word(command));
        s_marks[s_picture].word[s_marks[s_picture].count++] = command;
        cpu->gpr[21] = DNLB_BACK_SLOT;
    }
    increment(&s_linked);
}

void dnlb_near_clip_flip(void)
{
    s_picture ^= 1u;
    while (s_marks[s_picture].count) {
        pgxp_invalidate_word(s_marks[s_picture].word[--s_marks[s_picture].count]);
    }
}

void dnlb_near_clip_activate(int on)
{
    s_pending.count = 0;
    forget_marks();
    const int was_active = atomic_exchange(&s_active, on != 0);
    psx_mod_set_near_clip(on != 0);
    /* The framework resets transport before activation. Preserve other plugins' opt-in. */
    if (on || was_active) pgxp_set_manual_transport(on != 0);
}

void dnlb_near_clip_reset(void)
{
    s_pending.count = 0;
    forget_marks();
    s_active = 0;
    psx_mod_set_near_clip(0);
}

/* The framework drops all marks itself at a load. */
void dnlb_near_clip_after_load(void)
{
    s_pending.count = 0;
    forget_marks();
}

static unsigned long long read_count(const atomic_uint_least64_t* counter)
{
    return atomic_load_explicit(counter, memory_order_relaxed);
}

static int debug_command(const char* args, char* reply, int capacity)
{
    if (args && strcmp(args, "clear") == 0) {
        atomic_store(&s_tested, 0);
        atomic_store(&s_closer, 0);
        atomic_store(&s_filled, 0);
        atomic_store(&s_reshaped, 0);
        atomic_store(&s_linked, 0);
        atomic_store(&s_attach_failures, 0);
        atomic_store(&s_other_sizes, 0);
    } else if (args && strcmp(args, "0") == 0) {
        atomic_store(&s_filling, 0);
    } else if (args && strcmp(args, "1") == 0) {
        atomic_store(&s_filling, 1);
    }

    if (!reply || capacity <= 0) return 0;
    const int used = snprintf(reply, (size_t)capacity,
        "{\"on\":%d,\"polygons_tested\":%llu,\"looked_at_closer\":%llu,"
        "\"filled\":%llu,\"reshaped\":%llu,\"linked\":%llu,\"attach_failures\":%llu,"
        "\"packets_with_another_size\":%llu}",
        s_active && atomic_load(&s_filling),
        read_count(&s_tested), read_count(&s_closer), read_count(&s_filled), read_count(&s_reshaped),
        read_count(&s_linked),
        read_count(&s_attach_failures), read_count(&s_other_sizes));
    if (used >= 0 && used < capacity) return used;
    return snprintf(reply, (size_t)capacity, "%s", capacity > 2 ? "{}" : "");
}

PSX_MOD_CONSTRUCTOR(register_near_clip)
{
    (void)psx_mod_register_command(DNLB_DEBUG_COMMAND, debug_command);
    (void)psx_mod_register_function_filter_plugin(DNLB_PLUGIN_ID, DNLB_TRIANGLE_TEST, triangle);
    (void)psx_mod_register_function_filter_plugin(DNLB_PLUGIN_ID, DNLB_QUAD_TEST, quad);
    (void)psx_mod_register_function_entry_plugin(DNLB_PLUGIN_ID, DNLB_LINK_ENTRY, link_entry);
}
