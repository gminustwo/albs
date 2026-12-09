/* Frame interpolation (frame_interp.c): pictures between the game's 30 frames a second, for 60, 90, 120 and 144 FPS */
#ifndef ALBW_FRAME_INTERP_H
#define ALBW_FRAME_INTERP_H
#include <stdint.h>
#include "state.h"

#define FI_SHADOW  0x00600000u   /* added to a VRAM address in a run again: the shadow copies of the render targets */
#define FI_OUT_VA  0x1FC00000u   /* the picture made (the left eye's transfer's output), after the shadow VRAM */
#define FI_OUT_PA  0x18C00000u
#define FI_VTX_PA  0x18C60000u   /* after the picture: the recorded frames' vertex and index buffers copied, 512 KB each of three
                                    (then pica.c's two for the touch screen's, 128 KB each) */
#define FI_VTX_AREA 0x00080000u

typedef struct { uint32_t w[8]; uint32_t off, size; } FiCmd;

void fi_set_enabled(int enabled);
int  fi_enabled(void);
extern int g_fi_replaying;
extern volatile unsigned g_fi_pictures;
/* gsp.c: the game's GX commands (before each runs; list: a command list's bytes) and its transfers (after) */
void fi_note_cmd(const uint32_t w[8], const uint8_t *list);
void fi_note_transfer(uint32_t out_dim);
/* pica.c: around each draw; buffer address registers and GX addresses while running a frame again */
void fi_draw_pre(int indexed);
int  pica_buffers_copy(int indexed, uint32_t at_pa, uint32_t room, uint32_t *used, uint32_t loff[12], uint32_t *ioff);
void fi_draw_post(void);
uint32_t fi_remap_reg(uint32_t id, uint32_t value);
int fi_frame_menu(void);   /* the frame run again had the touch screen's menu drawn into it */
int fi_frame_hud(void);    /* the frame run again had the touch screen's course HUD drawn into it (pica.c hud_replay) */
uint32_t fi_remap_va(uint32_t va);    /* a GX command's output */
uint32_t fi_remap_src(uint32_t va);   /* a GX command's input (moved when the frame makes it) */
/* gsp.c gsp_fi_replay: the frame to run again (1, with its lock held until fi_replay_end) */
int  fi_replay_begin(double t, const uint8_t **arena, const FiCmd **cmds, int *ncmd, const SBuf **start);
void fi_replay_end(void);
/* main.c: the picture's moment now (0..1 between the last two frames; -1 none); video.c: a picture made lately */
double fi_moment(void);
int  fi_has_picture(void);
/* gsp.c: run the last frame again at moment t into FI_OUT_VA (on the GX worker); main.c asks and waits (ms) */
int  gsp_fi_request(double t, int wait_ms, int more_ms);   /* 1 made, -1 begun but late, -2/0 not begun (behind the picture before / the game's commands) */
void fi_stats(unsigned requests, unsigned missed, unsigned missed_begun, unsigned missed_behind);   /* main.c's stats line */

#endif
