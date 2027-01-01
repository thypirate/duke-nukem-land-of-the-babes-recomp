/* The menu looks, save states and launcher of Duke Nukem: Land of the Babes. */
#if defined(RECOMP_LAUNCHER) && defined(__has_include)
#if __has_include("recomp_ui_psx_menu.h") && __has_include("psx_menu_host.h")
#include "common/launcher_look.h"
#include "menu_looks.h"
#include "mod_plugins.h"
#include "psx_menu_host.h"
#include "psx_savestate_menu.h"
#include "recomp_ui_psx_menu.h"

static const char *const k_smooth_motion[] = {"Original", "Smooth"};
static const char *const k_aspect_ratio[] = {"4:3", "16:9", "21:9", "Fit window"};
static const char *const k_side_bars[] = {"Black", "Mirror", "Stretch", "Repeat"};
static const char *const k_wide_movies[] = {"Original", "Full height"};
static const char *const k_on_off[] = {"Off", "On"};
static const char *const k_right_stick[] = {"Original", "Camera"};
static const char *const k_camera_speed[] = {"Slow", "Normal", "Fast"};
static const char *const k_aim_view[] = {"Original", "Shoulder"};
static const char *const k_response[] = {"Original", "Quick"};
static const char *const k_select[] = {"Original", "Next weapon"};
static const char *const k_steady_geometry[] = {"Original", "Steady"};
static const char *const k_far_models[] = {"Original", "Full"};
static const char *const k_climb[] = {"Original", "In front"};
static const char *const k_frame_rate_values[] = {"original", "smooth"};
static const char *const k_aspect_values[] = {"4_3", "16_9", "21_9", "fit"};
static const char *const k_side_bar_values[] = {"black", "mirror", "stretch", "repeat"};
static const char *const k_movie_values[] = {"original", "full"};
static const char *const k_boolean_values[] = {"false", "true"};
static const char *const k_stick_values[] = {"original", "on"};
static const char *const k_speed_values[] = {"slow", "normal", "fast"};
static const char *const k_aim_view_values[] = {"original", "shoulder"};
static const char *const k_response_values[] = {"original", "quick"};
static const char *const k_select_values[] = {"original", "weapon"};
static const char *const k_geometry_values[] = {"original", "steady"};
static const char *const k_far_model_values[] = {"original", "full"};
static const char *const k_climb_values[] = {"original", "front"};

static const RecompUiPsxMenuRow k_game_rows[] = {
    {.page = "Game", .label = "Smooth Motion",
     .help = "Adds pictures between game updates. Original keeps the usual 12 to 30 fps.",
     .choices = k_smooth_motion, .choice_count = 2, .package = "dnlb.enhancement.smooth-motion",
     .feature = "smooth-motion", .option = "frame_rate", .values = k_frame_rate_values},
    {.page = "Game", .label = "Aspect ratio",
     .help = "Choose the width of the single-player view. Applies with a restart.",
     .choices = k_aspect_ratio, .choice_count = 4, .package = "dnlb.enhancement.widescreen",
     .feature = "widescreen", .option = "aspect", .values = k_aspect_values},
    {.page = "Game", .label = "Side bars at 4:3",
     .help = "Black, or a dimmed copy of the picture. Applies with a restart.",
     .choices = k_side_bars, .choice_count = 4, .package = "dnlb.enhancement.widescreen",
     .feature = "widescreen", .option = "side_fill", .values = k_side_bar_values},
    {.page = "Game", .label = "Wide movies",
     .help = "Story movies at the full height of the screen. Nothing is cut off. Applies with a restart.",
     .choices = k_wide_movies, .choice_count = 2, .package = "dnlb.enhancement.widescreen",
     .feature = "widescreen", .option = "movie_fit", .values = k_movie_values},
    {.page = "Game", .label = "Fill side gaps",
     .help = "Draws the missing walls beside the camera in wide views. Applies with a restart.",
     .choices = k_on_off, .choice_count = 2, .package = "dnlb.enhancement.widescreen",
     .feature = "widescreen", .option = "fill_gaps", .values = k_boolean_values},
    {.page = "Controls", .label = "Right stick",
     .help = "Turn the view around Duke. Original leaves the stick unused.",
     .choices = k_right_stick, .choice_count = 2, .package = "dnlb.enhancement.right-stick-camera",
     .feature = "right_stick_camera", .option = "mode", .values = k_stick_values},
    {.page = "Controls", .label = "Camera speed", .help = "Set how fast the view turns and tilts.",
     .choices = k_camera_speed, .choice_count = 3, .package = "dnlb.enhancement.right-stick-camera",
     .feature = "right_stick_camera", .option = "speed", .values = k_speed_values},
    {.page = "Controls", .label = "Invert left and right", .help = "Push right to look left.",
     .choices = k_on_off, .choice_count = 2, .package = "dnlb.enhancement.right-stick-camera",
     .feature = "right_stick_camera", .option = "invert_x", .values = k_boolean_values},
    {.page = "Controls", .label = "Invert up and down", .help = "Push up to look down.",
     .choices = k_on_off, .choice_count = 2, .package = "dnlb.enhancement.right-stick-camera",
     .feature = "right_stick_camera", .option = "invert_y", .values = k_boolean_values},
    {.page = "Controls", .label = "Aim view",
     .help = "Shoulder keeps Duke in sight, and the right stick aims. Original hides him.",
     .choices = k_aim_view, .choice_count = 2, .package = "dnlb.enhancement.right-stick-camera",
     .feature = "right_stick_camera", .option = "aim_view", .values = k_aim_view_values},
    {.page = "Controls", .label = "Turning and aiming",
     .help = "Quick reacts a little sooner. Original is the PlayStation timing.",
     .choices = k_response, .choice_count = 2, .package = "dnlb.enhancement.response",
     .feature = "response", .option = "mode", .values = k_response_values},
    {.page = "Controls", .label = "Select button",
     .help = "Press for the next weapon, hold for the inventory. Original opens it at once.",
     .choices = k_select, .choice_count = 2, .package = "dnlb.enhancement.select-weapon",
     .feature = "select-weapon", .option = "mode", .values = k_select_values},
    /* Takes the place of the common PGXP row, whose key it names: here the Steady Geometry plugin does that work. */
    {.page = "Graphics", .label = "Steady Geometry", .key = "graphics.pgxp",
     .help = "Walls and characters look steadier. Textures bend less. Applies with a restart.",
     .choices = k_steady_geometry, .choice_count = 2, .package = "dnlb.enhancement.geometry",
     .feature = "geometry", .option = "mode", .values = k_geometry_values},
    {.page = "Graphics", .label = "Far characters",
     .help = "Full keeps every detail on distant characters. Original uses the simpler models.",
     .choices = k_far_models, .choice_count = 2, .package = "dnlb.enhancement.full-models",
     .feature = "full-models", .option = "mode", .values = k_far_model_values},
    {.page = "Graphics", .label = "Duke on a fence",
     .help = "In front keeps the wire behind him while he climbs. Original can hide parts of him.",
     .choices = k_climb, .choice_count = 2, .package = "dnlb.enhancement.climb",
     .feature = "climb", .option = "mode", .values = k_climb_values},
};

PSX_MOD_CONSTRUCTOR(dnlb_register_game_menu) {
    recomp_ui_psx_menu_set_look(port_menu_look_duke_nukem(
        k_game_rows, (int)(sizeof k_game_rows / sizeof k_game_rows[0])));
    (void)psx_menu_set_provider(recomp_ui_psx_menu_provider());
    psx_savestate_menu_set_painter(port_savestate_look_duke_nukem());
    recomp_launcher_set_look(port_launcher_look_duke_nukem());
}
#endif
#endif
