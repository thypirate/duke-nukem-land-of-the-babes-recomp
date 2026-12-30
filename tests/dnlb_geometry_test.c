/* Tests for src/dnlb_geometry.c without a game: a 2 MB array is the RAM, and the framework functions below keep
 * one exact point per word. Addresses, offsets and expected corners are written out here and do not come from the
 * plugin. */
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../src/dnlb_geometry.c"

enum {
    RAM_BYTES = 0x200000,
    RAM_WORDS = RAM_BYTES / 4,
    LIST_SIZE = 65536
};
#define TABLE 0x80100000u
#define POLYGON 0x80110000u
#define PACKET 0x80120000u
#define PACKET_2 0x80140000u
#define OBJECT_STORE 0x800101E8u
#define ROOM_STORE 0x80011EA8u
#define OBJECT_LINK 0x8001070Cu
#define ROOM_LINK 0x80012344u
#define FLIP 0x80053BC4u
#define NEAR_CLIP_DEPTH 0x3FF0u

typedef struct {
    int valid, placed;
    uint32_t word;
    int32_t x16, y16;
    float z;
} Point;

static uint8_t g_ram[RAM_BYTES], g_ram_before[RAM_BYTES];
static Point g_points[RAM_WORDS], g_gte[32];
static CPUState g_cpu, g_cpu_before;
static int g_active, g_manual, g_manual_calls, g_requests, g_original, g_environment;
static unsigned g_invalidated, g_published, g_placed;

static PSXModCommandFn g_command;
static PSXModActivationCallback g_activate, g_session_reset, g_load;
static struct { uint32_t address, word; PSXModFunctionEntryCallback call; } g_hooks[8];
static unsigned g_hook_count;
static int g_checks, g_failures;

#define CHECK(condition, ...) do { \
    ++g_checks; \
    if (!(condition)) { \
        if (++g_failures <= 20) { fprintf(stderr, "FAIL line %d: ", __LINE__); fprintf(stderr, __VA_ARGS__); \
            fputc('\n', stderr); } \
    } \
} while (0)

/* --- the framework ------------------------------------------------------------------------------------------- */

static Point* point(uint32_t address) { return &g_points[(address & 0x1FFFFFu) / 4u]; }

uint32_t psx_mod_read_word(uint32_t address)
{
    uint32_t value;
    memcpy(&value, g_ram + (address & 0x1FFFFCu), 4);
    return value;
}

int psx_mod_register_command(const char* name, PSXModCommandFn call)
{
    CHECK(!strcmp(name, "dnlb_geometry"), "command name %s", name);
    g_command = call;
    return 1;
}

static void check_id(const char* id) { CHECK(!strcmp(id, "dnlb.geometry"), "plugin id %s", id); }
int psx_mod_register_activation_plugin(const char* id, PSXModActivationCallback call)
{
    check_id(id); g_activate = call; return 1;
}
int psx_mod_register_session_reset_plugin(const char* id, PSXModActivationCallback call)
{
    check_id(id); g_session_reset = call; return 1;
}
int psx_mod_register_savestate_plugin(const char* id, PSXModActivationCallback call)
{
    check_id(id); g_load = call; return 1;
}
int psx_mod_register_instruction_plugin(const char* id, uint32_t address, uint32_t word,
                                        PSXModFunctionEntryCallback call)
{
    check_id(id);
    g_hooks[g_hook_count].address = address;
    g_hooks[g_hook_count].word = word;
    g_hooks[g_hook_count++].call = call;
    return 1;
}
int psx_mod_register_function_entry_plugin(const char* id, uint32_t address, PSXModFunctionEntryCallback call)
{
    return psx_mod_register_instruction_plugin(id, address, 0, call);
}

int psx_mod_option_is(const char* option, const char* value)
{
    CHECK(!strcmp(option, "mode"), "option %s", option);
    return !strcmp(value, g_original ? "original" : "steady");
}
int psx_mod_option_bool(int choice, const char* name)
{
    CHECK(!strcmp(name, "DNLB_GEOMETRY"), "environment name %s", name);
    return g_environment >= 0 ? g_environment : choice;
}

void pgxp_mod_request(int enabled, int cpu_mode, int culling)
{
    CHECK(enabled == 1 && !cpu_mode && !culling, "request %d %d %d", enabled, cpu_mode, culling);
    ++g_requests;
}
void pgxp_set_manual_transport(int enabled)
{
    CHECK(enabled, "the plugin never switches light tracking off");
    g_manual = enabled;
    ++g_manual_calls;
}
int pgxp_active(void) { return g_active; }
void pgxp_invalidate_word(uint32_t address) { point(address)->valid = 0; ++g_invalidated; }

int pgxp_store_flagged_gte_sxy(uint32_t address, uint8_t reg, uint32_t source_word, uint32_t stored_word)
{
    CHECK(!point(address)->valid, "the old point of %08X must be gone before a store", (unsigned)address);
    if (reg < 12u || reg > 14u || !g_gte[reg].valid || g_gte[reg].word != source_word) return 0;
    if ((source_word ^ stored_word) & 0x07FF07FFu) return 0;
    *point(address) = g_gte[reg];
    point(address)->word = stored_word;
    return 1;
}

int pgxp_native_capture_words(const uint32_t* addresses, const uint32_t* values, PGXPNativeWord* out, uint32_t count)
{
    memset(out, 0, count * sizeof *out);
    for (uint32_t i = 0; i < count; ++i) {
        const Point* p = point(addresses[i]);
        out[i].word.address = addresses[i];
        out[i].word.value = values[i];
        if (!p->valid || p->word != values[i]) continue;
        out[i].word.valid = 1;
        out[i].word.x16 = p->x16;
        out[i].word.y16 = p->y16;
        out[i].word.z = (uint16_t)p->z;
    }
    return 1;
}

int pgxp_native_publish_words(const uint32_t* addresses, const PGXPNativeWord* words, uint32_t count)
{
    for (uint32_t i = 0; i < count; ++i) {
        const Point p = {1, 0, words[i].word.value, words[i].word.x16, words[i].word.y16, (float)words[i].word.z};
        *point(addresses[i]) = p;
        ++g_published;
    }
    return 1;
}

void psx_mod_pgxp_place_vertex(uint32_t address, uint32_t word, int32_t x16, int32_t y16, float z)
{
    const Point p = {1, 1, word, x16, y16, z};
    CHECK(word == psx_mod_read_word(address), "a placed point needs the word of the packet");
    *point(address) = p;
    ++g_placed;
}

/* --- the made-up game ---------------------------------------------------------------------------------------- */

typedef struct { double x, y, z; } Corner; /* screen position and depth */

static void write_word(uint32_t address, uint32_t value) { memcpy(g_ram + (address & 0x1FFFFCu), &value, 4); }
static uint32_t pack(int x, int y) { return (uint16_t)x | (uint32_t)(uint16_t)y << 16; }
static uint32_t rounded(Corner c) { return pack((int)floor(c.x), (int)floor(c.y)); }

static void hook(uint32_t address)
{
    for (unsigned i = 0; i < g_hook_count; ++i) {
        if (g_hooks[i].address == address) { g_hooks[i].call(&g_cpu, address); return; }
    }
    CHECK(0, "no hook at %08X", (unsigned)address);
}

static void start(void)
{
    memset(g_ram, 0, sizeof g_ram);
    memset(g_points, 0, sizeof g_points);
    memset(g_gte, 0, sizeof g_gte);
    memset(&g_cpu, 0, sizeof g_cpu);
    g_original = 0;
    g_environment = -1;
    g_active = 1;
    g_manual = 0;
    g_activate();
    g_command("clear", NULL, 0);
    hook(FLIP);
    g_cpu.gpr[2] = PACKET;
    hook(OBJECT_LINK); /* takes the requests: an empty packet is not a polygon */
    g_command("clear", NULL, 0);
    g_manual_calls = g_requests = 0;
    g_invalidated = g_published = g_placed = 0;
}

/* The game projects three corners and stores them from table entry `first` on. */
static void project(uint32_t site, unsigned first, const Corner* c)
{
    static const unsigned reg[3] = {17, 19, 21};
    for (unsigned i = 0; i < 3u; ++i) {
        const Point p = {1, 0, rounded(c[i]), (int32_t)(c[i].x * 65536.0), (int32_t)(c[i].y * 65536.0),
                         (float)c[i].z};
        g_gte[12u + i] = p;
        g_cpu.gte_data[12u + i] = p.word;
        g_cpu.gpr[reg[i]] = p.word;
        write_word(TABLE + 8u * (first + i), p.word);
    }
    g_cpu.gpr[14] = TABLE + 8u * first;
    hook(site);
}

/* The registers and the packet as the game has them at the link routine. The corner numbers run backwards. */
static void build(uint32_t packet, uint32_t command, unsigned count, unsigned distance)
{
    uint32_t numbers = 0;
    for (unsigned i = 0; i < count; ++i) numbers |= (5u - i) << (8u * i);
    write_word(POLYGON, numbers);
    write_word(packet + 4u, command << 24 | 0x123456u);
    for (unsigned i = 0; i < count; ++i) {
        write_word(packet + 8u + distance * i, psx_mod_read_word(TABLE + 8u * (5u - i)));
    }
    g_cpu.gpr[2] = packet;
    g_cpu.gpr[14] = TABLE;
    g_cpu.gpr[16] = POLYGON;
    g_cpu.gpr[21] = 0x100u;
    g_cpu.gpr[23] = 1u;
}

/* corner(i) of a polygon is table entry 5 - i. */
static const Corner g_wall[6] = {
    {-20.25, 7.5, 900.0}, {33.75, -9.125, 410.0}, {180.5, 121.25, 700.0},
    {-40.375, 90.75, 300.0}, {150.625, -30.5, 1200.0}, {-60.125, -45.25, 500.0}
};
static Corner corner(const Corner* table, unsigned i) { return table[5u - i]; }

static void project_table(const Corner* table)
{
    project(OBJECT_STORE, 0, table);
    project(ROOM_STORE, 3, table + 3);
}

static int is_at(uint32_t address, Corner c, double tolerance)
{
    const Point* p = point(address);
    return p->valid && fabs(p->x16 / 65536.0 - c.x) <= tolerance && fabs(p->y16 / 65536.0 - c.y) <= tolerance &&
           fabs(p->z - c.z) <= 0.01;
}

static unsigned long long count_of(const char* name)
{
    char reply[1024], key[64];
    g_command(NULL, reply, sizeof reply);
    snprintf(key, sizeof key, "\"%s\":", name);
    const char* at = strstr(reply, key);
    CHECK(at != NULL, "no %s in %s", name, reply);
    return at ? strtoull(at + strlen(key), NULL, 10) : 0;
}

/* --- the tests ----------------------------------------------------------------------------------------------- */

static void test_hooks(void)
{
    static const uint32_t expected[5][2] = {
        {OBJECT_STORE, 0xADD20004u}, {ROOM_STORE, 0x8CDF0070u}, {OBJECT_LINK, 0}, {ROOM_LINK, 0}, {FLIP, 0}
    };
    CHECK(g_hook_count == 5u, "%u hooks", g_hook_count);
    for (unsigned i = 0; i < 5u; ++i) {
        unsigned found = 0;
        for (unsigned k = 0; k < g_hook_count; ++k) {
            found += g_hooks[k].address == expected[i][0] && g_hooks[k].word == expected[i][1];
        }
        CHECK(found == 1u, "hook %08X", (unsigned)expected[i][0]);
    }
}

static void test_table(uint32_t site)
{
    start();
    project(site, 2, g_wall);
    for (unsigned i = 0; i < 3u; ++i) CHECK(is_at(TABLE + 8u * (2u + i), g_wall[i], 0), "table corner %u", i);
    CHECK(count_of("corners_saved") == 3u && count_of("corners_lost") == 0u, "three corners saved");

    /* The GTE has no exact point for the second corner: its entry must not keep the old one. */
    g_gte[13].valid = 0;
    hook(site);
    CHECK(!point(TABLE + 24u)->valid, "a refused corner has no exact point");
    CHECK(point(TABLE + 16u)->valid && point(TABLE + 32u)->valid, "its neighbours have one");
    CHECK(count_of("corners_saved") == 5u && count_of("corners_lost") == 1u, "one corner lost");
}

static void test_packets(uint32_t site)
{
    static const struct { uint32_t command; unsigned count, distance; } kind[8] = {
        {0x20, 3, 4}, {0x24, 3, 8}, {0x30, 3, 8}, {0x34, 3, 12}, {0x28, 4, 4}, {0x2C, 4, 8}, {0x38, 4, 8}, {0x3E, 4, 12}
    };
    for (unsigned k = 0; k < 8u; ++k) {
        start();
        project_table(g_wall);
        build(PACKET, kind[k].command, kind[k].count, kind[k].distance);
        hook(site);
        for (unsigned i = 0; i < kind[k].count; ++i) {
            CHECK(is_at(PACKET + 8u + kind[k].distance * i, corner(g_wall, i), 0), "command %02X corner %u",
                  (unsigned)kind[k].command, i);
        }
        CHECK(g_published == kind[k].count && !g_placed, "command %02X: only its corners", (unsigned)kind[k].command);
        CHECK(count_of("packets") == 1u && count_of("whole") == 1u, "counts");
    }
}

static void test_not_whole(void)
{
    for (unsigned missing = 0; missing < 4u; ++missing) for (int depth = 0; depth < 2; ++depth) {
        start();
        project_table(g_wall);
        build(PACKET, 0x3C, 4, 12);
        g_cpu.gpr[23] = 5;
        for (unsigned i = 0; i < 4u; ++i) point(PACKET + 8u + 12u * i)->valid = 1; /* left from an older picture */
        if (depth) point(TABLE + 8u * (5u - missing))->z = 0;
        else point(TABLE + 8u * (5u - missing))->valid = 0;
        hook(ROOM_LINK);
        for (unsigned i = 0; i < 4u; ++i) CHECK(!point(PACKET + 8u + 12u * i)->valid, "corner %u stays rounded", i);
        CHECK(!g_published && !g_placed && count_of("not_whole") == 1u && count_of("whole") == 0u, "nothing published");
    }
}

static void test_left_alone(void)
{
    for (unsigned i = 0; i < 4u; ++i) { /* a different word in the packet */
        start();
        project_table(g_wall);
        build(PACKET, 0x3C, 4, 12);
        write_word(PACKET + 8u + 12u * i, 0x00070007u);
        g_invalidated = 0;
        hook(ROOM_LINK);
        CHECK(!g_published && !g_placed && !g_invalidated && count_of("different_words") == 1u, "different word %u", i);
    }
    static const uint32_t other[4] = {0x02, 0x40, 0x64, 0xE1};
    for (unsigned i = 0; i < 4u; ++i) {
        start();
        project_table(g_wall);
        build(PACKET, other[i], 3, 8);
        g_invalidated = 0;
        hook(OBJECT_LINK);
        CHECK(!g_published && !g_invalidated && count_of("other_commands") == 1u && !count_of("packets"),
              "command %02X", (unsigned)other[i]);
    }
}

/* Middle of two points in the world. A screen position is the world position divided by the depth. */
static Corner middle(Corner a, Corner b)
{
    const double z = (a.z + b.z) / 2.0;
    const Corner m = {(a.x * a.z + b.x * b.z) / 2.0 / z, (a.y * a.z + b.y * b.z) / 2.0 / z, z};
    return m;
}

/* The game halves a wall into four pieces, and once more for sixteen. */
static unsigned halve(const Corner* w, unsigned count, int again, Corner out[][4], unsigned n)
{
    const Corner ab = middle(w[0], w[1]), ac = middle(w[0], w[2]);
    Corner part[4][4];
    if (count == 4u) {
        const Corner bd = middle(w[1], w[3]), cd = middle(w[2], w[3]), m = middle(ab, cd);
        const Corner p[4][4] = {{w[0], ab, ac, m}, {ab, w[1], m, bd}, {ac, m, w[2], cd}, {m, bd, cd, w[3]}};
        memcpy(part, p, sizeof p);
    } else {
        const Corner bc = middle(w[1], w[2]), none = {0, 0, 0};
        const Corner p[4][4] = {{w[0], ab, ac, none}, {ac, ab, bc, none}, {ab, w[1], bc, none}, {ac, bc, w[2], none}};
        memcpy(part, p, sizeof p);
        if (again) { /* in the second halving the game draws the middle triangle last */
            const Corner q[4][4] = {{w[0], ab, ac, none}, {ab, w[1], bc, none}, {ac, bc, w[2], none},
                                    {ac, ab, bc, none}};
            memcpy(part, q, sizeof q);
        }
    }
    for (unsigned i = 0; i < 4u; ++i) {
        if (again) n = halve(part[i], count, 0, out, n);
        else memcpy(out[n++], part[i], sizeof part[i]);
    }
    return n;
}

static double area(Corner a, Corner b, Corner c)
{
    return ((b.x - a.x) * (c.y - a.y) - (c.x - a.x) * (b.y - a.y)) / 2.0;
}

static void build_split(const Corner* table, unsigned count, unsigned total)
{
    project_table(table);
    build(PACKET, count == 4u ? 0x3C : 0x34, count, 12);
    g_cpu.gpr[22] = count == 4u ? 0x34u : 0x28u;
    g_cpu.gpr[23] = total;
    /* Any words will do: the game rounds the pieces twice. */
    for (unsigned k = 1; k < total; ++k) for (unsigned i = 0; i < count; ++i) {
        write_word(PACKET + k * g_cpu.gpr[22] + 8u + 12u * i, 0x00100000u * k + i);
    }
}

static void test_split(unsigned count, unsigned total)
{
    Corner w[4], piece[16][4];
    start();
    build_split(g_wall, count, total);
    hook(ROOM_LINK);
    for (unsigned i = 0; i < count; ++i) w[i] = corner(g_wall, i);
    CHECK(halve(w, count, total == 17u, piece, 0) == total - 1u, "pieces of the test");
    double sum = 0;
    for (unsigned k = 1; k < total; ++k) {
        const uint32_t at = PACKET + k * (count == 4u ? 0x34u : 0x28u) + 8u;
        Corner c[4];
        for (unsigned i = 0; i < count; ++i) {
            const Point* p = point(at + 12u * i);
            CHECK(p->placed && is_at(at + 12u * i, piece[k - 1u][i], 0.001), "wall of %u, piece %u corner %u: %f %f",
                  total, k, i, p->x16 / 65536.0, p->y16 / 65536.0);
            c[i] = (Corner){p->x16 / 65536.0, p->y16 / 65536.0, p->z};
        }
        sum += area(c[0], c[1], c[2]) + (count == 4u ? area(c[2], c[1], c[3]) : 0);
    }
    const double whole = area(w[0], w[1], w[2]) + (count == 4u ? area(w[2], w[1], w[3]) : 0);
    CHECK(count == 4u || fabs(sum - whole) < 0.5, "the pieces cover the wall once: %f of %f", sum, whole);
    CHECK(g_placed == (total - 1u) * count && g_published == count, "every corner once");
    CHECK(count_of("split_walls") == 1u && count_of("split_points") == (total - 1u) * count, "split counts");
}

static void test_split_limits(void)
{
    static const struct { double x, y; int out; } edge[8] = {
        {-1024, 5, 1}, {1023, 5, 1}, {5, -1024, 1}, {5, 1023, 1},
        {-1023, 5, 0}, {1022, 5, 0}, {5, -1023, 0}, {5, 1022, 0}
    };
    for (unsigned e = 0; e < 8u; ++e) for (unsigned i = 0; i < 4u; ++i) {
        Corner table[6];
        memcpy(table, g_wall, sizeof table);
        for (unsigned k = 0; k < 6u; ++k) { /* near enough to the edge that no side is too long */
            table[k].x += edge[e].x * 0.8;
            table[k].y += edge[e].y * 0.8;
        }
        table[5u - i].x = edge[e].x;
        table[5u - i].y = edge[e].y;
        start();
        build_split(table, 4, 5);
        for (unsigned a = PACKET + 0x34u; a < PACKET + 5u * 0x34u; a += 4u) point(a)->valid = 1;
        hook(ROOM_LINK);
        CHECK(g_published == (edge[e].out ? 0u : 4u), "the whole wall at edge %u", e);
        CHECK(g_placed == (edge[e].out ? 0u : 16u), "edge %u corner %u", e, i);
        CHECK(count_of("split_walls_at_limit") == (unsigned)edge[e].out, "limit count");
        for (unsigned k = 1; k < 5u && edge[e].out; ++k) for (unsigned c = 0; c < 4u; ++c) {
            CHECK(!point(PACKET + k * 0x34u + 8u + 12u * c)->valid, "a piece at the limit keeps no old point");
        }
    }
}

/* The console drops triangles with a side of more than 1023 x 511. */
static void test_too_large(void)
{
    static const struct { unsigned count; double x[4], y[4]; int out; } form[10] = {
        {3, {-500, 523, 0, 0}, {0, 0, 50, 0}, 0}, {3, {-500, 524, 0, 0}, {0, 0, 50, 0}, 1},
        {3, {0, 9, 5, 0}, {-255, 0, 256, 0}, 0}, {3, {0, 9, 5, 0}, {-255, 0, 257, 0}, 1},
        {3, {0, 524, -500, 0}, {0, 0, 50, 0}, 1}, {4, {0, 10, 20, 30}, {0, 257, -255, 9}, 1},
        {4, {0, 100, -100, 30}, {-256, 0, 9, 256}, 0}, /* only the corners 0 and 3 are far apart */
        {4, {0, -500, 20, 524}, {0, 5, 90, 99}, 1}, {4, {0, 10, -500, 524}, {0, 5, 90, 99}, 1},
        {4, {-500, 10, 524, 50}, {0, 5, 90, 99}, 1}
    };
    for (unsigned f = 0; f < 10u; ++f) for (unsigned total = 1; total <= 5u; total += 4u) {
        Corner table[6];
        memcpy(table, g_wall, sizeof table);
        for (unsigned i = 0; i < form[f].count; ++i) {
            table[5u - i].x = form[f].x[i];
            table[5u - i].y = form[f].y[i];
        }
        start();
        build_split(table, form[f].count, total);
        point(PACKET + 8u)->valid = 1;
        hook(ROOM_LINK);
        CHECK(point(PACKET + 8u)->valid == !form[f].out && g_published == (form[f].out ? 0u : form[f].count),
              "form %u", f);
        CHECK(count_of("too_close") == (unsigned)form[f].out, "count of form %u", f);
        CHECK(g_placed == (total - 1u) * form[f].count, "the pieces of a large wall are placed: form %u", f);
    }
}

static void test_extremes(void)
{
    start();
    build_split(g_wall, 4, 17);
    for (unsigned i = 2; i < 6; ++i) {
        Point* p = point(TABLE + 8u * i);
        p->x16 = INT32_MIN;
        p->y16 = INT32_MAX;
        p->z = 65535;
    }
    hook(ROOM_LINK);
    const Point* center = point(PACKET + 4u * 0x34u + 44u);
    CHECK(center->placed && center->x16 == INT32_MIN && center->y16 == INT32_MAX && center->z == 65535,
          "16.16 limits at maximum depth");

    start();
    project(OBJECT_STORE, 253, g_wall);
    build(PACKET, 0x20, 3, 4);
    write_word(POLYGON, 0x00FDFEFFu);
    for (unsigned i = 0; i < 3; ++i) write_word(PACKET + 8u + 4u * i, rounded(g_wall[2u - i]));
    g_command("0", NULL, 0);
    g_command("1", NULL, 0);
    hook(OBJECT_LINK);
    CHECK(is_at(PACKET + 8u, g_wall[2], 0), "index 255 or last switch lost");
}

static void test_reuse(void)
{
    start();
    build_split(g_wall, 4, 5);
    hook(ROOM_LINK);
    point(TABLE + 40u)->z = 0;
    hook(ROOM_LINK);
    CHECK(!point(PACKET + 0x34u + 8u)->valid, "missing depth left a stale split point");

    start();
    project_table(g_wall);
    g_command("0", NULL, 0);
    Corner changed[3] = {g_wall[3], g_wall[4], g_wall[5]};
    changed[2].x += 0.0625; /* same pixel, different projection */
    project(ROOM_STORE, 3, changed);
    g_command("1", NULL, 0);
    build(PACKET, 0x34, 3, 12);
    hook(ROOM_LINK);
    CHECK(!g_published, "resuming mid-model reused points from before the pause");

    start();
    build_split(g_wall, 4, 5);
    g_cpu.gpr[22] = 0;
    hook(ROOM_LINK);
    CHECK(g_published == 4 && !g_placed, "zero stride overwrote the parent packet");
}

static void test_no_split(void)
{
    static const unsigned number[2] = {5, 17};
    for (unsigned i = 0; i < 2u; ++i) { /* object renderer: flags, not a number of packets */
        start();
        build_split(g_wall, 4, number[i]);
        hook(OBJECT_LINK);
        CHECK(g_published == 4u && !g_placed && !count_of("split_walls"), "object with %u in s7", number[i]);
    }
    start();
    build_split(g_wall, 4, 5);
    g_cpu.gpr[23] = 4;
    hook(ROOM_LINK);
    CHECK(g_published == 4u && !g_placed, "only 5 and 17 are split walls");
}

static void test_pictures(void)
{
    start();
    build_split(g_wall, 4, 5);
    hook(ROOM_LINK); /* picture 1 in the first buffer: 20 points */
    g_invalidated = 0;
    hook(FLIP);
    hook(FLIP); /* Smooth Motion */
    CHECK(!g_invalidated && point(PACKET + 8u)->valid, "Flip erases nothing");

    g_manual = 0;
    project(OBJECT_STORE, 0, g_wall);
    CHECK(g_manual, "light tracking is asked for again after a Flip");
    CHECK(point(PACKET + 8u)->valid && point(PACKET + 0x34u + 8u)->valid, "picture 1 is still shown");
    build(PACKET_2, 0x3C, 4, 12);
    hook(ROOM_LINK); /* picture 2 in the second buffer */
    CHECK(point(PACKET_2 + 8u)->valid, "picture 2");

    hook(FLIP);
    CHECK(point(PACKET + 8u)->valid, "still nothing");
    project(OBJECT_STORE, 0, g_wall); /* picture 3 uses the first buffer again */
    for (unsigned k = 0; k < 5u; ++k) for (unsigned i = 0; i < 4u; ++i) {
        CHECK(!point(PACKET + k * 0x34u + 8u + 12u * i)->valid, "picture 1 is gone: packet %u corner %u", k, i);
    }
    CHECK(point(PACKET_2 + 8u)->valid, "picture 2 is still shown");
    build(PACKET, 0x3C, 4, 12);
    hook(ROOM_LINK);
    CHECK(point(PACKET + 8u)->valid, "picture 3 at the addresses of picture 1");
    hook(FLIP);
    hook(OBJECT_LINK);
    CHECK(!point(PACKET_2 + 8u)->valid, "a link hook cleans too");
}

static void test_full_list(void)
{
    /* Fill the list up to `left` free places with untextured quads, four corners each. */
    static const unsigned left[4] = {20, 16, 4, 0};
    for (unsigned t = 0; t < 4u; ++t) {
        start();
        project_table(g_wall);
        build(PACKET_2, 0x28, 4, 4);
        for (unsigned i = 0; i < (LIST_SIZE - left[t]) / 4u; ++i) hook(OBJECT_LINK);
        CHECK(!count_of("list_full"), "not full yet");
        build_split(g_wall, 4, 5);
        point(PACKET + 0x34u + 8u)->valid = 1;
        point(PACKET + 8u)->valid = 1;
        g_placed = 0;
        hook(ROOM_LINK);
        CHECK(point(PACKET + 8u)->valid == (left[t] >= 4u), "whole wall with %u places", left[t]);
        CHECK(g_placed == (left[t] == 20u ? 16u : 0u), "all pieces or none with %u places", left[t]);
        if (left[t] < 20u) CHECK(!point(PACKET + 0x34u + 8u)->valid, "stale piece with %u slots", left[t]);
        CHECK(count_of("list_full") == (left[t] == 20u ? 0u : 1u), "full list is counted");
    }
}

static void test_near_clip(void)
{
    start();
    build_split(g_wall, 4, 5);
    g_cpu.gpr[21] = NEAR_CLIP_DEPTH;
    for (unsigned i = 0; i < 4u; ++i) point(PACKET + 8u + 12u * i)->valid = 1; /* corners of the near clip */
    g_invalidated = 0;
    hook(ROOM_LINK);
    CHECK(!g_published && !g_placed && !g_invalidated && point(PACKET + 8u)->valid, "near clip first: left alone");
    CHECK(count_of("near_clip_walls") == 1u && !count_of("packets"), "near clip count");
    g_cpu.gpr[21] = NEAR_CLIP_DEPTH - 8u; /* near clip second: an ordinary depth at our hook */
    hook(ROOM_LINK);
    CHECK(g_published == 4u, "near clip second");
}

static void check_dead(unsigned cleared, const char* when)
{
    g_invalidated = g_published = g_placed = 0;
    g_manual_calls = 0;
    project_table(g_wall);
    build(PACKET, 0x3C, 4, 12);
    hook(ROOM_LINK);
    hook(OBJECT_LINK);
    hook(FLIP);
    hook(ROOM_LINK);
    CHECK(g_invalidated == cleared && !g_published && !g_placed && !g_manual_calls, "%s", when);
    for (unsigned i = 0; i < 6; ++i) CHECK(!point(TABLE + 8u * i)->valid, "%s entry %u", when, i);
}

static void test_option(void)
{
    static const struct { int original, environment, on; } choice[6] = {
        {0, -1, 1}, {1, -1, 0}, {0, 0, 0}, {1, 1, 1}, {0, 1, 1}, {1, 0, 0}
    };
    for (unsigned i = 0; i < 6u; ++i) {
        start();
        g_original = choice[i].original;
        g_environment = choice[i].environment;
        g_requests = g_manual_calls = 0;
        g_activate();
        CHECK(g_requests == choice[i].on && g_manual_calls == choice[i].on, "choice %u", i);
        CHECK((int)count_of("on") == choice[i].on, "on in choice %u", i);
        if (!choice[i].on) check_dead(0, "no hook does anything when off");
    }
    start();
    g_active = 0;
    check_dead(0, "no hook does anything without exact points in the framework");

    char reply[1024];
    start();
    g_command("0", reply, sizeof reply);
    project_table(g_wall); /* the pause begins */
    g_session_reset();
    check_dead(0, "a session reset ends a debug pause");

    start();
    g_original = 1;
    g_activate();
    g_command("0", reply, sizeof reply);
    check_dead(0, "no pause when the option is off");

    start();
    build_split(g_wall, 4, 5);
    hook(ROOM_LINK);
    CHECK(!g_requests, "only an activation asks the framework");
    g_session_reset();
    memset(g_points, 0, sizeof g_points);
    check_dead(0, "a session without this plugin");
}

/* Points of two pictures, one in each list. */
static void two_pictures(void)
{
    start();
    build_split(g_wall, 4, 5);
    hook(ROOM_LINK);
    hook(FLIP);
    project_table(g_wall);
    build(PACKET_2, 0x3C, 4, 12);
    hook(ROOM_LINK);
    CHECK(point(PACKET + 8u)->valid && point(PACKET_2 + 8u)->valid, "two pictures");
}

static void test_load(void)
{
    two_pictures();
    memset(g_points, 0, sizeof g_points); /* the framework drops all points at a load */
    g_load();
    g_invalidated = g_published = 0;
    build(PACKET, 0x3C, 4, 12);
    hook(ROOM_LINK);
    CHECK(count_of("on") == 1u, "still on after a load");
    CHECK(!g_published, "a table without points publishes nothing");
    CHECK(g_invalidated == 4u, "the lists are empty after a load: %u", g_invalidated);
    project_table(g_wall);
    build(PACKET, 0x3C, 4, 12);
    hook(ROOM_LINK);
    CHECK(point(PACKET + 8u)->valid, "works on after a load");
    hook(FLIP);
    project_table(g_wall);
    CHECK(point(PACKET + 8u)->valid, "the new picture is still shown");
    hook(FLIP);
    g_invalidated = 0;
    project_table(g_wall);
    CHECK(!point(PACKET + 8u)->valid && g_invalidated == 10u, "only the new points are dropped: %u", g_invalidated);
}

static void test_guest_unchanged(void)
{
    static const uint32_t site[5] = {OBJECT_STORE, ROOM_STORE, OBJECT_LINK, ROOM_LINK, FLIP};
    start();
    build_split(g_wall, 4, 17);
    for (unsigned i = 0; i < 32u; ++i) if (!g_cpu.gpr[i]) g_cpu.gpr[i] = 0x01010101u * i;
    memcpy(g_ram_before, g_ram, sizeof g_ram);
    g_cpu_before = g_cpu;
    for (unsigned i = 0; i < 5u; ++i) {
        hook(site[i]);
        CHECK(!memcmp(&g_cpu, &g_cpu_before, sizeof g_cpu), "registers after %08X", (unsigned)site[i]);
        CHECK(!memcmp(g_ram, g_ram_before, sizeof g_ram), "memory after %08X", (unsigned)site[i]);
    }
}

static void test_command(void)
{
    static const char* const names[14] = {
        "on", "corners_saved", "corners_lost", "packets", "whole", "not_whole", "different_words", "other_commands",
        "near_clip_walls", "split_walls", "split_points", "split_walls_at_limit", "list_full",
        "too_close"
    };
    char reply[1024];
    start();
    build_split(g_wall, 4, 5);
    hook(ROOM_LINK);
    for (unsigned i = 0; i < 14u; ++i) (void)count_of(names[i]);
    const int length = g_command(NULL, reply, sizeof reply);
    CHECK(length == (int)strlen(reply) && reply[0] == '{' && reply[length - 1] == '}', "complete reply");
    for (int size = 0; size <= length + 1; ++size) {
        char small[1024];
        memset(small, '#', sizeof small);
        const int used = g_command(NULL, small, size);
        const char* expected = size > length ? reply : size > 2 ? "{}" : "";
        CHECK(small[size] == '#', "size %d: written past the end", size);
        if (size) CHECK(!strcmp(small, expected) && used == (int)strlen(small), "size %d", size);
    }
    CHECK(g_command(NULL, NULL, 100) == 0, "no buffer");

    /* The command comes from another thread: nothing changes before the next hook. */
    CHECK(count_of("whole") == 1u, "one packet");
    g_command("clear", reply, sizeof reply);
    CHECK(count_of("whole") == 1u, "clear waits for a hook");
    hook(FLIP);
    project_table(g_wall);
    CHECK(count_of("whole") == 0u && count_of("corners_saved") == 6u, "cleared, then counted");

    two_pictures();
    g_invalidated = 0;
    g_command("0", reply, sizeof reply);
    CHECK(!g_invalidated && count_of("on") == 1u, "off waits for a hook");
    hook(ROOM_LINK);
    CHECK(count_of("on") == 0u, "off");
    CHECK(!point(PACKET + 8u)->valid && !point(PACKET + 0x34u + 8u)->valid && !point(PACKET_2 + 8u)->valid,
          "off takes the points away");
    check_dead(6, "only overwritten table entries are cleared during a debug pause");
    g_command("1", reply, sizeof reply);
    project_table(g_wall);
    CHECK(count_of("on") == 1u && g_manual_calls >= 1 && point(TABLE)->valid, "on again");

    g_command("0", reply, sizeof reply);
    g_activate();
    project_table(g_wall);
    CHECK(count_of("on") == 1u, "a new session drops an old request");
}

int main(void)
{
    test_hooks();
    test_table(OBJECT_STORE);
    test_table(ROOM_STORE);
    test_packets(OBJECT_LINK);
    test_packets(ROOM_LINK);
    test_not_whole();
    test_left_alone();
    for (unsigned count = 3; count <= 4; ++count) {
        test_split(count, 5);
        test_split(count, 17);
    }
    test_split_limits();
    test_too_large();
    test_extremes();
    test_reuse();
    test_no_split();
    test_pictures();
    test_full_list();
    test_near_clip();
    test_option();
    test_load();
    test_guest_unchanged();
    test_command();
    if (g_failures) {
        printf("%d of %d checks failed\n", g_failures, g_checks);
        return 1;
    }
    printf("%d checks passed\n", g_checks);
    return 0;
}
