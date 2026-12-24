/* Samus Returns' own features on alinkbetweenscreens, as the emulator-based build has them (src/albw): the player's settings,
 * the amiibo extras and cheats. C interface for the runtime; the parts live in runtime/albw/ (C++, sharing src/albw's
 * headers). */
#pragma once
#include <stddef.h>
#include <stdint.h>
#include "../release.h"   /* the game's addresses in the running release */
#ifdef __cplusplus
extern "C" {
#endif

/* Reads the launcher's settings (user/albw/settings.ini, [General]) into the settings overlay (overlay_host.cpp), which
   publishes them: the single-screen presentation's options, the extras, the frame rate. Missing keys keep the main
   build's defaults. Returns 0 when the file was read. */
int albw_settings_load(const char *path);
/* Game frame rate the settings ask for (30, 60, 90, 120 or 144). */
int albw_settings_frame_rate(void);
/* The game's language (a 3DS system language: 1 English, 2 French, 5 Spanish, 3 German, 4 Italian, 8 Dutch) and the
   console region it needs (1 USA, 2 Europe: the game shows German, Italian and Dutch only there) */
int albw_settings_language(void);
int albw_settings_region(void);
int albw_settings_wide_culling(void);          /* the game draws all of a wider view (the menu's "Draw only the 3DS's view" off) */
/* 3DS mode (the Game tab's, off by default): once the settings are read, 1 when the game plays so (both screens, the
   3DS's 5:3 view, the HUD on the touch screen; the caller sets the screens) */
int albw_original_3ds_start(void);
const char *albw_settings_window_aspect(void); /* "4:3" or "5:3" in that mode as played (not in 3DS mode): the window's shape; else NULL */
void albw_state_quick_save(void);             /* state.c: the settings' Quick save and Quick load (main thread) */
void albw_state_quick_load(void);
const char *albw_state_message(void);          /* state.c: "Saved", "Loaded"... once, for the screen */
int albw_fxaa(void);                           /* FXAA on the game's picture (#51) */
int albw_smooth_packs(void);                   /* texture packs' textures filtered smoothly (#51) */
int albw_grade(float *v);                      /* brightness, contrast, saturation into v[0..2] (#25); 0 when all are 1 */
float albw_bloom(void);                        /* the player's Bloom setting, 1 = the game's glow as drawn */
int albw_hdr(float *peak, float *paper);       /* HDR on; its brightness in nits (0 = the display's) */
/* stereoscopic 3D (#17): 0 off, 1 side by side at half width (each eye squeezed into half the window: 3D TVs, Acer
   SpatialLabs), 2 side by side at full width (each eye half the window at its own shape: VR viewers, a double-wide
   window); *depth the 3DS's 3D slider (0..1), *swap the eyes swapped (the right eye on the left) */
int albw_stereo(float *depth, int *swap);
int  albw_settings_save(void);           /* the overlay's player settings back into the settings file; 0 when written */
const char *albw_settings_file(void);    /* settings.ini */

/* alinkbetweenscreens's exit code asking the launcher to start it again (the overlay's Restart) */
#define ALBW_EXIT_RESTART 75
/* ... and to open its window (the overlay's Quit to the launcher, in a game started without it: launcher.cpp) */
#define ALBW_EXIT_LAUNCHER 76

/* ---- Discord Rich Presence (discord.cpp; the Game tab's setting). Not in the Android app. ---- */
void albw_discord_start(int launcher);         /* the connection to the Discord app: the launcher's ("In the launcher") or the game's */
void albw_discord_hold(int held);              /* the launcher while the game runs: its presence cleared, its connection closed */
int  albw_credits_showing(void);               /* patches.cpp: the credits are on (their update ran in the last half second) */
void albw_discord_tick(void);                  /* main.c, every 2 s on the main thread: what the game is at (albw_presence) */
void albw_discord_stop(void);                  /* the end: the presence cleared */
/* screen.cpp: what the player is doing, in words ("Exploring Hyrule"), and a second line or "" ("Near Kakariko Village") */
void albw_presence(char *details, int details_size, char *state, int state_size);
/* Bug reports from the game's menu (launcher.cpp, the REPORT tab): its user folder at the start, each frame's news
   for the menu (overlay_host.cpp), and a report under way stopped when the game closes */
void albw_report_game_start(const char *user_dir);
void albw_report_tick(void);
void albw_report_stop(void);
/* Save sync with the player's own save server (save_sync.cpp; recomp_saves/recomp_saves_c.h for the rest): on when
   user_dir has save_server.json and this is no test run (input_none: --input=none). 1 when on. */
int  albw_save_sync_start(const char *user_dir, int input_none);

/* ---- game mods (mods.cpp, layered_fs.cpp; the launcher's Mods and Textures tabs) ---- */
/* The user folder (ending in '/'), settings.ini and alinkbetweenscreens's folder; then, before the dump is read, the enabled
   mods and texture packs (the packs only when none were given with --texture-pack) */
void albw_mods_init(const char *user, const char *settings, const char *exe);
void albw_mods_boot(int packs_given);
int  albw_mods_exheader(uint8_t *ex, size_t size);             /* 1: the first mod's exheader.bin is in ex */
int  albw_mods_code(uint8_t **code, uint32_t *size, uint32_t room);   /* 1: changed (code.bin, IPS, BPS), -1: does not fit */
/* The RomFS the game reads: the dump's level-3 image, or one rebuilt with the mods' files (albw_romfs_layered) */
int      albw_romfs_open(const char *dump, uint64_t offset, uint64_t size);
int      albw_romfs_layered(void);
uint64_t albw_romfs_size(void);
size_t   albw_romfs_read(uint64_t offset, size_t length, uint8_t *out);
/* A read of the game file for the game failed (fs.c, albw_romfs_read): the log names the file and why (dump_error) */
void     albw_romfs_read_failed(uint64_t offset, uint64_t length);

/* Rewrites the game's instructions for the extras that are on (src/albw/cheats.h Patches: galleries, Fusion Mode, the
   Fusion suit, Hard Mode), after .code is in memory. The recompiled code hands each rewritten word to interp.c. */
void albw_apply_patches(void);
/* Once the native code is loaded: the functions holding the words it does not check (patches added since players
   built theirs) run on the interpreter. */
void albw_patches_module_loaded(void);
void albw_draw_lists_install(void);   /* the level's pieces past the 3DS's budget of 300, for the wider view (draw_lists.cpp) */

/* ---- the scene (screen.cpp), from the stage the game loads (layered_fs.cpp) ---- */
enum { ALBW_SCENE_BOOT, ALBW_SCENE_TITLE, ALBW_SCENE_MAP, ALBW_SCENE_DEMO, ALBW_SCENE_COURSE };
void albw_scene_note(const char *path);          /* a RomFS file the game read whole (/StageData/<name>Stage<part><n>.szs) */
int  albw_scene(void);                           /* ALBW_SCENE_* */
int  albw_course_shown(void);                    /* the touch screen draws a course's HUD (reliable after a save state) */
int  albw_scene_name(char *out, int size);       /* the stage's name ("CourseSelectW1"); its length */
/* pica.c: the touch screen's menu (its draws drawn again into the top screen) shows: the pad takes the menus' layout */
int  albw_overlay_menu_shown(void);
void albw_overlay_menu_set(int on);              /* pica.c: it was drawn into this frame's top screen */
/* pica.c, at each top-screen frame: whether the touch screen's menu goes on the top screen now */
int  albw_overlay_wanted(void);
int  albw_course_hud_on_top(void);               /* the touch screen's course HUD drawn on the top screen too (pica.c hud_replay) */
/* pica.c, at each touch screen frame: the keys of the textures it drew with (their content: pica.c tex_key) */
void albw_overlay_textures(const uint32_t *keys, int count, int covered);   /* (covered: solid black over all of it, drawn last) */
/* ...and where, in the top screen's color buffer (240 across x 400 along): its top-left place[0], place[1], its scale
   across and along place[2], place[3]; *dim the game's picture's dimming behind it (0..1). 0: not shown. */
int  albw_overlay_place(float place[4], float *dim);

/* ---- the single screen (screen.cpp; msr2ds's compositor's interface) ---- */
/* One quad over the view, in window (drawable) pixels: a region of the bottom screen (style[3] = mode 0 plain,
   1 luma-keyed, 3 drawn over black), a solid fill (mode 2), or a sprite of one of the game's atlases (source 3; mode 4
   an additive one tinted, 5 tinted by color, 6 additive tinted by color). albw.frag reads these as they are. */
typedef struct {
    float dst[4];     /* x, y, w, h */
    float src[4];     /* bottom screen u0, v0, u1, v1 (0..1, screen-oriented) */
    float style[4];   /* opacity, key low (mode 3: gain), key high, mode */
    int feather;      /* soft edge in percent of the quad; bits 8-11 keep the left, top, right, bottom edges hard */
    int circle;       /* circular mask radius in percent (0: none) */
    int source;       /* 1: the beam slots as held (video.c's copy of the bottom screen before R, albw_beams_held);
                         2: the menu as last seen (video.c's copy of the bottom screen while it read as one, albw_menu_live);
                         3: one of the game's atlases, atlas (albw_gui_atlas; src in it, 0..1) */
    int atlas;        /* source 3: ALBW_ATLAS_* */
    float color[4];   /* fill color */
    int turn;         /* src turned in dst by quarter turns (AlbwGuiItem.turn; albw.vert) */
} AlbwQuad;

typedef struct {
    float top[4];     /* where the top screen goes (x, y, w, h): the view, moved aside in the gallery */
    float panel[4];   /* the bottom screen's panel (menus; touches map into it while albw_panel_visible()) */
    const AlbwQuad *quads;   /* to draw after the top screen, in order; valid until the next call */
    int count;
} AlbwFrame;

void albw_set_single(int on);       /* the single-screen layout is on: widescreen squeeze, backdrop skip, compositor */
int  albw_single(void);
/* Each presented frame: classifies the bottom screen (320x240 RGBA rows, or NULL), advances the fades from the
   host time (s) and the 3DS buttons (Start opens the pause menu), lays out a ww x wh window. */
void albw_compose(const uint8_t *bottom, double now, unsigned buttons, float ww, float wh, AlbwFrame *out);
void albw_single_layout(float ww, float wh, float top[4], float panel[4]);
/* R held (missiles): the HUD's beam slots come from video.c's copy of the bottom screen made before (quads with
   source 1); video.c copies the slots' column each frame this is 0 */
int  albw_beams_held(void);
/* The bottom screen reads as a menu this frame: video.c copies it, and the panel's quads with source 2 sample that copy
   while it does not (the panel fading out as the game draws something else there) */
int  albw_menu_live(void);
int  albw_panel_visible(void);
/* pica_vk: the clip-space scale of the top screen's world draws (x down the screen, y across: widescreen and zoom) */
void albw_world_scale(float *sx, float *sy);
/* pica_sw.c: the same for the game's interface on the top screen, without the zoom (its own shape in a wider view) */
void albw_ui_scale(float *sx, float *sy);
/* pica_sw.c: the edges the HUD keeps to in a wider view (clip units from the middle: 1 the view's; less with "HUD within 16:9") */
void albw_ui_edges(float *ex, float *ey);
void albw_world_shift(float *ox, float *oy);   /* the world's clip offset with its zoom (screen.cpp: a world map's) */
int albw_world_in_play(void);   /* the compositor's "in play" (the zoom applies) */
void albw_camera_frame(double now);   /* each VBlank: the game's camera gets the field of view the zoomed view needs (camera_fov.cpp) */
float albw_fov_gain(float px);   /* the renderer: how much wider than the game's that field of view is, for a draw with the camera's projection (x scale px) */
int albw_samus_view(float *h, float *v);   /* Samus on the top screen in the game's own view (5:3, zoom 1): h right, v up, -1..1; 0 if none */
int albw_map_marker(float *x, float *y);   /* minimap.cpp: her marker on the HUD's map as the game draws it (bottom screen pixels); 0 if none */
int albw_map_focus(void);   /* minimap.cpp: the game's map shows a place of its own (1: the DNA scanner's way, 2: another); 0 if not */
int albw_input_pad_active(void);   /* the last input came from a gamepad (glyphs.cpp) */
void albw_input_device(int pad, int sdl_type);   /* video.c: the input just used (0 = keyboard/mouse, 2 = the touch controls), for the button names and icons (glyphs.cpp) */
/* The touch controls (touch_controls.cpp, #45): what the game shows, which says what they are (screen.cpp): play; someone
   talking or a cutscene; the map pulled up; a menu of the touch screen; Items or Gear; the title and the story, where a touch is A;
   3DS mode */
enum { ALBW_TOUCH_PLAY, ALBW_TOUCH_TALK, ALBW_TOUCH_MAP, ALBW_TOUCH_MENU, ALBW_TOUCH_EQUIP, ALBW_TOUCH_TAP, ALBW_TOUCH_3DS };
int albw_touchpad_mode(void);
int albw_touchpad_here(void);   /* a phone or a tablet */
void albw_input_bindings_changed(void);
/* The game's menus take the bindings as play does (glyphs.cpp; until the playtest build 0.1.0z a pad's bottom face button chose and its
   right one went back in them, the menus' layout): albw_buttons_state (screen.cpp, each frame) says whether a menu
   shows, albw_menu_buttons whether a pad's buttons follow a layout of their own now (0), albw_pad_choose the SDL button
   that chooses in touch mode (the one bound to the game's A), albw_settings_choose in the port's settings menu (the
   bottom one, a Nintendo pad's right one, whatever the bindings). */
void albw_buttons_state(int input, int icons);
int albw_menu_buttons(void);
int albw_pad_choose(void);
int albw_pad_back(void);   /* the SDL button that goes back there */
int albw_settings_choose(void);
int albw_settings_back(void);
int albw_glyph_sheet(const uint8_t *level0, uint32_t w, uint32_t h, int fmt);   /* pica_vk.c: one of the face-button icon sheets (1, 2) or 0 */
void albw_glyph_patch(int sheet, uint8_t *rgba, uint32_t w, uint32_t h);
/* ...and before it, for a texture pack's: the characters its font lacks, from the game's sheet (level0, gw x gh), into out */
void albw_glyph_fill(int sheet, const uint8_t *level0, uint32_t gw, uint32_t gh, const uint8_t *pack, uint8_t *out, uint32_t w, uint32_t h);
unsigned albw_glyph_version(void);
unsigned albw_glyph_version_of(int sheet);   // a sheet's own (the font sheet's: its spares only)
/* The pause's Controls page names play's buttons in a menu (compositor.cpp ControlsIcons): the game's face icon (0-3:
   A, B, X, Y) that shows now the pad button play binds control (C_*) to, -1 when none does (pad_button: that button,
   -1 unbound), -2 when the icons need no change (the keyboard's and an unknown device's follow the bindings) */
int albw_glyph_play_face(int control, int *pad_button);
/* a pad button's (or trigger's: PAD_TRIGGER_*) short name on the device in use: "LT", "RS", "View" ... */
const char *albw_pad_label(int button);
/* pica_vk: each draw into the bottom screen's target (1 if it is a full-screen backdrop quad of the title menus);
   returns 1 to leave it out. albw_bottom_frame at each display transfer. */
int  albw_skip_bottom_draw(int quad_backdrop);
void albw_bottom_frame(void);
/* The pad's triggers (input_bridge.cpp): 0 = LT, Morph Ball (taps the minimap); 1 = RT, the next beam (taps its slot);
   2 = the beam before (the mouse wheel up); with R held, 1 and 2 switch between Missile and Super Missile (taps those
   slots). Only while the HUD shows. input.c then holds the tap albw_injected_touch gives (1 while it lasts; a missile
   tap ends when R, in the buttons the game gets, comes up). */
void albw_trigger(int which);
/* aLinkBetweenScreens: the course's touch-screen controls on buttons (screen.cpp): the game's Select taps the stocked item's
   ring, the D-pad's Left and Right tap the camera's turn arrows, while the touch screen shows the course's HUD and no
   menu. *buttons loses the Select it took (the game pauses on Select too); 1 while a tap lasts, at *x, *y. */
int  albw_injected_touch(uint32_t *buttons, int *x, int *y);
int  albw_pointer_stick(void);   /* the right stick moves the touch screen's pointer (1), both sticks do (2), neither (0) */
/* The menus' touch buttons on the D-pad (compositor.cpp: the file select's Copy and Delete, the pause menu's toolbar
   and map pins): input.c's buttons and circle pad, which it may keep from the game, the D-pad as the menus mean it
   (its bits or the circle pad's digital directions), *take |= 1 to keep that D-pad from the game (|= 2: the analog
   stick too), and its tap at x, y (1 while it holds) */
int  albw_footer_input(uint32_t *buttons, uint32_t dpad, int *take, int *cx, int *cy, int *x, int *y);
void albw_trigger_hold(int which, int down);   /* video.c: ZL (0) or ZR (1) pressed or let go (the map pins' drag) */
/* Touch navigation (src/albw/touch_nav.cpp): a highlight over the touch screen's buttons, moved with the pad or keys */
int  albw_touch_active(void);
void albw_touch_toggle(void);             /* T (keyboard) */
void albw_touch_step(int dx, int dy);
void albw_touch_finger(int down);         /* press (hold to drag) and lift */
void albw_touch_close(void);
void albw_touch_frame(float stick_x, float stick_y, int any_held);   /* each frame: stick (-1..1, y up), anything held */
int  albw_input_blocked(void);            /* the game gets no pad input (touch navigation, until its closing button is up) */
int  albw_station_map(void);              /* a Teleport Station's area map shows, where the D-pad chooses the station */

/* ---- cheats (cheats.cpp; the emulator-based build's ApplyAlbwRefills) ---- */
void albw_cheats_frame(double now);   /* each VBlank: the extras' patches follow the settings, refills, setter calls queued */
float albw_game_item(uint32_t key, const char *name);   /* cheats.cpp: Samus's item by key global (the North American game's
                                                      address) and name; -1: cannot tell */
int albw_metroid_radar(float rgba[4][4]);   /* cheats.cpp: the Metroid radar sprites' colors (base, color, highlight, flare); 0: not found yet */
int albw_samus_beam(int *morph);   /* cheats.cpp: her beam (0 usual, 1 Ice, 2 Grapple; -2 another gun in use, -1 cannot tell) and Morph Ball (1/0/-1) */
struct CPU;
int albw_game_hook(struct CPU *c);

/* ---- texture packs (textures.cpp; Azahar's custom textures, as the emulator-based build loads them) ---- */
int  albw_fps60_option(void);                    /* AlonBorodAHub's 60 FPS patch made a game mod (launcher.cpp): offered */
int  albw_fps60_installed(void);                 /* its mod folder is there */
int  albw_fps60_state(char *note, int size);     /* 0 none, 1 under way, 2 installed, 3 failed */
void albw_fps60_install(void);
/* Link's tunics in the player's colors (tunic_colors.cpp): which tunic's cloth a texture has (at its new bytes; 0 none), the
   color it is to have as a number that changes with it (0 the game's own), and its pixels colored, src to dst */
int  albw_tunic_texture(const uint8_t *level0, uint32_t w, uint32_t h, int fmt);
unsigned albw_tunic_version(int tunic);
void albw_tunic_drawn(int tunic, uint32_t h);   /* a draw with it (its texture's height): which tunic Link wears */
void albw_tunic_tint(int tunic, uint32_t va, uint32_t w, uint32_t h, int fmt, const uint8_t *src, uint8_t *dst, uint32_t pw, uint32_t ph);
int  albw_textures_add_pack(const char *dir);   /* the enabled packs, highest priority first, before the game starts */
void albw_textures_start(void);
int  albw_textures_active(void);
/* pica_vk: new bytes of a texture (level 0, w x h, PICA format; content = its hash of all levels): the pack's hash when
   a pack replaces it (its PNG then loads on a worker), else 0. *pending: not known yet (a worker works out the legacy
   hash); ask again later with the same content. */
uint64_t albw_texture_find(const uint8_t *level0, uint32_t w, uint32_t h, int fmt, uint64_t content, int *pending);
/* "Dump game textures" (#64, settings.ini [native] dump_textures; the game's start reads it): the renderers offer a
   texture to albw_texture_dump (as albw_texture_find) when its bytes are new or its dump_gen is not g_albw_dump_gen, which
   is 0 while not dumping and changes each time dumping starts. Each is written once, on a worker. */
extern volatile unsigned g_albw_dump_gen;
void albw_textures_set_dump(int on);
/* "Preload textures" (settings.ini [native] preload_textures): every pack texture loaded ahead and kept (textures.cpp) */
void albw_textures_set_preload(int on);
void albw_texture_dump(const uint8_t *level0, uint32_t w, uint32_t h, int fmt, uint64_t content);
unsigned albw_textures_dumped(void);   /* this session's, including those already in the folder */
/* pica_vk: what prepares a replacement's upload on the workers (make: pixels -> its own handle, any thread; drop: a
   handle never taken). Not with PWR_TEXPACK_SYNC=1. */
void albw_textures_set_stager(void *(*make)(const uint8_t *rgba, uint32_t w, uint32_t h), void (*drop)(void *staged));
/* The replacement's RGBA rows (in pica_vk's order): 2 with its prepared upload in *staged (the caller's now), 1 with
   the pixels only (the caller uploads them; always when !want_staged), 0 while loading or being prepared, -1 when it
   cannot be read */
int  albw_texture_take(uint64_t key, int want_staged, void **staged, const uint8_t **rgba, uint32_t *w, uint32_t *h);
void albw_texture_done(uint64_t key);          /* uploaded: the pixels may go */
/* A copy of the replacement's RGBA rows (pica_vk's order: bottom-up), malloc'd for the caller: 1, 0 while loading, -1
   when it cannot be read (gui_assets.cpp: the game's atlases) */
int  albw_texture_copy(uint64_t key, uint8_t **rgba, uint32_t *w, uint32_t *h);

/* ---- the game's interface pictures (gui_assets.cpp): its sprite sheets and fonts, drawn as the compositor's quads
   with source 3. All main thread; they start loading on the first call. ---- */
enum { ALBW_ATLAS_HUD_OPAQUE, ALBW_ATLAS_HUD, ALBW_ATLAS_FONT, ALBW_ATLAS_WHITE, ALBW_ATLAS_MAINMENU, ALBW_ATLAS_COUNT };
/* An atlas (RGBA8, rows top-down) and its version: 0 until it is read, a new one when a pack's replacement arrives.
   The pixels stay valid until the version changes. */
unsigned albw_gui_atlas(int atlas, const uint8_t **rgba, uint32_t *w, uint32_t *h);
/* The game's own alpha of an atlas (w x h of the game's, rows top-down), a texture pack's or not; 0 until it is read */
int albw_gui_atlas_game_alpha(int atlas, const uint8_t **alpha, uint32_t *w, uint32_t *h);
enum {
    ALBW_SPRITE_POWER, ALBW_SPRITE_ICE, ALBW_SPRITE_GRAPPLE, ALBW_SPRITE_WAVE, ALBW_SPRITE_SPAZER, ALBW_SPRITE_PLASMA,   /* beams */
    ALBW_SPRITE_DNA_COUNT, ALBW_SPRITE_METROID_BASE, ALBW_SPRITE_METROID_COLOR, ALBW_SPRITE_METROID_HIGHLIGHT,
    ALBW_SPRITE_FLARE, ALBW_SPRITE_ERASE, ALBW_SPRITE_UP_WINDOW, ALBW_SPRITE_COUNT
};
/* A sprite's atlas and rectangle in it (u0, v0, u1, v1): 1, or 0 while that atlas is not there */
int albw_gui_sprite(int sprite, int *atlas, float uv[4]);
enum { ALBW_FONT_HEFTY, ALBW_FONT_BIG, ALBW_FONT_MEDIUM, ALBW_FONT_SMALL, ALBW_FONT_COUNT };   /* digital_hefty, _big, ... */
/* A glyph of a font, in ALBW_ATLAS_FONT: its rectangle (uv), size, left bearing, height of its top above the baseline
   and advance, in the font's pixels */
typedef struct { float uv[4]; float w, h, left, top, advance; } AlbwGlyph;
int albw_gui_font(int font, float *size, float *ascent);   /* 1 when the font can be drawn; ascent: baseline below the top */
int albw_gui_glyph(int font, unsigned code, AlbwGlyph *glyph);
/* By the game's own names' hashes (the packages' CRC-32 of a path): a font file's (ALBW_FONT_*), a texture's
   (ALBW_ATLAS_*); -1 for one not loaded here */
int albw_gui_font_by_file(uint32_t hash);
int albw_gui_atlas_by_path(uint32_t hash);
/* A sprite a label's text embeds, @[NAME]: its atlas, rectangle and size in its atlas' pixels; 0 if unknown */
int albw_gui_embedded(const char *name, size_t length, int *atlas, float uv[4], float *w, float *h);

/* ---- the title menus' touch screen as the game holds it (gui_tree.cpp) ---- */
/* One sprite or glyph of it, in touch-screen pixels, in the order the game draws them */
typedef struct {
    float x, y, w, h;
    float uv[4];        /* in atlas (flips applied) */
    float color[4];     /* the game's (may pass 1) */
    float clip[4];      /* drawn only inside x0, y0, x1, y1 (the pause map's view) */
    int atlas;          /* ALBW_ATLAS_* */
    int additive;       /* blended additively (the game's Additive), else by alpha */
    int glyph;          /* part of a label's text */
    uint32_t name;      /* the object's name hash (CRC-32 of its name: ButtonSelectCopyBase ...) */
    uint32_t sprite;    /* a sprite's sheet item's name hash (Button_Selected ...) */
    int anchor;         /* where it goes on a touch screen drawn wider than 4:3 (ALBW_ANCHOR_*) */
    uint32_t group;     /* the named container it lies in where one matters (ControlsComposition: the pause's Controls page) */
    int turn;           /* a sprite the game turns: quarter turns (1 a quarter clockwise on the screen, 3 counterclockwise);
                           x, y, w, h are then the turned picture's rectangle (AlbwQuad.turn) */
} AlbwGuiItem;
/* AlbwGuiItem.anchor: kept to the middle (as the 3DS draws it), to the left or right edge (a piece, or its group, against
   that edge of the screen, or lying in one that is), stretched between its ends (a piece wider than 60% of the screen
   in no narrower group, with an end against an edge: backgrounds, bars, a bar's halves; each end keeps its shape where it goes,
   albw_anchor_end), or the map's (the middle, its view opened to the width) */
enum { ALBW_ANCHOR_MIDDLE, ALBW_ANCHOR_LEFT, ALBW_ANCHOR_RIGHT, ALBW_ANCHOR_STRETCH, ALBW_ANCHOR_MAP };
/* where an end of a piece at x (touch-screen pixels) goes: against the left or right edge, or with the middle */
static inline int albw_anchor_end(float x) { return x <= 2.f ? ALBW_ANCHOR_LEFT : x >= 318.f ? ALBW_ANCHOR_RIGHT : ALBW_ANCHOR_MIDDLE; }
/* This frame's (main thread): the count, 0 when the game holds no interface tree here (the title menus' root, or in
   play the in-game root with the HUD and the pause menu). Valid until the next call. */
int albw_gui_tree(const AlbwGuiItem **items);
/* The Aeion abilities' page the game shows on the touch screen when Samus gains an Aeion ability (AbilitiesCore): 1
   while it shows. Main thread. */
int albw_gui_abilities(void);
/* The top screen's message box (USMComposition: an item's name, "Use the Teleport Station?", a Recharge Station's
   message): 1 while it shows. Main thread. */
int albw_gui_dialog(void);
/* The HUD's opacity as the game holds it (0 to 1), -1 when it has none: in play's buttons from its first fade in after a
   load, before the bottom screen reads as the HUD (compositor.cpp). Main thread. */
float albw_gui_hud_alpha(void);
/* Objects of the in-game interface by their name hashes, shown or not, on either screen: each as albw_gui_tree's pieces
   (a sprite with its picture; anything else its rectangle and color, atlas -1), w 0 for one not found. The count found.
   Main thread. */
int albw_gui_named(const uint32_t *names, int count, AlbwGuiItem *items);
/* A paged label of the in-game interface by its name hash: 2 when its page is typed out and another follows on A, 1
   typed out and the last, 0 while it types, -1 for none. Main thread. */
int albw_gui_label_waits(uint32_t name);
/* The pause map's world map (SR388's areas; the Teleport Station's too): its opacity in albw_gui_tree's last call, 0 when
   it is not shown */
float albw_gui_world_map(void);
/* The pause map's view (MinimapHang) in albw_gui_tree's last call: x0, y0, x1, y1 in touch-screen pixels and 1, else 0 */
int albw_gui_map_view(float view[4]);
/* The pause map's view widened by so many touch-screen pixels at each side of the screen it reaches, from the next
   albw_gui_tree call on (the pause screen fitted to a wider window: the map fills it). Main thread. */
void albw_gui_map_margin(float margin);
/* In play: the HUD's minimap (the touch screen's map view and what it holds, not clipped to it), its view's rectangle
   in view (x, y, w, h, touch-screen pixels); 0 where there is none. Its dark fill round the rooms in colors times shade
   (its background's). Main thread; valid until the next call. */
int albw_gui_minimap(const AlbwGuiItem **items, float view[4], float shade);
/* The mouse at wx, wy (a window of ww x wh) on the pause screen fitted to the window: the touch-screen point under it in
   tx, ty and 1; 0 where the panel is drawn as the game draws it (mapped to its rectangle then). Main thread. */
int albw_panel_touch(float wx, float wy, float ww, float wh, int *tx, int *ty);
/* layered_fs.cpp: a RomFS file by its path (with the game mods' files), malloc'd for the caller; NULL if not there */
uint8_t *albw_romfs_file(const char *path, size_t *size);
void albw_textures_stats(unsigned *textures, unsigned *loaded, unsigned *failed);    /* dispatch.cpp, at the frame limiter's trap: runs the queued calls; 0 when it was ours */

/* kernel.c: the calling thread below the game's, for work no frame waits for (texture decodes, scans, cache saves) */
void k_background_thread(void);

#ifdef __cplusplus
}
#endif
