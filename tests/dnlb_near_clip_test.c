/* Tests for src/dnlb_near_clip.c. They need no game and no disc: a 2 MB array is the console's RAM.
   Addresses, offsets and flags are written here again on purpose, so a wrong one in the plugin fails. */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "cpu_state.h"
#include "gpu_gl_renderer.h"
#include "gpu_render.h"
#include "mod_plugins.h"
#include "pgxp.h"
#include "dnlb_near_clip.h"

enum {
    MESH = 0x20000, RECORDS = 0x30000, INDICES = 0x40000, CONTEXT = 0x50000, PACKET = 0x60000
};
#define RAM(offset) (0x80000000u + (uint32_t)(offset))
#define VIEW_WIDTH 0x8010B55Cu
#define TRIANGLE_TEST 0x80011FE0u
#define QUAD_TEST 0x80012100u
#define LINK_ENTRY 0x80012344u
#define BOTH_SIDES 0x200u
#define LIMITS_COUNT 0x80u
#define REVERSED 0x400u
#define LEFT 0x10000u
#define BEHIND 0x100000u
#define FAR 0x800000u

static uint8_t g_ram[0x200000];
static uint8_t g_ram_before[0x200000];
static int g_failures;
static int g_checks;
static int g_mesh_reads;
static int g_near_clip;
static int g_near_clip_calls;
static int g_erased;            /* calls that take a mark off */
static uint32_t g_erased_sum;   /* of their addresses */
static uint32_t g_erased_last;
static int g_transport;
static int g_attach_calls;
static int g_attach_refusals;
static int g_require_calls;
static uint32_t g_require_address;
static uint32_t g_require_word;
static struct { uint32_t address, word; float x, y, z, near_z; } g_attach[8];
static GrBackend g_backend;
static int g_projective;         /* the OpenGL renderer can clip */
static PSXModCommandFn g_command;
static PSXModFunctionFilterCallback g_triangle;
static PSXModFunctionFilterCallback g_quad;
static PSXModFunctionEntryCallback g_link;
static int g_hooks;
static CPUState g_cpu;

#define CHECK(cond, name) do { \
    ++g_checks; \
    if (!(cond)) { ++g_failures; fprintf(stderr, "FAIL line %d: %s\n", __LINE__, name); } \
} while (0)

uint32_t psx_mod_read_word(uint32_t address)
{
    uint32_t value;
    const uint32_t offset = address & 0x1FFFFFu;
    if (offset >= MESH && offset < RECORDS) ++g_mesh_reads;
    memcpy(&value, g_ram + offset, sizeof value);
    return value;
}

uint16_t psx_mod_read_half(uint32_t address)
{
    uint16_t value;
    memcpy(&value, g_ram + (address & 0x1FFFFFu), sizeof value);
    return value;
}

static void write_word(uint32_t address, uint32_t value)
{
    memcpy(g_ram + (address & 0x1FFFFFu), &value, sizeof value);
}

GrBackend gr_backend(void) { return g_backend; }
int gl_renderer_projective_supported_any_target(void) { return g_projective; }

static void set_width(uint16_t width)
{
    memcpy(g_ram + (VIEW_WIDTH & 0x1FFFFFu), &width, sizeof width);
}

int psx_mod_register_command(const char* name, PSXModCommandFn callback)
{
    if (strcmp(name, "dnlb_near_clip") == 0) g_command = callback;
    return 1;
}

int psx_mod_register_function_filter_plugin(const char* id, uint32_t address, PSXModFunctionFilterCallback callback)
{
    CHECK(strcmp(id, "dnlb.widescreen") == 0, "filter hooks belong to the widescreen plugin");
    if (address == TRIANGLE_TEST) g_triangle = callback;
    if (address == QUAD_TEST) g_quad = callback;
    ++g_hooks;
    return 1;
}

int psx_mod_register_function_entry_plugin(const char* id, uint32_t address, PSXModFunctionEntryCallback callback)
{
    CHECK(strcmp(id, "dnlb.widescreen") == 0, "the link hook belongs to the widescreen plugin");
    if (address == LINK_ENTRY) g_link = callback;
    ++g_hooks;
    return 1;
}

void psx_mod_set_near_clip(int enabled)
{
    g_near_clip = enabled;
    ++g_near_clip_calls;
}

void pgxp_set_manual_transport(int enabled)
{
    g_transport = enabled;
}

void pgxp_invalidate_word(uint32_t address)
{
    ++g_erased;
    g_erased_sum += address;
    g_erased_last = address;
}

int psx_mod_pgxp_attach_projection(uint32_t address, uint32_t word, float x, float y, float z, float near_z)
{
    if (g_attach_calls < 8) {
        g_attach[g_attach_calls].address = address;
        g_attach[g_attach_calls].word = word;
        g_attach[g_attach_calls].x = x;
        g_attach[g_attach_calls].y = y;
        g_attach[g_attach_calls].z = z;
        g_attach[g_attach_calls].near_z = near_z;
    }
    ++g_attach_calls;
    if (g_attach_refusals > 0) {
        --g_attach_refusals;
        return 0;
    }
    return 1;
}

int psx_mod_pgxp_require_projection(uint32_t address, uint32_t word)
{
    ++g_require_calls;
    g_require_address = address;
    g_require_word = word;
    return 1;
}

/* A corner as the mesh stores it. x and z are in steps of 1024, y in steps of 128 and never negative.
   The test camera is 100 steps of y down, looks along +z and has H 512, so the near plane is at z 256. */
typedef struct { int x, y, z; } Corner;
static const uint32_t k_index[4] = {5, 2, 7, 3};

/* A wall to the right of the camera that starts behind it: near top, near bottom, far top, far bottom. */
static const Corner k_wall[4] = {{1, 90, -1}, {1, 110, -1}, {1, 90, 8}, {1, 110, 8}};
/* The same wall, but it starts in front of the camera. */
static const Corner k_front[4] = {{1, 90, 2}, {1, 110, 2}, {1, 90, 8}, {1, 110, 8}};
static const uint32_t k_wall_state[4] = {BEHIND, BEHIND, 100u, 90u};
static const uint32_t k_near_state[4] = {40u, 60u, 100u, 90u};

static uint32_t sxy(int x, int y)
{
    return (uint32_t)(uint16_t)x | (uint32_t)(uint16_t)y << 16;
}

static void start(void)
{
    g_backend = GR_BACKEND_OPENGL;
    g_projective = 1;
    memset(g_ram, 0, sizeof g_ram);
    memset(&g_cpu, 0, sizeof g_cpu);
    for (unsigned i = 1; i < 32; ++i) g_cpu.gpr[i] = 0x11110000u + i;
    g_cpu.gpr[4] = RAM(MESH);
    g_cpu.gpr[6] = RAM(CONTEXT);
    g_cpu.gpr[14] = RAM(RECORDS);
    g_cpu.gpr[16] = RAM(INDICES);
    g_cpu.gpr[23] = 0;
    g_cpu.gte_ctrl[0] = 4096u;
    g_cpu.gte_ctrl[2] = 4096u;
    g_cpu.gte_ctrl[4] = 4096u;
    g_cpu.gte_ctrl[6] = (uint32_t)-12800;
    g_cpu.gte_ctrl[26] = 512u;
    write_word(RAM(INDICES), k_index[0] | k_index[1] << 8 | k_index[2] << 16 | k_index[3] << 24);
    write_word(RAM(CONTEXT + 124), 1000u);
    set_width(682u);
    g_mesh_reads = g_attach_calls = g_attach_refusals = g_require_calls = 0;
    dnlb_near_clip_activate(1);
}

static void set_corner(unsigned i, Corner c, uint32_t screen, uint32_t state)
{
    write_word(RAM(MESH) + 28u + k_index[i] * 8u,
               0xAB000000u | (uint32_t)(uint8_t)c.x | (uint32_t)(uint8_t)c.y << 8 | (uint32_t)(uint8_t)c.z << 16);
    write_word(RAM(RECORDS) + k_index[i] * 8u, screen);
    write_word(RAM(RECORDS) + k_index[i] * 8u + 4u, state);
}

static void set_corners(const Corner* c, const uint32_t* screen, const uint32_t* state)
{
    static const uint32_t none[4];
    for (unsigned i = 0; i < 4; ++i) set_corner(i, c[i], (screen ? screen : none)[i], state[i]);
}

static void set_mode(uint32_t mode)
{
    write_word(RAM(CONTEXT + 84), mode);
}

static int test_triangle(void) { return g_triangle(&g_cpu, TRIANGLE_TEST); }
static int test_quad(void) { return g_quad(&g_cpu, QUAD_TEST); }

static int test_mirrored(const Corner* c, unsigned count)
{
    /* The same polygon turned away: corners 1 and 2 change places. */
    const Corner turned[4] = {c[0], c[2], c[1], c[3]};
    const uint32_t state[4] = {k_wall_state[0], k_wall_state[2], k_wall_state[1], k_wall_state[3]};
    set_corners(turned, NULL, state);
    return count == 3u ? test_triangle() : test_quad();
}

static void test_registers(void)
{
    const uint32_t screen[4] = {sxy(-1024, 7), sxy(1023, -9), sxy(33, 44), sxy(-55, 66)};
    const uint32_t state[4] = {0x01000000u | BEHIND | LEFT, 0x03000000u | BEHIND | 0x200000u, 0x01000000u | 103u,
                               0x01000000u | 202u};
    for (unsigned count = 3; count <= 4; ++count) {
        start();
        set_corners(k_wall, screen, state);
        g_cpu.gpr[23] = 0xA00031u | BEHIND;
        CPUState want = g_cpu;
        for (unsigned i = 0; i < count; ++i) {
            want.gpr[9 + i] = k_index[i] * 8u;
            want.gpr[17 + i] = screen[i];
        }
        want.gpr[21] = count == 3u ? 25u : 50u;
        want.gpr[23] = 0x01000031u;
        want.gpr[25] = 1u;
        memcpy(g_ram_before, g_ram, sizeof g_ram);
        CHECK((count == 3u ? test_triangle() : test_quad()) == 1,
              "a visible wall that starts behind the camera is drawn");
        for (unsigned i = 0; i < 32; ++i) CHECK(g_cpu.gpr[i] == want.gpr[i], "registers after the answer \"draw\"");
        CHECK(memcmp(g_ram_before, g_ram, sizeof g_ram) == 0, "the test writes no memory");
    }
}

static void fill_packet(uint32_t size)
{
    g_cpu.gpr[2] = RAM(PACKET);
    g_cpu.gpr[22] = size;
    for (uint32_t i = 0; i < 16; ++i) write_word(RAM(PACKET) + i * 4u, 0xC0DE0000u + i);
}

static void expect_untouched(int quad, const char* name)
{
    const CPUState before = g_cpu;
    memcpy(g_ram_before, g_ram, sizeof g_ram);
    CHECK((quad ? test_quad() : test_triangle()) == 0, name);
    CHECK(memcmp(&before, &g_cpu, sizeof before) == 0 && memcmp(g_ram_before, g_ram, sizeof g_ram) == 0,
          "a polygon left to the game changes no register and no memory");
}

static void test_when_it_looks(void)
{
    for (int quad = 0; quad < 2; ++quad) {
        start();
        set_corners(k_wall, NULL, k_wall_state);
        set_width(512u);
        expect_untouched(quad, "a normal view is left alone");
        set_width(513u);
        CHECK((quad ? test_quad() : test_triangle()) == 1, "every wider view is filled");
    }
    /* The game drops this polygon (its screen corners run the wrong way), but only a near one is looked at. */
    const uint32_t away[4] = {sxy(0, 0), sxy(0, 200), sxy(200, 0), sxy(200, 200)};
    static const struct { uint32_t depth, corner; int look; } cases[] = {
        {256u, 0, 0}, {255u, 0, 1}, {300u, 1, 1}, {300u, 2, 0}, {300u, 3, 1}, {300u, 4, 0},
        {300u, 5, 1}, {300u, 6, 0}, {300u, 7, 1}, {300u, 8, 0}};
    const uint32_t edge[9] = {away[0], sxy(-1024, 0), sxy(-1023, 0), sxy(1023, 0), sxy(1022, 0),
                              sxy(0, -1024), sxy(0, -1023), sxy(0, 1023), sxy(0, 1022)};
    for (unsigned i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
        start();
        for (unsigned k = 0; k < 4; ++k) {
            /* LEFT everywhere: the game drops it whatever the screen corners are. */
            set_corner(k, k_front[k], k == 1u && cases[i].corner ? edge[cases[i].corner] : away[k],
                       LEFT | (k == 2u ? cases[i].depth : 400u));
        }
        CHECK(test_triangle() == cases[i].look, "a corner nearer than H / 2 or at the edge of the screen range");
        CHECK((g_mesh_reads != 0) == cases[i].look, "an ordinary polygon is not projected again");
    }
    start();
    const uint32_t far_state[4] = {FAR | BEHIND, FAR, FAR | 100u, FAR};
    set_corners(k_wall, NULL, far_state);
    expect_untouched(0, "all corners too far");
    set_corner(1, k_wall[1], 0, 0);
    CHECK(test_triangle() == 1, "one corner that is not too far is enough");
}

static void test_sides(void)
{
    for (unsigned count = 3; count <= 4; ++count) {
        int (*const test)(void) = count == 3u ? test_triangle : test_quad;
        start();
        set_corners(k_wall, NULL, k_wall_state);
        CHECK(test() == 1, "the visible side");
        set_mode(REVERSED);
        CHECK(test() == 0, "the visible side is the hidden one with 0x400, also for the second half of a quad");
        g_cpu.gpr[23] = BOTH_SIDES;
        CHECK(test() == 1, "both sides with 0x400");
        start();
        CHECK(test_mirrored(k_wall, count) == 0, "turned away");
        set_mode(REVERSED);
        CHECK(test() == 1, "turned away with 0x400");
        set_mode(0);
        g_cpu.gpr[23] = BOTH_SIDES;
        CHECK(test() == 1, "turned away, but it has two sides");
    }
    /* A bent quad: the first half is turned away, the second half is visible. */
    const Corner bent[4] = {{1, 110, 8}, {1, 110, -1}, {1, 90, 8}, {1, 110, 7}};
    const uint32_t state[4] = {90u, BEHIND, 100u, 90u};
    start();
    set_corners(bent, NULL, state);
    CHECK(test_quad() == 1, "the second half of a quad counts");
    CHECK(test_triangle() == 0, "a triangle has no second half");
}

/* A near wall the game draws itself: taken over with its true corners, but it keeps the game's place (s5 * 8). */
static void expect_reshaped(int quad, const char* name)
{
    CHECK((quad ? test_quad() : test_triangle()) == 1, name);
    fill_packet(quad ? 0x34u : 0x28u);
    g_cpu.gpr[21] = 0x123u;
    g_attach_calls = g_require_calls = 0;
    g_link(&g_cpu, LINK_ENTRY);
    CHECK(g_cpu.gpr[21] == 0x123u, "a wall the game draws keeps its place");
    CHECK(g_attach_calls == (quad ? 4 : 3), "a wall the game draws gets its true corners");
    CHECK(g_require_calls == 0, "a wall the game draws is never thrown away");
}

/* A wall the game drops goes behind everything. */
static void expect_filled(int quad, const char* name)
{
    CHECK((quad ? test_quad() : test_triangle()) == 1, name);
    fill_packet(quad ? 0x34u : 0x28u);
    g_cpu.gpr[21] = 0x123u;
    g_link(&g_cpu, LINK_ENTRY);
    CHECK(g_cpu.gpr[21] == 0x3FF0u, "a wall the game drops goes behind everything");
}

static void test_game_draws(void)
{
    const uint32_t right[4] = {sxy(0, 0), sxy(100, 0), sxy(0, 1023), sxy(100, 1023)};
    const uint32_t wrong[4] = {sxy(0, 0), sxy(0, 1023), sxy(100, 0), sxy(100, 1023)};
    const uint32_t second[4] = {sxy(100, 1000), sxy(0, 1023), sxy(100, 0), sxy(-50, 0)};
    start();
    set_corners(k_front, right, k_near_state);
    expect_reshaped(0, "the game draws this triangle itself");
    expect_reshaped(1, "the game draws this quad itself");
    const uint32_t away_from_middle[4] = {sxy(0, 500), sxy(100, 500), sxy(900, 1023), sxy(1000, 1023)};
    set_corners(k_front, away_from_middle, k_near_state);
    expect_reshaped(0, "the game draws a triangle that is not in the middle of the screen");
    set_corners(k_front, wrong, k_near_state);
    expect_filled(0, "clamped corners give the game the wrong side");
    expect_filled(1, "clamped corners give the game the wrong side of both halves");
    set_corner(3, k_front[3], sxy(-50, 0), k_near_state[3]);
    expect_reshaped(1, "the game draws a quad for its second half");
    g_cpu.gpr[23] = BOTH_SIDES;
    expect_reshaped(0, "the game draws a polygon with two sides");
    set_corner(0, k_front[0], wrong[0], BEHIND);
    expect_filled(0, "one corner behind the camera: the game drops it");

    /* With 0x400 the game looks at the first half only. */
    const Corner turned[4] = {k_front[0], k_front[2], k_front[1], k_front[3]};
    start();
    set_mode(REVERSED);
    set_corners(turned, right, k_near_state);
    expect_filled(1, "0x400: the game drops this quad");
    set_corners(turned, second, k_near_state);
    expect_filled(1, "0x400: the second half does not count for the game");
    set_corners(turned, wrong, k_near_state);
    expect_reshaped(1, "0x400: the game draws this quad itself");

    for (uint32_t bit = LEFT; bit <= 0x80000u; bit <<= 1) {
        start();
        for (unsigned i = 0; i < 4; ++i) set_corner(i, k_front[i], right[i], bit | k_near_state[i]);
        expect_filled(0, "all corners outside one side: the game drops it");
        set_corner(1, k_front[1], right[1], k_near_state[1]);
        expect_reshaped(0, "one corner inside that side: the game draws it");
    }

    /* Nothing is remembered from one wall to the next. */
    start();
    set_corners(k_front, right, k_near_state);
    expect_reshaped(1, "first a wall the game draws");
    set_corners(k_wall, NULL, k_wall_state);
    expect_filled(1, "then one it drops");
    set_corners(k_front, right, k_near_state);
    expect_reshaped(1, "and one it draws again");

    /* The registers are those of a filled wall: no split into smaller pieces. */
    start();
    const uint32_t split[4] = {0x200000u | 40u, 0x200000u | 60u, 0x200000u | 100u, 0x200000u | 90u};
    set_corners(k_front, right, split);
    g_cpu.gpr[23] = 0x200031u;
    CHECK(test_quad() == 1 && g_cpu.gpr[21] == 25u && g_cpu.gpr[23] == 0x31u && g_cpu.gpr[25] == 1u,
          "a wall the game would split is drawn in one piece");

    /* Other renderers cannot use the true corners: the game's own wall is better than none. */
    for (int i = 0; i < 3; ++i) {
        start();
        set_corners(k_front, right, k_near_state);
        if (i == 0) g_backend = GR_BACKEND_SOFTWARE;
        if (i == 1) g_backend = GR_BACKEND_VULKAN;
        if (i == 2) g_projective = 0;
        expect_untouched(0, "a renderer that cannot clip: this triangle stays with the game");
        expect_untouched(1, "a renderer that cannot clip: this quad stays with the game");
        g_cpu.gpr[2] = RAM(PACKET);
        g_cpu.gpr[22] = 0x34u;
        g_link(&g_cpu, LINK_ENTRY);
        CHECK(g_attach_calls == 0 && g_require_calls == 0, "and its packet too");
        set_corners(k_wall, NULL, k_wall_state);
        expect_filled(1, "a wall the game drops does not depend on the renderer");
    }

    /* An ordinary wall stays with the game, also in a wide view. */
    const uint32_t ordinary[4] = {400u, 400u, 400u, 400u};
    const uint32_t inside[4] = {sxy(0, 0), sxy(100, 0), sxy(0, 200), sxy(100, 200)};
    start();
    set_corners(k_front, inside, ordinary);
    expect_untouched(0, "an ordinary triangle stays with the game");
    expect_untouched(1, "an ordinary quad stays with the game");
}

/* Screen position = 512 * x / z. All three corners sit at z 4096. */
static int seen(int left_x, int right_x, int y)
{
    const Corner c[4] = {{left_x, y, 4}, {right_x, y, 4}, {left_x, y, 4}, {0, 0, 0}};
    set_corners(c, NULL, k_wall_state);
    g_cpu.gpr[23] = BOTH_SIDES;
    return test_triangle();
}

static void test_outside(void)
{
    start();
    CHECK(seen(-4, -4, 100) == 1 && seen(-5, -5, 100) == 0, "left of the fixed limit -512");
    CHECK(seen(4, 4, 100) == 1 && seen(5, 5, 100) == 0, "right of the fixed limit 512");
    CHECK(seen(0, 0, 93) == 1 && seen(0, 0, 92) == 0, "above the fixed limit -120");
    CHECK(seen(0, 0, 107) == 1 && seen(0, 0, 108) == 0, "below the fixed limit 120");
    CHECK(seen(-8, 8, 100) == 1, "outside on two sides, but it crosses the picture");

    write_word(RAM(CONTEXT + 28), sxy(-200, 300));
    write_word(RAM(CONTEXT + 32), sxy(-40, 60));
    CHECK(seen(-2, -2, 100) == 1 && seen(-3, -3, 100) == 1 && seen(0, 0, 95) == 1, "limits in the context need 0x80");
    set_mode(LIMITS_COUNT);
    CHECK(seen(-1, -1, 100) == 1 && seen(-2, -2, 100) == 0, "left of the limit -200");
    CHECK(seen(2, 2, 100) == 1 && seen(3, 3, 100) == 0, "right of the limit 300");
    CHECK(seen(0, 0, 98) == 1 && seen(0, 0, 97) == 0, "above the limit -40");
    CHECK(seen(0, 0, 103) == 1 && seen(0, 0, 104) == 0, "below the limit 60");

    start();
    const Corner behind[4] = {{0, 100, 0}, {0, 100, 0}, {0, 100, -1}, {0, 100, 0}};
    set_corners(behind, NULL, k_wall_state);
    g_cpu.gpr[23] = BOTH_SIDES;
    g_cpu.gte_ctrl[7] = 256u;
    CHECK(test_triangle() == 0, "every corner on or behind the near plane");
    g_cpu.gte_ctrl[7] = 257u;
    CHECK(test_triangle() == 1, "one corner in front of the near plane");

    start();
    set_corners(k_wall, NULL, k_wall_state);
    write_word(RAM(CONTEXT + 124), 0);
    CHECK(test_triangle() == 0, "zero depth limit excludes the wall");
    write_word(RAM(CONTEXT + 124), UINT32_MAX);
    CHECK(test_triangle() == 0, "negative depth limit excludes the wall");
    write_word(RAM(CONTEXT + 124), 25u);
    CHECK(test_triangle() == 0, "at the depth limit");
    write_word(RAM(CONTEXT + 124), 26u);
    CHECK(test_triangle() == 1, "one step before the depth limit");
}

static void test_degenerate(void)
{
    start();
    const Corner line[4] = {{0, 100, 8}, {1, 100, 8}, {2, 100, 8}, {2, 100, 8}};
    set_corners(line, NULL, k_near_state);
    CHECK(test_triangle() == 0, "collinear vertices have no front face");
    set_corner(1, line[0], 0, 40);
    CHECK(test_quad() == 0, "repeated corners leave both halves flat");
    set_corners(k_wall, NULL, k_wall_state);
    g_mesh_reads = 0;
    g_cpu.gte_ctrl[26] = 0;
    set_corner(0, k_wall[0], sxy(-1024, 0), BEHIND);
    CHECK(test_triangle() == 0 && g_mesh_reads > 0, "zero H collapses the projected face");
    g_cpu.gpr[23] = BOTH_SIDES;
    CHECK(test_triangle() == 1, "two-sided walls bypass winding even at zero H");
}

static void test_link(void)
{
    /* Worked out by hand: x = 160.5 z + 300 vx, y = -20.25 z + 300 vy, with every sum rounded down to a whole step. */
    static const Corner corners[4] = {{3, 10, 2}, {-1, 3, 1}, {0, 0, 1}, {3, 10, 2}};
    static const float want[4][3] = {{1305043.5f, -185901.75f, 7047.0f}, {872212.5f, -585806.25f, 6025.0f},
                                     {756852.0f, -316986.0f, 6024.0f}, {1305043.5f, -185901.75f, 7047.0f}};
    for (unsigned count = 3; count <= 4; ++count) {
        const uint32_t size = count == 3u ? 0x28u : 0x34u;
        start();
        g_cpu.gte_ctrl[0] = sxy(0, 4096);
        g_cpu.gte_ctrl[1] = sxy(0, 2048);
        g_cpu.gte_ctrl[2] = sxy(-4096, 1001);
        g_cpu.gte_ctrl[3] = sxy(-3, 5);
        g_cpu.gte_ctrl[4] = 4096u;
        g_cpu.gte_ctrl[5] = (uint32_t)-700;
        g_cpu.gte_ctrl[6] = (uint32_t)-900;
        g_cpu.gte_ctrl[7] = 5000u;
        g_cpu.gte_ctrl[24] = 10518528u;            /* 160.5 */
        g_cpu.gte_ctrl[25] = (uint32_t)-1327104;   /* -20.25 */
        g_cpu.gte_ctrl[26] = 300u;
        set_corners(corners, NULL, k_wall_state);
        g_cpu.gpr[23] = BOTH_SIDES;
        CHECK((count == 3u ? test_triangle() : test_quad()) == 1, "the turned and moved wall is drawn");
        fill_packet(size);
        CPUState after = g_cpu;
        after.gpr[21] = 0x3FF0u;
        memcpy(g_ram_before, g_ram, sizeof g_ram);
        g_link(&g_cpu, LINK_ENTRY);
        CHECK(memcmp(&after, &g_cpu, sizeof after) == 0,
              "the packet goes behind everything, no other register changes");
        CHECK(memcmp(g_ram_before, g_ram, sizeof g_ram) == 0, "the link hook writes no memory");
        CHECK(g_attach_calls == (int)count, "one projection for each corner");
        for (unsigned i = 0; i < count; ++i) {
            CHECK(g_attach[i].address == RAM(PACKET) + 8u + 12u * i, "each corner has its own place in the packet");
            CHECK(g_attach[i].word == 0xC0DE0002u + 3u * i, "with the word that is there");
            CHECK(g_attach[i].x == want[i][0] && g_attach[i].y == want[i][1] && g_attach[i].z == want[i][2],
                  "projection worked out by hand");
            CHECK(g_attach[i].near_z == 150.0f, "near plane at H / 2");
        }
        CHECK(g_require_calls == 1 && g_require_address == RAM(PACKET) + 4u && g_require_word == 0xC0DE0001u,
              "the packet is marked at its command word");
        g_cpu.gpr[21] = 77u;
        g_link(&g_cpu, LINK_ENTRY);
        CHECK(g_attach_calls == (int)count && g_require_calls == 1 && g_cpu.gpr[21] == 77u,
              "a second packet is the game's own");
    }
}

static void expect_no_link(const char* name)
{
    g_cpu.gpr[21] = 77u;
    g_link(&g_cpu, LINK_ENTRY);
    CHECK(g_attach_calls == 0 && g_require_calls == 0 && g_cpu.gpr[21] == 77u, name);
}

static void test_forgets(void)
{
    start();
    fill_packet(0x28u);
    expect_no_link("no polygon waits");
    set_corners(k_wall, NULL, k_wall_state);
    CHECK(test_triangle() == 1, "a polygon waits");
    fill_packet(0x34u);
    expect_no_link("a packet with another size");
    fill_packet(0x28u);
    expect_no_link("it is forgotten after a packet with another size");

    CHECK(test_quad() == 1, "a quad waits");
    expect_no_link("a triangle packet after a quad");

    CHECK(test_triangle() == 1, "a polygon waits again");
    set_width(512u);
    CHECK(test_triangle() == 0, "the next one is the game's own");
    expect_no_link("the game's own polygon keeps its place");
    set_width(682u);

    CHECK(test_triangle() == 1, "a polygon waits at a load");
    dnlb_near_clip_after_load();
    expect_no_link("a load forgets it");
    CHECK(test_triangle() == 1, "filling goes on after a load");
    dnlb_near_clip_activate(1);
    expect_no_link("an activation forgets it");
    CHECK(test_triangle() == 1, "a polygon waits at a reset");
    dnlb_near_clip_reset();
    expect_no_link("a reset forgets it");
}

static int link_wall_at(uint32_t packet)
{
    const int drawn = test_triangle();
    fill_packet(0x28u);
    g_cpu.gpr[2] = packet;
    g_link(&g_cpu, LINK_ENTRY);
    return drawn;
}

static void expect_flip(int count, uint32_t last, const char* name)
{
    g_erased = 0;
    dnlb_near_clip_flip();
    CHECK(g_erased == count && (count == 0 || g_erased_last == last), name);
}

/* A mark must be gone before the game builds in the same buffer again, two pictures later. */
static void test_marks(void)
{
    const uint32_t a = RAM(PACKET), b = a + 0x100u, c = a + 0x200u;
    start();
    set_corners(k_wall, NULL, k_wall_state);
    CHECK(link_wall_at(a) == 1, "first picture");
    expect_flip(0, 0u, "the picture that is about to be shown keeps its marks");
    CHECK(link_wall_at(b) == 1, "second picture");
    expect_flip(1, a + 4u, "the first picture's mark goes at the next Flip");
    CHECK(link_wall_at(c) == 1 && link_wall_at(a) == 1, "third picture, one address again");
    expect_flip(1, b + 4u, "then the second picture's mark, not the new ones");
    g_erased_sum = 0;
    expect_flip(2, c + 4u, "then both marks of the third picture");
    CHECK(g_erased_sum == a + 4u + c + 4u, "each of them once");
    expect_flip(0, 0u, "nothing is left");
    expect_flip(0, 0u, "nor in the other list");

    const uint32_t right[4] = {sxy(0, 0), sxy(100, 0), sxy(0, 1023), sxy(100, 1023)};
    set_corners(k_front, right, k_near_state);
    CHECK(link_wall_at(a) == 1, "a wall the game draws");
    expect_flip(0, 0u, "it keeps its corners while it is shown");
    expect_flip(1, a + 8u, "its first corner is forgotten at the next Flip");
    set_corners(k_wall, NULL, k_wall_state);

    CHECK(g_command("0", NULL, 0) == 0 && test_triangle() == 0, "filling off");
    expect_flip(0, 0u, "off: nothing to take off");
    CHECK(g_command("1", NULL, 0) == 0, "filling on");

    static const char* const names[3] = {"a load forgets the marks", "a reset forgets the marks",
                                         "an activation forgets the marks"};
    for (int i = 0; i < 3; ++i) {
        start();
        set_corners(k_wall, NULL, k_wall_state);
        (void)link_wall_at(a);
        dnlb_near_clip_flip();
        (void)link_wall_at(b);
        if (i == 0) dnlb_near_clip_after_load();
        else if (i == 1) dnlb_near_clip_reset();
        else dnlb_near_clip_activate(1);
        expect_flip(0, 0u, names[i]);
        expect_flip(0, 0u, names[i]);
    }
}

/* No wall is drawn whose mark could not be taken off again. */
static void test_many_marks(void)
{
    start();
    set_corners(k_wall, NULL, k_wall_state);
    int drawn = 0;
    while (drawn < 1000 && link_wall_at(RAM(PACKET) + 0x28u * (unsigned)drawn)) ++drawn;
    CHECK(drawn == 256 && g_require_calls == 256, "256 walls in one picture, the next one stays with the game");
    dnlb_near_clip_flip();
    CHECK(link_wall_at(RAM(PACKET)) == 1, "the next picture fills again");
    expect_flip(256, RAM(PACKET) + 4u, "all 256 marks go");
}

static int reply_has(const char* args, const char* text)
{
    char reply[512];
    const int n = g_command(args, reply, (int)sizeof reply);
    return n == (int)strlen(reply) && reply[0] == '{' && reply[n - 1] == '}' && strstr(reply, text) != NULL;
}

static void test_switches(void)
{
    start();
    set_corners(k_wall, NULL, k_wall_state);
    CHECK(g_near_clip == 1 && g_transport == 1, "on: near clip and light tracking");
    dnlb_near_clip_activate(0);
    CHECK(g_near_clip == 0 && g_transport == 0, "off: neither");
    expect_untouched(0, "off: the game's own walls");
    dnlb_near_clip_activate(1);
    dnlb_near_clip_reset();
    CHECK(g_near_clip == 0, "a reset turns the near clip off");
    g_transport = 1; /* Another plugin opted in after the framework reset. */
    dnlb_near_clip_activate(0);
    CHECK(g_transport == 1, "inactive session preserves another plugin's transport");
    expect_untouched(0, "a reset stops the filling");

    /* The debug server runs on its own thread: it may only switch the filling. */
    CHECK(reply_has("1", "\"on\":0"), "the command cannot start what the option left off");
    expect_untouched(0, "still off after the command");
    dnlb_near_clip_activate(1);
    const int calls = g_near_clip_calls;
    CHECK(reply_has("0", "\"on\":0") && test_triangle() == 0, "command 0");
    CHECK(reply_has(NULL, "\"on\":0"), "asking changes nothing");
    CHECK(reply_has("1", "\"on\":1") && test_triangle() == 1, "command 1");
    set_width(512u);
    CHECK(reply_has("1", "\"on\":1") && test_triangle() == 0, "debug enable cannot widen a normal view");
    CHECK(g_near_clip_calls == calls, "the command leaves the framework's near clip alone");
}

static void test_reply(void)
{
    start();
    const uint32_t ordinary[4] = {400u, 400u, 400u, 400u};
    CHECK(reply_has("clear", "{\"on\":1,\"polygons_tested\":0,\"looked_at_closer\":0,\"filled\":0,\"reshaped\":0,"
                             "\"linked\":0,\"attach_failures\":0,\"packets_with_another_size\":0}"), "clear");
    set_corners(k_front, NULL, ordinary);
    CHECK(test_triangle() == 0, "an ordinary polygon");
    CHECK(test_mirrored(k_wall, 3) == 0, "a near polygon that is turned away");
    set_corners(k_wall, NULL, k_wall_state);
    CHECK(test_triangle() == 1, "a filled polygon");
    fill_packet(0x28u);
    g_attach_refusals = 2;
    g_link(&g_cpu, LINK_ENTRY);
    CHECK(test_triangle() == 1, "another accepted triangle before a size mismatch");
    fill_packet(0x30u);
    g_link(&g_cpu, LINK_ENTRY);
    const uint32_t right[4] = {sxy(0, 0), sxy(100, 0), sxy(0, 1023), sxy(100, 1023)};
    set_corners(k_front, right, k_near_state);
    CHECK(test_triangle() == 1, "a wall the game draws with wrong corners");
    CHECK(reply_has("", "{\"on\":1,\"polygons_tested\":5,\"looked_at_closer\":4,\"filled\":2,\"reshaped\":1,\"linked\":1,"
                        "\"attach_failures\":2,\"packets_with_another_size\":1}"), "every number");
    char whole[512];
    const int length = g_command("", whole, (int)sizeof whole);
    for (int size = 0; size <= length + 1; ++size) {
        char reply[512];
        memset(reply, 'X', sizeof reply);
        const int n = g_command("", reply, size);
        const char* want = size > length ? whole : size > 2 ? "{}" : "";
        CHECK(n == (int)strlen(want) && (size == 0 || strcmp(reply, want) == 0), "a small buffer gets no half reply");
        CHECK(reply[size] == 'X', "nothing is written behind the buffer");
    }
}

int main(void)
{
    CHECK(g_hooks == 3 && g_triangle && g_quad && g_link && g_command, "three hooks and one command");
    if (g_failures) return 1;
    test_registers();
    test_when_it_looks();
    test_sides();
    test_game_draws();
    test_outside();
    test_degenerate();
    test_link();
    test_forgets();
    test_marks();
    test_many_marks();
    test_switches();
    test_reply();
    if (g_failures) {
        fprintf(stderr, "%d of %d checks failed\n", g_failures, g_checks);
        return 1;
    }
    printf("PASS: %d checks\n", g_checks);
    return 0;
}

#include "../src/dnlb_near_clip.c"

/* A single-threaded mock cannot exercise activation racing a status request. */
_Static_assert(_Generic(&s_active, atomic_int*: 1, default: 0), "debug status needs atomic activation");
