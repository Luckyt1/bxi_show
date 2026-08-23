/*
 * Wi-Fi machine information display with the original expressive-eyes code.
 * ESP32-S3-Touch-LCD-2.1 (480x480)
 */

// ── Hardware drivers (unchanged from original project) ──────────────
#include "BAT_Driver.h"
#include "Face_Types.h"
#include "Gyro_QMI8658.h"
#include "LVGL_Driver.h" // provides LCD_Init(), Lvgl_Init(), Lvgl_Loop()
#include "RTC_PCF85063.h"
#include "SD_Card.h"
#include "Slideshow.h"
#include "Wireless.h"
#include <Preferences.h>
#include <Update.h>
#include <WebServer.h>
#include <esp_system.h>
#include <WiFiUdp.h>

static const uint16_t DISPLAY_UDP_PORT = 4210;
static const size_t DISPLAY_MESSAGE_MAX_BYTES = 1024;
static const uint32_t WIFI_RECONNECT_INTERVAL_MS = 5000;
static const int16_t WIFI_SCAN_MAX_RESULTS = 20;
static const size_t PHOTO_UPLOAD_MAX_BYTES = 4 * 1024 * 1024;
static const char PHOTO_UPLOAD_TEMP_PATH[] = "/images/.upload.tmp";
static const char PHOTO_UPLOAD_USER[] = "admin";

static WiFiUDP display_udp;
static WebServer photo_upload_server(80);
static File photo_upload_file;
static lv_obj_t *network_status_label;
static lv_obj_t *display_message_label;
static lv_obj_t *wifi_password_textarea;
static lv_obj_t *wifi_network_list;
static lv_obj_t *wifi_scan_status_label;
static lv_obj_t *photo_status_label;
static lv_obj_t *photo_back_button;
static lv_timer_t *photo_click_timer;
static lv_timer_t *eyes_blink_timer;
static bool udp_started = false;
static bool wifi_was_connected = false;
static bool wifi_credentials_pending = false;
static bool wifi_scan_active = false;
static bool photo_upload_server_started = false;
static bool photo_upload_saved = false;
static bool photo_upload_is_gif = false;
static bool photo_fullscreen = false;
static bool firmware_update_ok = false;
static int16_t selected_wifi_index = -1;
static size_t photo_upload_bytes = 0;
static size_t photo_upload_min_gif_bytes = 0;
static uint8_t photo_upload_last_byte = 0;
static uint32_t last_wifi_attempt_ms = 0;
static uint32_t last_udp_attempt_ms = 0;
static String wifi_ssid;
static String wifi_password;
static String selected_wifi_ssid;
static String photo_upload_password;
static String photo_upload_path;
static String photo_upload_error;
static String firmware_update_error;
static String network_status_text = "Wi-Fi: starting";
static String display_message = "Waiting for ROS 2 topic /display...";

enum UiScreen {
  UI_SCREEN_MENU,
  UI_SCREEN_MACHINE_INFO,
  UI_SCREEN_WIFI_SCAN,
  UI_SCREEN_WIFI_PASSWORD,
  UI_SCREEN_PHOTO_ALBUM,
  UI_SCREEN_EYES,
};

static UiScreen current_screen = UI_SCREEN_MENU;
static UiScreen wifi_return_screen = UI_SCREEN_MENU;

enum UiAction {
  UI_ACTION_NONE,
  UI_ACTION_SHOW_MENU,
  UI_ACTION_SHOW_DISPLAY,
  UI_ACTION_SHOW_PHOTOS,
  UI_ACTION_SHOW_EYES,
  UI_ACTION_NEXT_PHOTO,
  UI_ACTION_TOGGLE_PHOTO_FULLSCREEN,
  UI_ACTION_SHOW_SETTINGS,
  UI_ACTION_SELECT_WIFI,
  UI_ACTION_RESCAN_WIFI,
  UI_ACTION_SAVE_WIFI,
  UI_ACTION_CANCEL_SETTINGS,
};

static UiAction pending_ui_action = UI_ACTION_NONE;

static void setup_eyes_screen(void);
static void stop_eyes_animation(void);

static void cancel_photo_click_timer(void) {
  if (photo_click_timer) {
    lv_timer_del(photo_click_timer);
    photo_click_timer = NULL;
  }
}

static void photo_single_click_timer_cb(lv_timer_t *timer) {
  photo_click_timer = NULL;
  pending_ui_action = UI_ACTION_NEXT_PHOTO;
}

static void load_wifi_credentials(void) {
  Preferences preferences;
  preferences.begin("display_wifi", false);
  wifi_ssid = preferences.getString("ssid", "");
  wifi_password = preferences.getString("password", "");
  uint32_t upload_pin = preferences.getUInt("upload_pin", 0);
  if (upload_pin < 100000 || upload_pin > 999999) {
    upload_pin = 100000 + esp_random() % 900000;
    preferences.putUInt("upload_pin", upload_pin);
  }
  photo_upload_password = String(upload_pin);
  preferences.end();
}

static void save_wifi_credentials(void) {
  Preferences preferences;
  preferences.begin("display_wifi", false);
  preferences.putString("ssid", wifi_ssid);
  preferences.putString("password", wifi_password);
  preferences.end();
}

static void menu_event_cb(lv_event_t *event) {
  pending_ui_action = UI_ACTION_SHOW_MENU;
}

static void display_event_cb(lv_event_t *event) {
  pending_ui_action = UI_ACTION_SHOW_DISPLAY;
}

static void photo_album_event_cb(lv_event_t *event) {
  pending_ui_action = UI_ACTION_SHOW_PHOTOS;
}

static void eyes_event_cb(lv_event_t *event) {
  pending_ui_action = UI_ACTION_SHOW_EYES;
}

static void photo_next_event_cb(lv_event_t *event) {
  if (photo_click_timer) {
    cancel_photo_click_timer();
    pending_ui_action = UI_ACTION_TOGGLE_PHOTO_FULLSCREEN;
  } else {
    photo_click_timer = lv_timer_create(photo_single_click_timer_cb, 300, NULL);
    lv_timer_set_repeat_count(photo_click_timer, 1);
  }
}

static void wifi_settings_event_cb(lv_event_t *event) {
  wifi_return_screen = current_screen;
  pending_ui_action = UI_ACTION_SHOW_SETTINGS;
}

static void wifi_back_event_cb(lv_event_t *event) {
  pending_ui_action = UI_ACTION_SHOW_SETTINGS;
}

static void wifi_network_event_cb(lv_event_t *event) {
  selected_wifi_index = (int16_t)(intptr_t)lv_event_get_user_data(event);
  pending_ui_action = UI_ACTION_SELECT_WIFI;
}

static void wifi_rescan_event_cb(lv_event_t *event) {
  pending_ui_action = UI_ACTION_RESCAN_WIFI;
}

static void wifi_save_event_cb(lv_event_t *event) {
  wifi_ssid = selected_wifi_ssid;
  wifi_password = lv_textarea_get_text(wifi_password_textarea);
  pending_ui_action = UI_ACTION_SAVE_WIFI;
}

static void wifi_cancel_event_cb(lv_event_t *event) {
  pending_ui_action = UI_ACTION_CANCEL_SETTINGS;
}

static void wifi_textarea_event_cb(lv_event_t *event) {
  lv_obj_t *keyboard = (lv_obj_t *)lv_event_get_user_data(event);
  lv_keyboard_set_textarea(keyboard, lv_event_get_target(event));
}

static void wifi_keyboard_event_cb(lv_event_t *event) {
  const lv_event_code_t code = lv_event_get_code(event);
  if (code == LV_EVENT_READY) {
    wifi_save_event_cb(event);
  } else if (code == LV_EVENT_CANCEL) {
    pending_ui_action = UI_ACTION_SHOW_SETTINGS;
  }
}

static void set_network_status(const String &text) {
  network_status_text = text;
  if (network_status_label) {
    lv_label_set_text(network_status_label, text.c_str());
  }
}

static void setup_main_menu(void) {
  cancel_photo_click_timer();
  stop_eyes_animation();
  Slideshow_Deinit();
  lv_obj_clean(lv_scr_act());
  current_screen = UI_SCREEN_MENU;
  network_status_label = NULL;
  display_message_label = NULL;
  photo_status_label = NULL;
  photo_back_button = NULL;
  photo_fullscreen = false;
  lv_obj_set_style_bg_color(lv_scr_act(), lv_color_make(16, 18, 30), 0);
  lv_obj_set_style_bg_opa(lv_scr_act(), LV_OPA_COVER, 0);

  lv_obj_t *title = lv_label_create(lv_scr_act());
  lv_label_set_text(title, "Select Function");
  lv_obj_set_style_text_color(title, lv_color_make(95, 210, 255), 0);
#if LV_FONT_MONTSERRAT_28
  lv_obj_set_style_text_font(title, &lv_font_montserrat_28, 0);
#endif
  lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 42);

  lv_obj_t *display_button = lv_btn_create(lv_scr_act());
  lv_obj_set_size(display_button, 280, 68);
  lv_obj_align(display_button, LV_ALIGN_CENTER, 0, -78);
  lv_obj_add_event_cb(display_button, display_event_cb, LV_EVENT_CLICKED, NULL);
  lv_obj_t *display_label = lv_label_create(display_button);
  lv_label_set_text(display_label, LV_SYMBOL_EYE_OPEN "  Machine Info");
  lv_obj_center(display_label);

  lv_obj_t *photo_button = lv_btn_create(lv_scr_act());
  lv_obj_set_size(photo_button, 280, 68);
  lv_obj_align(photo_button, LV_ALIGN_CENTER, 0, 0);
  lv_obj_add_event_cb(photo_button, photo_album_event_cb, LV_EVENT_CLICKED,
                      NULL);
  lv_obj_t *photo_label = lv_label_create(photo_button);
  lv_label_set_text(photo_label, LV_SYMBOL_IMAGE "  Photo Album");
  lv_obj_center(photo_label);

  lv_obj_t *eyes_button = lv_btn_create(lv_scr_act());
  lv_obj_set_size(eyes_button, 280, 68);
  lv_obj_align(eyes_button, LV_ALIGN_CENTER, 0, 78);
  lv_obj_add_event_cb(eyes_button, eyes_event_cb, LV_EVENT_CLICKED, NULL);
  lv_obj_t *eyes_label = lv_label_create(eyes_button);
  lv_label_set_text(eyes_label, LV_SYMBOL_EYE_OPEN "  Blinking Eyes");
  lv_obj_center(eyes_label);
}

static void setup_display_screen(void) {
  cancel_photo_click_timer();
  Slideshow_Deinit();
  lv_obj_clean(lv_scr_act());
  current_screen = UI_SCREEN_MACHINE_INFO;
  lv_obj_set_style_bg_color(lv_scr_act(), lv_color_make(16, 18, 30), 0);
  lv_obj_set_style_bg_opa(lv_scr_act(), LV_OPA_COVER, 0);

  lv_obj_t *title = lv_label_create(lv_scr_act());
  lv_label_set_text(title, "Machine Info");
  lv_obj_set_style_text_color(title, lv_color_make(95, 210, 255), 0);
#if LV_FONT_MONTSERRAT_20
  lv_obj_set_style_text_font(title, &lv_font_montserrat_20, 0);
#endif
  lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 34);

  lv_obj_t *home_button = lv_btn_create(lv_scr_act());
  lv_obj_set_size(home_button, 90, 40);
  lv_obj_align(home_button, LV_ALIGN_BOTTOM_MID, -54, -28);
  lv_obj_add_event_cb(home_button, menu_event_cb, LV_EVENT_CLICKED, NULL);
  lv_obj_t *home_label = lv_label_create(home_button);
  lv_label_set_text(home_label, "Menu");
  lv_obj_center(home_label);

  lv_obj_t *settings_button = lv_btn_create(lv_scr_act());
  lv_obj_set_size(settings_button, 90, 40);
  lv_obj_align(settings_button, LV_ALIGN_BOTTOM_MID, 54, -28);
  lv_obj_add_event_cb(settings_button, wifi_settings_event_cb,
                      LV_EVENT_CLICKED, NULL);
  lv_obj_t *settings_label = lv_label_create(settings_button);
  lv_label_set_text(settings_label, "Wi-Fi");
  lv_obj_center(settings_label);

  network_status_label = lv_label_create(lv_scr_act());
  lv_label_set_text(network_status_label, network_status_text.c_str());
  lv_label_set_long_mode(network_status_label, LV_LABEL_LONG_WRAP);
  lv_obj_set_width(network_status_label, 320);
  lv_obj_set_style_text_align(network_status_label, LV_TEXT_ALIGN_CENTER, 0);
  lv_obj_set_style_text_color(network_status_label,
                              lv_color_make(180, 190, 210), 0);
  lv_obj_align(network_status_label, LV_ALIGN_TOP_MID, 0, 70);

  lv_obj_t *panel = lv_obj_create(lv_scr_act());
  lv_obj_set_size(panel, 350, 240);
  lv_obj_align(panel, LV_ALIGN_CENTER, 0, 34);
  lv_obj_set_style_bg_color(panel, lv_color_make(28, 32, 50), 0);
  lv_obj_set_style_border_color(panel, lv_color_make(70, 90, 130), 0);
  lv_obj_set_style_radius(panel, 18, 0);
  lv_obj_clear_flag(panel, LV_OBJ_FLAG_SCROLLABLE);

  display_message_label = lv_label_create(panel);
  lv_label_set_text(display_message_label, display_message.c_str());
  lv_label_set_long_mode(display_message_label, LV_LABEL_LONG_WRAP);
  lv_obj_set_width(display_message_label, 310);
  lv_obj_set_style_text_align(display_message_label, LV_TEXT_ALIGN_CENTER, 0);
  lv_obj_set_style_text_color(display_message_label, lv_color_white(), 0);
#if LV_FONT_MONTSERRAT_20
  lv_obj_set_style_text_font(display_message_label, &lv_font_montserrat_20, 0);
#endif
  lv_obj_center(display_message_label);
}

static void setup_photo_album_screen(void) {
  cancel_photo_click_timer();
  Slideshow_Deinit();
  lv_obj_clean(lv_scr_act());
  current_screen = UI_SCREEN_PHOTO_ALBUM;
  network_status_label = NULL;
  display_message_label = NULL;
  photo_back_button = NULL;
  photo_fullscreen = false;
  lv_obj_set_style_bg_color(lv_scr_act(), lv_color_black(), 0);
  lv_obj_set_style_bg_opa(lv_scr_act(), LV_OPA_COVER, 0);

  if (SD_MMC.cardType() == CARD_NONE) {
    SD_Init();
  }

  const bool loaded = Slideshow_Init(lv_scr_act());
  if (loaded) {
    lv_obj_t *touch_layer = lv_obj_create(lv_scr_act());
    lv_obj_set_size(touch_layer, 480, 480);
    lv_obj_center(touch_layer);
    lv_obj_set_style_bg_opa(touch_layer, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(touch_layer, 0, 0);
    lv_obj_set_style_pad_all(touch_layer, 0, 0);
    lv_obj_clear_flag(touch_layer, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(touch_layer, photo_next_event_cb, LV_EVENT_CLICKED,
                        NULL);
  }

  photo_status_label = lv_label_create(lv_scr_act());
  lv_label_set_text(photo_status_label,
                    loaded ? "Tap: next  Double tap: full screen"
                           : Slideshow_LastError());
  lv_obj_set_width(photo_status_label, 320);
  lv_obj_set_style_text_align(photo_status_label, LV_TEXT_ALIGN_CENTER, 0);
  lv_obj_set_style_text_color(photo_status_label, lv_color_white(), 0);
  lv_obj_set_style_bg_color(photo_status_label, lv_color_black(), 0);
  lv_obj_set_style_bg_opa(photo_status_label, LV_OPA_60, 0);
  lv_obj_set_style_pad_all(photo_status_label, 6, 0);
  lv_obj_align(photo_status_label, LV_ALIGN_BOTTOM_MID, 0, -30);

  photo_back_button = lv_btn_create(lv_scr_act());
  lv_obj_set_size(photo_back_button, 90, 40);
  lv_obj_align(photo_back_button, LV_ALIGN_TOP_MID, 0, 28);
  lv_obj_add_event_cb(photo_back_button, menu_event_cb, LV_EVENT_CLICKED,
                      NULL);
  lv_obj_t *back_label = lv_label_create(photo_back_button);
  lv_label_set_text(back_label, "Menu");
  lv_obj_center(back_label);
}

static void start_wifi_scan(void) {
  lv_obj_clean(wifi_network_list);
  lv_label_set_text(wifi_scan_status_label, "Scanning...");
  WiFi.mode(WIFI_STA);
  wifi_scan_active = WiFi.scanNetworks(true) == WIFI_SCAN_RUNNING;
  if (!wifi_scan_active) {
    lv_label_set_text(wifi_scan_status_label, "Scan failed");
  }
}

static void setup_wifi_settings_screen(void) {
  lv_obj_clean(lv_scr_act());
  current_screen = UI_SCREEN_WIFI_SCAN;
  network_status_label = NULL;
  display_message_label = NULL;
  wifi_password_textarea = NULL;
  lv_obj_set_style_bg_color(lv_scr_act(), lv_color_make(16, 18, 30), 0);
  lv_obj_set_style_bg_opa(lv_scr_act(), LV_OPA_COVER, 0);

  lv_obj_t *title = lv_label_create(lv_scr_act());
  lv_label_set_text(title, "Select Wi-Fi");
  lv_obj_set_style_text_color(title, lv_color_make(95, 210, 255), 0);
  lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 32);

  wifi_scan_status_label = lv_label_create(lv_scr_act());
  lv_obj_set_style_text_color(wifi_scan_status_label,
                              lv_color_make(180, 190, 210), 0);
  lv_obj_align(wifi_scan_status_label, LV_ALIGN_TOP_MID, 0, 66);

  wifi_network_list = lv_list_create(lv_scr_act());
  lv_obj_set_size(wifi_network_list, 340, 280);
  lv_obj_align(wifi_network_list, LV_ALIGN_CENTER, 0, 5);

  lv_obj_t *cancel_button = lv_btn_create(lv_scr_act());
  lv_obj_set_size(cancel_button, 110, 40);
  lv_obj_align(cancel_button, LV_ALIGN_BOTTOM_MID, -64, -34);
  lv_obj_add_event_cb(cancel_button, wifi_cancel_event_cb, LV_EVENT_CLICKED,
                      NULL);
  lv_obj_t *cancel_label = lv_label_create(cancel_button);
  lv_label_set_text(cancel_label, "Cancel");
  lv_obj_center(cancel_label);

  lv_obj_t *rescan_button = lv_btn_create(lv_scr_act());
  lv_obj_set_size(rescan_button, 110, 40);
  lv_obj_align(rescan_button, LV_ALIGN_BOTTOM_MID, 64, -34);
  lv_obj_add_event_cb(rescan_button, wifi_rescan_event_cb, LV_EVENT_CLICKED,
                      NULL);
  lv_obj_t *rescan_label = lv_label_create(rescan_button);
  lv_label_set_text(rescan_label, "Rescan");
  lv_obj_center(rescan_label);

  start_wifi_scan();
}

static void setup_wifi_password_screen(void) {
  lv_obj_clean(lv_scr_act());
  current_screen = UI_SCREEN_WIFI_PASSWORD;
  wifi_network_list = NULL;
  wifi_scan_status_label = NULL;
  lv_obj_set_style_bg_color(lv_scr_act(), lv_color_make(16, 18, 30), 0);
  lv_obj_set_style_bg_opa(lv_scr_act(), LV_OPA_COVER, 0);

  lv_obj_t *title = lv_label_create(lv_scr_act());
  lv_label_set_text(title, "Wi-Fi Password");
  lv_obj_set_style_text_color(title, lv_color_make(95, 210, 255), 0);
  lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 30);

  lv_obj_t *ssid_label = lv_label_create(lv_scr_act());
  lv_label_set_text(ssid_label, selected_wifi_ssid.c_str());
  lv_label_set_long_mode(ssid_label, LV_LABEL_LONG_DOT);
  lv_obj_set_width(ssid_label, 320);
  lv_obj_set_style_text_align(ssid_label, LV_TEXT_ALIGN_CENTER, 0);
  lv_obj_set_style_text_color(ssid_label, lv_color_make(180, 190, 210), 0);
  lv_obj_align(ssid_label, LV_ALIGN_TOP_MID, 0, 64);

  wifi_password_textarea = lv_textarea_create(lv_scr_act());
  lv_obj_set_size(wifi_password_textarea, 340, 48);
  lv_obj_align(wifi_password_textarea, LV_ALIGN_TOP_MID, 0, 96);
  lv_textarea_set_placeholder_text(wifi_password_textarea, "Password");
  lv_textarea_set_one_line(wifi_password_textarea, true);
  lv_textarea_set_password_mode(wifi_password_textarea, true);
  lv_textarea_set_max_length(wifi_password_textarea, 63);
  lv_textarea_set_text(wifi_password_textarea,
                       selected_wifi_ssid == wifi_ssid
                           ? wifi_password.c_str()
                           : "");

  lv_obj_t *back_button = lv_btn_create(lv_scr_act());
  lv_obj_set_size(back_button, 110, 40);
  lv_obj_align(back_button, LV_ALIGN_TOP_MID, -64, 154);
  lv_obj_add_event_cb(back_button, wifi_back_event_cb, LV_EVENT_CLICKED,
                      NULL);
  lv_obj_t *back_label = lv_label_create(back_button);
  lv_label_set_text(back_label, "Back");
  lv_obj_center(back_label);

  lv_obj_t *save_button = lv_btn_create(lv_scr_act());
  lv_obj_set_size(save_button, 110, 40);
  lv_obj_align(save_button, LV_ALIGN_TOP_MID, 64, 154);
  lv_obj_add_event_cb(save_button, wifi_save_event_cb, LV_EVENT_CLICKED, NULL);
  lv_obj_t *save_label = lv_label_create(save_button);
  lv_label_set_text(save_label, "Connect");
  lv_obj_center(save_label);

  lv_obj_t *keyboard = lv_keyboard_create(lv_scr_act());
  lv_obj_set_size(keyboard, 330, 205);
  lv_obj_align(keyboard, LV_ALIGN_BOTTOM_MID, 0, -28);
  lv_keyboard_set_textarea(keyboard, wifi_password_textarea);
  lv_obj_add_event_cb(keyboard, wifi_keyboard_event_cb, LV_EVENT_READY, NULL);
  lv_obj_add_event_cb(keyboard, wifi_keyboard_event_cb, LV_EVENT_CANCEL, NULL);
  lv_obj_add_event_cb(wifi_password_textarea, wifi_textarea_event_cb,
                      LV_EVENT_FOCUSED, keyboard);
}

static void service_wifi_scan(void) {
  if (!wifi_scan_active) {
    return;
  }

  const int16_t count = WiFi.scanComplete();
  if (count == WIFI_SCAN_RUNNING) {
    return;
  }

  wifi_scan_active = false;
  lv_obj_clean(wifi_network_list);
  if (count <= 0) {
    lv_label_set_text(wifi_scan_status_label,
                      count == 0 ? "No networks found" : "Scan failed");
    return;
  }

  lv_label_set_text(wifi_scan_status_label, "Tap a network");
  const int16_t shown = min(count, WIFI_SCAN_MAX_RESULTS);
  for (int16_t i = 0; i < shown; ++i) {
    const String ssid = WiFi.SSID(i);
    if (ssid.isEmpty()) {
      continue;
    }
    String text = ssid + "  " + String(WiFi.RSSI(i)) + " dBm";
    lv_obj_t *button =
        lv_list_add_btn(wifi_network_list, LV_SYMBOL_WIFI, text.c_str());
    lv_obj_add_event_cb(button, wifi_network_event_cb, LV_EVENT_CLICKED,
                        (void *)(intptr_t)i);
  }
}

static bool photo_upload_authenticated(void) {
  return photo_upload_server.authenticate(PHOTO_UPLOAD_USER,
                                          photo_upload_password.c_str());
}

static void request_photo_upload_login(void) {
  photo_upload_server.requestAuthentication(DIGEST_AUTH, "ESP32 Screen");
}

static void handle_photo_upload_page(void) {
  if (!photo_upload_authenticated()) {
    request_photo_upload_login();
    return;
  }

  static const char page[] PROGMEM = R"HTML(
<!doctype html><html lang="zh-CN"><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>ESP32 相册上传</title><style>
body{font-family:sans-serif;max-width:520px;margin:48px auto;padding:0 20px;background:#10121e;color:#fff}
main{background:#1c2032;padding:28px;border-radius:16px}input,button,a{display:block;margin-top:18px;font-size:16px}
button{padding:10px 24px;background:#35aeea;color:#fff;border:0;border-radius:8px}a{color:#64c9ff}</style></head>
<body><main><h2>ESP32 相册上传</h2><p>选择 JPG/JPEG 或 GIF，最大 4 MB。GIF 需为 GIF89a 且不超过 480x480。</p>
<form method="post" action="/upload" enctype="multipart/form-data">
<input type="file" name="image" accept="image/jpeg,image/gif,.jpg,.jpeg,.gif" required>
<button type="submit">上传并保存</button></form><a href="/firmware">固件升级</a></main></body></html>
)HTML";
  photo_upload_server.send_P(200, "text/html; charset=utf-8", page);
}

static void fail_photo_upload(const String &message) {
  photo_upload_error = message;
  if (photo_upload_file) {
    photo_upload_file.close();
  }
  SD_MMC.remove(PHOTO_UPLOAD_TEMP_PATH);
}

static void handle_photo_upload_data(void) {
  if (!photo_upload_authenticated()) {
    return;
  }

  HTTPUpload &upload = photo_upload_server.upload();
  if (upload.status == UPLOAD_FILE_START) {
    photo_upload_saved = false;
    photo_upload_is_gif = false;
    photo_upload_bytes = 0;
    photo_upload_min_gif_bytes = 0;
    photo_upload_last_byte = 0;
    photo_upload_error = "";

    String filename = upload.filename;
    filename.replace('\\', '/');
    filename = filename.substring(filename.lastIndexOf('/') + 1);
    String lowercase = filename;
    lowercase.toLowerCase();
    photo_upload_is_gif = lowercase.endsWith(".gif");

    if (SD_MMC.cardType() == CARD_NONE) {
      photo_upload_error = "TF card is not mounted";
    } else if (filename.isEmpty() || filename.length() > 64 ||
               (!lowercase.endsWith(".jpg") &&
                !lowercase.endsWith(".jpeg") && !photo_upload_is_gif)) {
      photo_upload_error =
          "Only JPG/JPEG/GIF filenames up to 64 characters are allowed";
    } else if (!SD_MMC.exists("/images") && !SD_MMC.mkdir("/images")) {
      photo_upload_error = "Cannot create /images on the TF card";
    } else {
      photo_upload_path = "/images/" + filename;
      if (SD_MMC.exists(photo_upload_path)) {
        const int dot = filename.lastIndexOf('.');
        const String base = filename.substring(0, dot);
        const String extension = filename.substring(dot);
        for (uint8_t suffix = 1; suffix <= 99; ++suffix) {
          const String candidate =
              "/images/" + base + "_" + String(suffix) + extension;
          if (!SD_MMC.exists(candidate)) {
            photo_upload_path = candidate;
            break;
          }
        }
        if (SD_MMC.exists(photo_upload_path)) {
          photo_upload_error = "Too many files with the same name";
        }
      }
      if (photo_upload_error.isEmpty()) {
        SD_MMC.remove(PHOTO_UPLOAD_TEMP_PATH);
        photo_upload_file = SD_MMC.open(PHOTO_UPLOAD_TEMP_PATH, FILE_WRITE);
        if (!photo_upload_file) {
          photo_upload_error = "Cannot write to the TF card";
        }
      }
    }
  } else if (upload.status == UPLOAD_FILE_WRITE) {
    if (!photo_upload_error.isEmpty()) {
      return;
    }
    if (!photo_upload_bytes && photo_upload_is_gif &&
        (upload.currentSize < 13 || memcmp(upload.buf, "GIF89a", 6) ||
         !(upload.buf[10] & 0x80) ||
         !(upload.buf[6] | (upload.buf[7] << 8)) ||
         !(upload.buf[8] | (upload.buf[9] << 8)) ||
         (upload.buf[6] | (upload.buf[7] << 8)) > 480 ||
         (upload.buf[8] | (upload.buf[9] << 8)) > 480)) {
      fail_photo_upload("GIF must be GIF89a and no larger than 480x480");
    } else if (!photo_upload_bytes && !photo_upload_is_gif &&
               (upload.currentSize < 2 || upload.buf[0] != 0xFF ||
                upload.buf[1] != 0xD8)) {
      fail_photo_upload("The selected file is not a valid JPG");
    } else if (photo_upload_bytes + upload.currentSize >
               PHOTO_UPLOAD_MAX_BYTES) {
      fail_photo_upload("Image is larger than 4 MB");
    } else {
      if (!photo_upload_bytes && photo_upload_is_gif) {
        photo_upload_min_gif_bytes =
            14U + (3U << ((upload.buf[10] & 0x07) + 1));
      }
      const size_t written =
          photo_upload_file.write(upload.buf, upload.currentSize);
      photo_upload_bytes += written;
      if (written) {
        photo_upload_last_byte = upload.buf[written - 1];
      }
      if (written != upload.currentSize) {
        fail_photo_upload("TF card write failed");
      }
    }
  } else if (upload.status == UPLOAD_FILE_END) {
    if (photo_upload_file) {
      photo_upload_file.close();
    }
    if (photo_upload_error.isEmpty() && !photo_upload_bytes) {
      fail_photo_upload("The uploaded image is empty");
    } else if (photo_upload_error.isEmpty() && photo_upload_is_gif &&
               (photo_upload_bytes < photo_upload_min_gif_bytes ||
                photo_upload_last_byte != 0x3B)) {
      fail_photo_upload("GIF is incomplete or has no trailer");
    }

    if (photo_upload_error.isEmpty() &&
        !SD_MMC.rename(PHOTO_UPLOAD_TEMP_PATH, photo_upload_path)) {
      fail_photo_upload("Cannot save the uploaded image");
    } else if (photo_upload_error.isEmpty()) {
      photo_upload_saved = true;
      printf("Photo upload: saved %s (%u bytes)\r\n",
             photo_upload_path.c_str(),
             static_cast<unsigned>(photo_upload_bytes));
    }
  } else if (upload.status == UPLOAD_FILE_ABORTED) {
    fail_photo_upload("Upload was interrupted");
  }
}

static void handle_photo_upload_result(void) {
  if (!photo_upload_authenticated()) {
    request_photo_upload_login();
    return;
  }

  if (photo_upload_saved) {
    photo_upload_server.send(
        200, "text/html; charset=utf-8",
        "<meta charset='utf-8'><p>上传成功，图片或动图已保存到 TF 卡。</p>"
        "<p><a href='/'>继续上传</a></p>");
    if (current_screen == UI_SCREEN_PHOTO_ALBUM) {
      pending_ui_action = UI_ACTION_SHOW_PHOTOS;
    }
  } else {
    photo_upload_server.send(400, "text/plain; charset=utf-8",
                             photo_upload_error.isEmpty()
                                 ? "Upload failed"
                                 : photo_upload_error);
  }
  photo_upload_saved = false;
  photo_upload_is_gif = false;
  photo_upload_error = "";
}

static void handle_firmware_update_page(void) {
  if (!photo_upload_authenticated()) {
    request_photo_upload_login();
    return;
  }

  static const char page[] PROGMEM = R"HTML(
<!doctype html><html lang="zh-CN"><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>ESP32 固件升级</title><style>
body{font-family:sans-serif;max-width:520px;margin:48px auto;padding:0 20px;background:#10121e;color:#fff}
main{background:#1c2032;padding:28px;border-radius:16px}input,button,a{display:block;margin-top:18px;font-size:16px}
button{padding:10px 24px;background:#e56b3f;color:#fff;border:0;border-radius:8px}a{color:#64c9ff}</style></head>
<body><main><h2>ESP32 固件升级</h2>
<p>选择 Arduino 导出的主程序 .bin 文件。升级期间请勿断电或离开当前 Wi-Fi。</p>
<p>上传成功后设备会自动重启。设备必须已使用带双 OTA 槽的分区表。</p>
<form method="post" action="/firmware" enctype="multipart/form-data">
<input type="file" name="firmware" accept=".bin,application/octet-stream" required>
<button type="submit">上传并升级</button></form><a href="/">返回相册上传</a></main></body></html>
)HTML";
  photo_upload_server.send_P(200, "text/html; charset=utf-8", page);
}

static void fail_firmware_update(const String &message) {
  if (firmware_update_error.isEmpty()) {
    firmware_update_error = message;
  }
  if (Update.isRunning()) {
    Update.abort();
  }
}

static void handle_firmware_update_data(void) {
  if (!photo_upload_authenticated()) {
    return;
  }

  HTTPUpload &upload = photo_upload_server.upload();
  if (upload.status == UPLOAD_FILE_START) {
    firmware_update_ok = false;
    firmware_update_error = "";
    String filename = upload.filename;
    filename.toLowerCase();
    if (!filename.endsWith(".bin")) {
      firmware_update_error = "Only .bin firmware files are allowed";
    } else if (!Update.begin(UPDATE_SIZE_UNKNOWN, U_FLASH)) {
      firmware_update_error = String("Cannot start firmware update: ") +
                              Update.errorString();
    }
  } else if (upload.status == UPLOAD_FILE_WRITE) {
    if (firmware_update_error.isEmpty() &&
        Update.write(upload.buf, upload.currentSize) != upload.currentSize) {
      fail_firmware_update(String("Firmware write failed: ") +
                           Update.errorString());
    }
  } else if (upload.status == UPLOAD_FILE_END) {
    if (firmware_update_error.isEmpty()) {
      if (upload.totalSize == 0) {
        fail_firmware_update("The firmware file is empty");
      } else if (!Update.end(true)) {
        firmware_update_error = String("Firmware verification failed: ") +
                                Update.errorString();
      } else {
        firmware_update_ok = true;
      }
    } else if (Update.isRunning()) {
      Update.abort();
    }
  } else if (upload.status == UPLOAD_FILE_ABORTED) {
    fail_firmware_update("Firmware upload was interrupted");
  }
}

static void handle_firmware_update_result(void) {
  if (!photo_upload_authenticated()) {
    request_photo_upload_login();
    return;
  }

  if (!firmware_update_ok) {
    photo_upload_server.send(400, "text/plain; charset=utf-8",
                             firmware_update_error.isEmpty()
                                 ? "Firmware update failed"
                                 : firmware_update_error);
    firmware_update_error = "";
    return;
  }

  photo_upload_server.send(
      200, "text/html; charset=utf-8",
      "<meta charset='utf-8'><p>固件升级成功，设备正在重启……</p>");
  delay(500);
  ESP.restart();
}

static void setup_photo_upload_server(void) {
  photo_upload_server.on("/", HTTP_GET, handle_photo_upload_page);
  photo_upload_server.on("/upload", HTTP_POST, handle_photo_upload_result,
                         handle_photo_upload_data);
  photo_upload_server.on("/firmware", HTTP_GET,
                         handle_firmware_update_page);
  photo_upload_server.on("/firmware", HTTP_POST,
                         handle_firmware_update_result,
                         handle_firmware_update_data);
  photo_upload_server.onNotFound([]() {
    photo_upload_server.send(404, "text/plain", "Not found");
  });
}

static void stop_photo_upload_server(void) {
  if (Update.isRunning()) {
    Update.abort();
  }
  if (photo_upload_server_started) {
    photo_upload_server.stop();
    photo_upload_server_started = false;
  }
  if (photo_upload_file) {
    photo_upload_file.close();
  }
  SD_MMC.remove(PHOTO_UPLOAD_TEMP_PATH);
  photo_upload_bytes = 0;
  photo_upload_min_gif_bytes = 0;
  photo_upload_last_byte = 0;
  photo_upload_saved = false;
  photo_upload_path = "";
  photo_upload_error = "";
  firmware_update_ok = false;
  firmware_update_error = "";
}

static void start_udp_listener(void) {
  last_udp_attempt_ms = millis();
  display_udp.stop();
  udp_started = display_udp.begin(DISPLAY_UDP_PORT) == 1;
  if (!photo_upload_server_started) {
    photo_upload_server.begin();
    photo_upload_server_started = true;
  }
  const String ip = WiFi.localIP().toString();
  set_network_status("Wi-Fi: " + wifi_ssid + "\nIP: " + ip +
                     (udp_started ? "  UDP: " + String(DISPLAY_UDP_PORT)
                                  : "  UDP failed") +
                     "\nUpload: http://" + ip + "/\nLogin: admin / " +
                     photo_upload_password);
}

static void start_wifi(void) {
  if (wifi_ssid.isEmpty()) {
    return;
  }

  WiFi.mode(WIFI_STA);
  WiFi.setSleep(false);
  WiFi.begin(wifi_ssid.c_str(), wifi_password.c_str());
  set_network_status("Wi-Fi: connecting to " + wifi_ssid);
  last_wifi_attempt_ms = millis();
}

static void process_ui_action(void) {
  const UiAction action = pending_ui_action;
  pending_ui_action = UI_ACTION_NONE;

  if (action == UI_ACTION_SHOW_MENU) {
    setup_main_menu();
  } else if (action == UI_ACTION_SHOW_DISPLAY) {
    setup_display_screen();
  } else if (action == UI_ACTION_SHOW_PHOTOS) {
    setup_photo_album_screen();
  } else if (action == UI_ACTION_SHOW_EYES) {
    setup_eyes_screen();
  } else if (action == UI_ACTION_NEXT_PHOTO) {
    if (!Slideshow_Next() && photo_status_label) {
      lv_label_set_text(photo_status_label, Slideshow_LastError());
    }
  } else if (action == UI_ACTION_TOGGLE_PHOTO_FULLSCREEN) {
    photo_fullscreen = !photo_fullscreen;
    Slideshow_SetCover(photo_fullscreen);
    if (photo_status_label && lv_obj_is_valid(photo_status_label)) {
      if (photo_fullscreen) {
        lv_obj_add_flag(photo_status_label, LV_OBJ_FLAG_HIDDEN);
      } else {
        lv_obj_clear_flag(photo_status_label, LV_OBJ_FLAG_HIDDEN);
      }
    }
    if (photo_back_button && lv_obj_is_valid(photo_back_button)) {
      if (photo_fullscreen) {
        lv_obj_add_flag(photo_back_button, LV_OBJ_FLAG_HIDDEN);
      } else {
        lv_obj_clear_flag(photo_back_button, LV_OBJ_FLAG_HIDDEN);
      }
    }
  } else if (action == UI_ACTION_SHOW_SETTINGS) {
    setup_wifi_settings_screen();
  } else if (action == UI_ACTION_SELECT_WIFI) {
    selected_wifi_ssid = WiFi.SSID(selected_wifi_index);
    selected_wifi_index = -1;
    wifi_scan_active = false;
    WiFi.scanDelete();
    setup_wifi_password_screen();
  } else if (action == UI_ACTION_RESCAN_WIFI) {
    start_wifi_scan();
  } else if (action == UI_ACTION_SAVE_WIFI) {
    wifi_credentials_pending = true;
    display_udp.stop();
    stop_photo_upload_server();
    udp_started = false;
    wifi_was_connected = false;
    WiFi.disconnect(false, false);
    setup_display_screen();
    start_wifi();
  } else if (action == UI_ACTION_CANCEL_SETTINGS) {
    wifi_scan_active = false;
    WiFi.scanDelete();
    if (wifi_return_screen == UI_SCREEN_MACHINE_INFO) {
      setup_display_screen();
    } else {
      setup_main_menu();
    }
    if (WiFi.status() == WL_CONNECTED) {
      start_udp_listener();
    } else {
      start_wifi();
    }
  }
}

static void service_display_network(void) {
  const bool connected = WiFi.status() == WL_CONNECTED;

  if (!connected) {
    stop_photo_upload_server();
    if (wifi_was_connected) {
      display_udp.stop();
      udp_started = false;
      set_network_status("Wi-Fi disconnected; reconnecting...");
    }
    wifi_was_connected = false;

    if (!wifi_ssid.isEmpty() &&
        millis() - last_wifi_attempt_ms >= WIFI_RECONNECT_INTERVAL_MS) {
      WiFi.reconnect();
      last_wifi_attempt_ms = millis();
    }
    return;
  }

  if (!wifi_was_connected ||
      (!udp_started &&
       millis() - last_udp_attempt_ms >= WIFI_RECONNECT_INTERVAL_MS)) {
    if (wifi_credentials_pending) {
      save_wifi_credentials();
      wifi_credentials_pending = false;
    }
    wifi_was_connected = true;
    start_udp_listener();
  }

  photo_upload_server.handleClient();

  const int packet_size = display_udp.parsePacket();
  if (packet_size <= 0) {
    return;
  }

  char message[DISPLAY_MESSAGE_MAX_BYTES + 1];
  const int bytes_read = display_udp.read(
      message, min((int)DISPLAY_MESSAGE_MAX_BYTES, packet_size));
  if (bytes_read < 0) {
    return;
  }

  message[bytes_read] = '\0';
  display_message = bytes_read == 0 ? "(empty /display message)" : message;
  if (display_message_label) {
    lv_label_set_text(display_message_label, display_message.c_str());
  }
}

// ============================================================================
//  Blinking eyes - display is 480x480
// ============================================================================
#define EYE_W_OPEN 160
#define EYE_H_OPEN 160
#define EYE_H_CLOSED 10
#define PUPIL_SIZE_OPEN 44

#define EYE_L_OFS -100
#define EYE_R_OFS 100

struct EyeState {
  lv_obj_t *eye;
  lv_coord_t xofs;
};

static EyeState left_eye_state, right_eye_state;

static void align_eye(EyeState *state) {
  lv_obj_align(state->eye, LV_ALIGN_CENTER, state->xofs, 0);
}

static void eye_height_anim_cb(void *var, int32_t v) {
  EyeState *state = (EyeState *)var;
  lv_obj_set_height(state->eye, (lv_coord_t)v);
  align_eye(state);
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

static void blink_action(void) {
  blink_eye(&left_eye_state, 90, 120);
  blink_eye(&right_eye_state, 90, 120);
}

static void blink_timer_cb(lv_timer_t *timer) {
  blink_action();
  lv_timer_set_period(timer, (uint32_t)random(1700, 4600));
}

static void stop_eyes_animation(void) {
  if (eyes_blink_timer) {
    lv_timer_del(eyes_blink_timer);
    eyes_blink_timer = NULL;
  }
  lv_anim_del(&left_eye_state, NULL);
  lv_anim_del(&right_eye_state, NULL);
  left_eye_state = {};
  right_eye_state = {};
}

static void make_pupil(lv_obj_t *eye) {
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
  make_pupil(eye);
  state->xofs = xofs;
  return eye;
}

static void setup_eyes(void) {
  randomSeed((uint32_t)esp_random());

  lv_obj_set_style_bg_color(lv_scr_act(), lv_color_make(16, 18, 30), 0);
  lv_obj_set_style_bg_opa(lv_scr_act(), LV_OPA_COVER, 0);

  make_eye(&left_eye_state, EYE_L_OFS);
  make_eye(&right_eye_state, EYE_R_OFS);

  eyes_blink_timer = lv_timer_create(blink_timer_cb, 1800, NULL);
}

static void setup_eyes_screen(void) {
  cancel_photo_click_timer();
  Slideshow_Deinit();
  stop_eyes_animation();
  lv_obj_clean(lv_scr_act());
  current_screen = UI_SCREEN_EYES;
  network_status_label = NULL;
  display_message_label = NULL;
  photo_status_label = NULL;
  photo_back_button = NULL;
  photo_fullscreen = false;

  setup_eyes();

  lv_obj_t *back_button = lv_btn_create(lv_scr_act());
  lv_obj_set_size(back_button, 90, 40);
  lv_obj_align(back_button, LV_ALIGN_TOP_MID, 0, 28);
  lv_obj_add_event_cb(back_button, menu_event_cb, LV_EVENT_CLICKED, NULL);
  lv_obj_t *back_label = lv_label_create(back_button);
  lv_label_set_text(back_label, "Menu");
  lv_obj_center(back_label);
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
  Driver_Init();
  LCD_Init(); // ← hardware display init (ST7701 via LVGL_Driver.h)
  SD_Init();  // Mount TF before LVGL, matching the board vendor's init order.
  Lvgl_Init(); // ← registers LVGL display & touch drivers
  load_wifi_credentials();
  setup_photo_upload_server();
  if (wifi_ssid.isEmpty()) {
    wifi_return_screen = UI_SCREEN_MENU;
    setup_wifi_settings_screen();
  } else {
    setup_main_menu();
    start_wifi();
  }
}

void loop() {
  process_ui_action();
  if (current_screen == UI_SCREEN_WIFI_SCAN) {
    service_wifi_scan();
  } else if (current_screen != UI_SCREEN_WIFI_PASSWORD) {
    service_display_network();
  }
  Lvgl_Loop(); // ← drives the LVGL task handler
  vTaskDelay(pdMS_TO_TICKS(5));
}
