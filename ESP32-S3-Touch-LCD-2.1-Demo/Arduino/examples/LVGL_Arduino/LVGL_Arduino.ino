/*
 * SD-card GIF/JPEG player with an expressive-eyes fallback.
 * ESP32-S3-Touch-LCD-2.1 (480x480)
 */

// ── Hardware drivers (unchanged from original project) ──────────────
#include "BAT_Driver.h"
#include "Gyro_QMI8658.h"
#include "LVGL_Driver.h" // provides LCD_Init(), Lvgl_Init(), Lvgl_Loop()
#include "RTC_PCF85063.h"
#include "SD_Card.h"
#include "Slideshow.h"
#include "Wireless.h"
#include <esp_system.h>

// ============================================================================
//  Face geometry - display is 480x480
// ============================================================================
#define EYE_W_OPEN 160
#define EYE_H_OPEN 160
#define EYE_H_CLOSED 10
#define PUPIL_SIZE_OPEN 44

#define EYE_L_OFS -100
#define EYE_R_OFS 100

struct EyeState {
  lv_obj_t *eye;
  lv_obj_t *pupil;
  lv_coord_t xofs;
  lv_coord_t yofs;
  lv_coord_t pupil_xofs;
  lv_coord_t pupil_yofs;
};

struct BrowState {
  lv_obj_t *bar;
  lv_coord_t xofs;
  lv_coord_t yofs;
};

struct FacePose {
  lv_coord_t left_w;
  lv_coord_t left_h;
  lv_coord_t left_x;
  lv_coord_t left_y;
  lv_coord_t right_w;
  lv_coord_t right_h;
  lv_coord_t right_x;
  lv_coord_t right_y;
  lv_coord_t pupil_x;
  lv_coord_t pupil_y;
  lv_coord_t pupil_size;
  lv_coord_t brow_y;
  lv_coord_t brow_w;
  lv_coord_t brow_h;
  const char *mouth;
  const char *caption;
};

enum FaceExpression {
  FACE_IDLE,
  FACE_HAPPY,
  FACE_CURIOUS,
  FACE_SURPRISED,
  FACE_SLEEPY,
  FACE_SQUINT,
  FACE_SHY,
  FACE_FOCUS,
  FACE_COUNT
};

static EyeState left_eye_state, right_eye_state;
static BrowState left_brow_state, right_brow_state;
static lv_obj_t *mouth_label;
static lv_obj_t *caption_label;
static FaceExpression current_expression = FACE_IDLE;

static void align_eye(EyeState *state) {
  lv_obj_align(state->eye, LV_ALIGN_CENTER, state->xofs, state->yofs);
}

static void align_pupil(EyeState *state) {
  lv_obj_align(state->pupil, LV_ALIGN_CENTER, state->pupil_xofs,
               state->pupil_yofs);
}

static void align_brow(BrowState *state) {
  lv_obj_align(state->bar, LV_ALIGN_CENTER, state->xofs, state->yofs);
}

static void start_anim(void *var, lv_anim_exec_xcb_t exec_cb, int32_t from,
                       int32_t to, uint32_t time_ms) {
  lv_anim_del(var, exec_cb);

  lv_anim_t a;
  lv_anim_init(&a);
  lv_anim_set_var(&a, var);
  lv_anim_set_exec_cb(&a, exec_cb);
  lv_anim_set_values(&a, from, to);
  lv_anim_set_time(&a, time_ms);
  lv_anim_set_path_cb(&a, lv_anim_path_ease_in_out);
  lv_anim_start(&a);
}

static void eye_width_anim_cb(void *var, int32_t v) {
  EyeState *state = (EyeState *)var;
  lv_obj_set_width(state->eye, (lv_coord_t)v);
  align_eye(state);
}

static void eye_height_anim_cb(void *var, int32_t v) {
  EyeState *state = (EyeState *)var;
  lv_obj_set_height(state->eye, (lv_coord_t)v);
  align_eye(state);
}

static void eye_x_anim_cb(void *var, int32_t v) {
  EyeState *state = (EyeState *)var;
  state->xofs = (lv_coord_t)v;
  align_eye(state);
}

static void eye_y_anim_cb(void *var, int32_t v) {
  EyeState *state = (EyeState *)var;
  state->yofs = (lv_coord_t)v;
  align_eye(state);
}

static void pupil_x_anim_cb(void *var, int32_t v) {
  EyeState *state = (EyeState *)var;
  state->pupil_xofs = (lv_coord_t)v;
  align_pupil(state);
}

static void pupil_y_anim_cb(void *var, int32_t v) {
  EyeState *state = (EyeState *)var;
  state->pupil_yofs = (lv_coord_t)v;
  align_pupil(state);
}

static void pupil_size_anim_cb(void *var, int32_t v) {
  EyeState *state = (EyeState *)var;
  lv_obj_set_size(state->pupil, (lv_coord_t)v, (lv_coord_t)v);
  align_pupil(state);
}

static void brow_y_anim_cb(void *var, int32_t v) {
  BrowState *state = (BrowState *)var;
  state->yofs = (lv_coord_t)v;
  align_brow(state);
}

static void brow_width_anim_cb(void *var, int32_t v) {
  BrowState *state = (BrowState *)var;
  lv_obj_set_width(state->bar, (lv_coord_t)v);
  align_brow(state);
}

static void brow_height_anim_cb(void *var, int32_t v) {
  BrowState *state = (BrowState *)var;
  lv_obj_set_height(state->bar, (lv_coord_t)v);
  align_brow(state);
}

static void blink_eye(EyeState *state, uint32_t close_ms, uint32_t open_ms) {
  lv_anim_del(state, eye_height_anim_cb);

  lv_anim_t a;
  lv_anim_init(&a);
  lv_anim_set_var(&a, state);
  lv_anim_set_exec_cb(&a, eye_height_anim_cb);
  lv_anim_set_values(&a, lv_obj_get_height(state->eye), EYE_H_CLOSED);
  lv_anim_set_time(&a, close_ms);
  lv_anim_set_playback_time(&a, open_ms);
  lv_anim_set_playback_delay(&a, 30);
  lv_anim_set_path_cb(&a, lv_anim_path_ease_in_out);
  lv_anim_start(&a);
}

static const FacePose face_poses[FACE_COUNT] = {
    // left_w, left_h, left_x, left_y, right_w, right_h, right_x, right_y,
    // pupil_x, pupil_y, pupil_size, brow_y, brow_w, brow_h, mouth, caption
    {160, 160, EYE_L_OFS, 0, 160, 160, EYE_R_OFS, 0, 0, 0, 44, -120, 116, 12,
     "u", "idle"},
    {170, 70, EYE_L_OFS, 18, 170, 70, EYE_R_OFS, 18, 0, 12, 32, -100, 130, 10,
     "^", "happy"},
    {150, 150, EYE_L_OFS - 8, -8, 150, 110, EYE_R_OFS + 8, 10, 22, -10, 38,
     -126, 112, 12, "?", "curious"},
    {178, 190, EYE_L_OFS, -8, 178, 190, EYE_R_OFS, -8, 0, 0, 58, -140, 132,
     14, "o", "surprised"},
    {165, 45, EYE_L_OFS, 16, 165, 45, EYE_R_OFS, 16, 0, 8, 28, -95, 126, 8,
     "-", "sleepy"},
    {170, 52, EYE_L_OFS, 0, 170, 52, EYE_R_OFS, 0, -6, 4, 30, -104, 132, 14,
     "~", "squint"},
    {150, 132, EYE_L_OFS + 6, 10, 150, 132, EYE_R_OFS - 6, 10, -16, 12, 34,
     -112, 104, 10, ".", "shy"},
    {138, 150, EYE_L_OFS + 12, -4, 138, 150, EYE_R_OFS - 12, -4, 0, -10, 34,
     -128, 120, 16, "_", "focus"},
};

static void apply_pose(const FacePose &pose, uint32_t time_ms) {
  start_anim(&left_eye_state, eye_width_anim_cb,
             lv_obj_get_width(left_eye_state.eye), pose.left_w, time_ms);
  start_anim(&left_eye_state, eye_height_anim_cb,
             lv_obj_get_height(left_eye_state.eye), pose.left_h, time_ms);
  start_anim(&left_eye_state, eye_x_anim_cb, left_eye_state.xofs, pose.left_x,
             time_ms);
  start_anim(&left_eye_state, eye_y_anim_cb, left_eye_state.yofs, pose.left_y,
             time_ms);

  start_anim(&right_eye_state, eye_width_anim_cb,
             lv_obj_get_width(right_eye_state.eye), pose.right_w, time_ms);
  start_anim(&right_eye_state, eye_height_anim_cb,
             lv_obj_get_height(right_eye_state.eye), pose.right_h, time_ms);
  start_anim(&right_eye_state, eye_x_anim_cb, right_eye_state.xofs,
             pose.right_x, time_ms);
  start_anim(&right_eye_state, eye_y_anim_cb, right_eye_state.yofs,
             pose.right_y, time_ms);

  start_anim(&left_eye_state, pupil_x_anim_cb, left_eye_state.pupil_xofs,
             pose.pupil_x, time_ms);
  start_anim(&left_eye_state, pupil_y_anim_cb, left_eye_state.pupil_yofs,
             pose.pupil_y, time_ms);
  start_anim(&left_eye_state, pupil_size_anim_cb,
             lv_obj_get_width(left_eye_state.pupil), pose.pupil_size, time_ms);

  start_anim(&right_eye_state, pupil_x_anim_cb, right_eye_state.pupil_xofs,
             pose.pupil_x, time_ms);
  start_anim(&right_eye_state, pupil_y_anim_cb, right_eye_state.pupil_yofs,
             pose.pupil_y, time_ms);
  start_anim(&right_eye_state, pupil_size_anim_cb,
             lv_obj_get_width(right_eye_state.pupil), pose.pupil_size,
             time_ms);

  start_anim(&left_brow_state, brow_y_anim_cb, left_brow_state.yofs,
             pose.brow_y, time_ms);
  start_anim(&right_brow_state, brow_y_anim_cb, right_brow_state.yofs,
             pose.brow_y, time_ms);
  start_anim(&left_brow_state, brow_width_anim_cb,
             lv_obj_get_width(left_brow_state.bar), pose.brow_w, time_ms);
  start_anim(&right_brow_state, brow_width_anim_cb,
             lv_obj_get_width(right_brow_state.bar), pose.brow_w, time_ms);
  start_anim(&left_brow_state, brow_height_anim_cb,
             lv_obj_get_height(left_brow_state.bar), pose.brow_h, time_ms);
  start_anim(&right_brow_state, brow_height_anim_cb,
             lv_obj_get_height(right_brow_state.bar), pose.brow_h, time_ms);

  lv_label_set_text(mouth_label, pose.mouth);
  lv_label_set_text(caption_label, pose.caption);
}

static void blink_action(void) {
  blink_eye(&left_eye_state, 90, 120);
  blink_eye(&right_eye_state, 90, 120);
}

static void wink_action(void) {
  if (random(0, 2) == 0) {
    blink_eye(&left_eye_state, 120, 170);
  } else {
    blink_eye(&right_eye_state, 120, 170);
  }
}

static void blink_timer_cb(lv_timer_t *timer) {
  blink_action();
  lv_timer_set_period(timer, (uint32_t)random(1700, 4600));
}

static void expression_timer_cb(lv_timer_t *timer) {
  FaceExpression next_expression;

  do {
    next_expression = (FaceExpression)random(0, FACE_COUNT);
  } while (next_expression == current_expression);

  current_expression = next_expression;
  apply_pose(face_poses[current_expression], 360);

  if (current_expression == FACE_HAPPY || current_expression == FACE_SHY) {
    wink_action();
  }

  lv_timer_set_period(timer, (uint32_t)random(1800, 3600));
}

static lv_obj_t *make_pupil(lv_obj_t *eye) {
  lv_obj_t *pupil = lv_obj_create(eye);
  lv_obj_set_size(pupil, PUPIL_SIZE_OPEN, PUPIL_SIZE_OPEN);
  lv_obj_align(pupil, LV_ALIGN_CENTER, 0, 0);
  lv_obj_set_style_radius(pupil, LV_RADIUS_CIRCLE, 0);
  lv_obj_set_style_bg_color(pupil, lv_color_make(22, 24, 38), 0);
  lv_obj_set_style_bg_opa(pupil, LV_OPA_COVER, 0);
  lv_obj_set_style_border_width(pupil, 0, 0);
  lv_obj_set_style_shadow_color(pupil, lv_color_make(100, 190, 255), 0);
  lv_obj_set_style_shadow_width(pupil, 12, 0);
  lv_obj_set_style_shadow_opa(pupil, LV_OPA_50, 0);
  lv_obj_clear_flag(pupil, LV_OBJ_FLAG_SCROLLABLE);
  return pupil;
}

static lv_obj_t *make_eye(EyeState *state, lv_coord_t xofs) {
  lv_obj_t *eye = lv_obj_create(lv_scr_act());
  lv_obj_set_size(eye, EYE_W_OPEN, EYE_H_OPEN);
  lv_obj_align(eye, LV_ALIGN_CENTER, xofs, 0);
  lv_obj_set_style_radius(eye, LV_RADIUS_CIRCLE, 0);
  lv_obj_set_style_bg_color(eye, lv_color_white(), 0);
  lv_obj_set_style_bg_opa(eye, LV_OPA_COVER, 0);
  lv_obj_set_style_border_width(eye, 0, 0);
  lv_obj_set_style_shadow_color(eye, lv_color_make(0, 0, 100), 0);
  lv_obj_set_style_shadow_width(eye, 20, 0);
  lv_obj_set_style_shadow_opa(eye, LV_OPA_50, 0);
  lv_obj_set_style_pad_all(eye, 0, 0);
  lv_obj_clear_flag(eye, LV_OBJ_FLAG_SCROLLABLE);

  state->eye = eye;
  state->pupil = make_pupil(eye);
  state->xofs = xofs;
  state->yofs = 0;
  state->pupil_xofs = 0;
  state->pupil_yofs = 0;
  return eye;
}

static lv_obj_t *make_brow(BrowState *state, lv_coord_t xofs) {
  lv_obj_t *bar = lv_obj_create(lv_scr_act());
  lv_obj_set_size(bar, 116, 12);
  lv_obj_align(bar, LV_ALIGN_CENTER, xofs, -120);
  lv_obj_set_style_radius(bar, LV_RADIUS_CIRCLE, 0);
  lv_obj_set_style_bg_color(bar, lv_color_make(95, 210, 255), 0);
  lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, 0);
  lv_obj_set_style_border_width(bar, 0, 0);
  lv_obj_set_style_shadow_color(bar, lv_color_make(95, 210, 255), 0);
  lv_obj_set_style_shadow_width(bar, 14, 0);
  lv_obj_set_style_shadow_opa(bar, LV_OPA_40, 0);
  lv_obj_clear_flag(bar, LV_OBJ_FLAG_SCROLLABLE);

  state->bar = bar;
  state->xofs = xofs;
  state->yofs = -120;
  return bar;
}

static void setup_eyes(void) {
  randomSeed((uint32_t)esp_random());

  lv_obj_set_style_bg_color(lv_scr_act(), lv_color_make(16, 18, 30), 0);
  lv_obj_set_style_bg_opa(lv_scr_act(), LV_OPA_COVER, 0);

  make_brow(&left_brow_state, EYE_L_OFS);
  make_brow(&right_brow_state, EYE_R_OFS);
  make_eye(&left_eye_state, EYE_L_OFS);
  make_eye(&right_eye_state, EYE_R_OFS);

  mouth_label = lv_label_create(lv_scr_act());
  lv_label_set_text(mouth_label, "u");
  lv_obj_set_style_text_color(mouth_label, lv_color_make(120, 220, 255), 0);
#if LV_FONT_MONTSERRAT_28
  lv_obj_set_style_text_font(mouth_label, &lv_font_montserrat_28, 0);
#else
  lv_obj_set_style_text_font(mouth_label, LV_FONT_DEFAULT, 0);
#endif
  lv_obj_align(mouth_label, LV_ALIGN_CENTER, 0, 124);

  caption_label = lv_label_create(lv_scr_act());
  lv_label_set_text(caption_label, "idle");
  lv_obj_set_style_text_color(caption_label, lv_color_make(180, 190, 255), 0);
#if LV_FONT_MONTSERRAT_14
  lv_obj_set_style_text_font(caption_label, &lv_font_montserrat_14, 0);
#else
  lv_obj_set_style_text_font(caption_label, LV_FONT_DEFAULT, 0);
#endif
  lv_obj_align(caption_label, LV_ALIGN_BOTTOM_MID, 0, -28);

  apply_pose(face_poses[FACE_IDLE], 1);
  lv_timer_create(blink_timer_cb, 1800, NULL);
  lv_timer_create(expression_timer_cb, 900, NULL);
}

// ════════════════════════════════════════════════════════════════════
//  Original driver boilerplate (unchanged)
// ════════════════════════════════════════════════════════════════════
void Driver_Loop(void *parameter) {
  while (1) {
    QMI8658_Loop();
    RTC_Loop();
    BAT_Get_Volts();
    vTaskDelay(pdMS_TO_TICKS(100));
  }
}

void Driver_Init() {
  Flash_test();
  BAT_Init();
  I2C_Init();
  TCA9554PWR_Init(0x00);
  Set_EXIO(EXIO_PIN8, Low);
  PCF85063_Init();
  QMI8658_Init();
  xTaskCreatePinnedToCore(Driver_Loop, "Other Driver task", 4096, NULL, 3, NULL,
                          0);
}

void setup() {
  Wireless_Test2();
  Driver_Init();
  LCD_Init(); // ← hardware display init (ST7701 via LVGL_Driver.h)
  SD_Init();
  Lvgl_Init(); // ← registers LVGL display & touch drivers

  if (!Slideshow_Init()) {
    setup_eyes(); // Keep the original face when the card has no usable media.
  }
}

void loop() {
  Lvgl_Loop(); // ← drives the LVGL task handler
  vTaskDelay(pdMS_TO_TICKS(5));
}
