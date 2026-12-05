#include "face.h"

#include <esp_heap_caps.h>
#include <esp_log.h>
#include <esp_timer.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <ctime>

#include "application.h"
#include "body.h"
#include "device_state.h"
#include "third/lumiqr.h"

#define TAG "LumiFace"

namespace lumi {

Face* Face::active = nullptr;

// Emotion names the server may send (xiaozhi's set) -> Lumi's expressions. Lumi names pass through.
static std::string mapEmotion(const char* e) {
  if (!e || !*e) return "";
  std::string n = e;
  if (n == "neutral" || n == "robot_2" || n == "microchip_ai") return "";
  if (isExpr(n)) return n;
  static const struct { const char* from; const char* to; } M[] = {
      {"laughing", "laugh"}, {"funny", "laugh"}, {"silly", "laugh"}, {"crying", "cry"}, {"loving", "love"}, {"kissy", "love"},
      {"embarrassed", "shy"}, {"shocked", "scared"}, {"thinking", "think"}, {"winking", "wink"}, {"cool", "proud"},
      {"relaxed", "relieved"}, {"delicious", "happy"}, {"confident", "determined"},
      // the firmware's own alerts (xiaozhi icon names): errors look worried, downloads think
      {"warning", "worried"}, {"cancel", "worried"}, {"cloud_off", "worried"}, {"download", "think"}, {"cloud_download", "think"}};
  for (auto& m : M) if (n == m.from) return m.to;
  return "";
}

Face::Face(lv_obj_t* screen, int width, int height, bool mono, const lv_font_t* font)
    : brain_(eyes_), font_(font), mono_(mono), w_(width), h_(height) {
  active = this;
  ESP_LOGI(TAG, "screen %dx%d up", width, height);  // the installer page reads the boot log for this
  lv_obj_set_style_bg_color(screen, lv_color_black(), 0);
  lv_obj_set_style_bg_opa(screen, LV_OPA_COVER, 0);
  lv_obj_set_style_pad_all(screen, 0, 0);
  lv_obj_remove_flag(screen, LV_OBJ_FLAG_SCROLLABLE);

  size_t bytes;
  uint32_t stride = 0;
  if (mono) {
    stride = lv_draw_buf_width_to_stride(width, LV_COLOR_FORMAT_I1);
    bytes = 8 + stride * height;  // 2-colour palette, then 1 bit per pixel
  } else {
    bytes = (size_t)width * height * 2;
  }
  buf_ = (uint8_t*)heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (!buf_) buf_ = (uint8_t*)heap_caps_malloc(bytes, MALLOC_CAP_8BIT);
  if (!buf_) { ESP_LOGE(TAG, "no memory for a %dx%d canvas (%u bytes)", width, height, (unsigned)bytes); return; }
  memset(buf_, 0, bytes);

  canvas_ = lv_canvas_create(screen);
  if (mono) {
    lv_canvas_set_buffer(canvas_, buf_, width, height, LV_COLOR_FORMAT_I1);
    lv_canvas_set_palette(canvas_, 0, lv_color32_make(0, 0, 0, 255));
    lv_canvas_set_palette(canvas_, 1, lv_color32_make(255, 255, 255, 255));
    target_.kind = Target::MONO1; target_.buf = buf_ + 8; target_.stride = width; target_.rowBytes = (int)stride;
  } else {
    lv_canvas_set_buffer(canvas_, buf_, width, height, LV_COLOR_FORMAT_RGB565);
    target_.kind = Target::RGB565; target_.buf = buf_; target_.stride = width;
  }
  target_.setColor(0xb4, 0xb9, 0xbf);  // eye grey, the robot's colour
  lv_obj_set_pos(canvas_, 0, 0);

  text_ = lv_label_create(screen);
  if (font) lv_obj_set_style_text_font(text_, font, 0);
  lv_obj_set_style_text_color(text_, mono ? lv_color_white() : lv_color_hex(0xb4b9bf), 0);
  lv_obj_set_style_text_align(text_, LV_TEXT_ALIGN_CENTER, 0);
  lv_label_set_long_mode(text_, LV_LABEL_LONG_WRAP);
  lv_obj_set_width(text_, width * 9 / 10);
  lv_obj_align(text_, LV_ALIGN_BOTTOM_MID, 0, -height / 12);
  lv_obj_add_flag(text_, LV_OBJ_FLAG_HIDDEN);

  view_ = View::fit(width, height);
  eyes_.set("boot"); eyes_.snap();
  Show("neutral");
  last_us_ = esp_timer_get_time();
  timer_ = lv_timer_create(Tick, 33, this);
}

Face::~Face() {
  if (active == this) active = nullptr;
  QrHide();
  if (timer_) lv_timer_delete(timer_);
  if (buf_) heap_caps_free(buf_);
}

void Face::Tick(lv_timer_t* t) { static_cast<Face*>(lv_timer_get_user_data(t))->Frame(); }

void Face::Show(const std::string& e) {
  if (e == shown_) return;
  shown_ = e;
  eyes_.set(e);
  brain_.shown.clear();  // the brain sets its face again when it takes over
}

void Face::Frame() {
  if (!canvas_) return;
  int64_t now = esp_timer_get_time();
  float dt = std::min(0.1f, (now - last_us_) / 1e6f);
  last_us_ = now;
  if (pill_left_ > 0 && (pill_left_ -= dt) <= 0) PillHide();

  time_t tt = time(nullptr);
  if (tt > 1700000000) { struct tm lt; localtime_r(&tt, &lt); brain_.night = lt.tm_hour >= 22 || lt.tm_hour < 6; }

  bool listening = state_ == kDeviceStateListening, speaking = state_ == kDeviceStateSpeaking;
  if (speaking) override_left_ = std::max(override_left_, 1.2f);  // keep the reply's face while it talks
  if (base_left_ > 0 && (base_left_ -= dt) <= 0) brain_.base.clear();
  if (thinking_ && (think_left_ -= dt) <= 0) thinking_ = false;
  if (sleeping_) Show("sleep");
  else if (thinking_ || web_think_left_ > 0) { web_think_left_ = std::max(0.0f, web_think_left_ - dt); Show("think"); }
  else if (web_type_left_ > 0) { web_type_left_ -= dt; Show("listen"); }
  else if (override_left_ > 0) { override_left_ -= dt; Show(override_); }
  else if (listening) Show("listen");
  else if (quiet_until_us_ > now) Show("sleepy");
  else { brain_.update(dt); shown_ = brain_.shown; }

  eyes_.swell += (((listening || web_type_left_ > 0) && !thinking_ && web_think_left_ <= 0 ? 1.0f : 0.0f) - eyes_.swell) * std::min(1.0f, dt * 8);
  bool playing = speaking && !Application::GetInstance().GetAudioService().IsPlaybackIdle();
  if (playing) {  // syllable-like beat while the voice plays (the robot follows the voice level)
    talk_t_ += dt;
    float b = 0.5f + 0.5f * std::sin(talk_t_ * 2 * 3.14159f * 4.4f);
    eyes_.talk = b * (0.55f + 0.45f * std::fabs(std::sin(talk_t_ * 1.9f)));
  } else {
    eyes_.talk *= std::max(0.0f, 1 - dt * 10);
  }

  if (look_left_ > 0) { look_left_ -= dt; eyes_.nextGaze = std::max(eyes_.nextGaze, 0.2f); }
  eyes_.update(dt);
  if (hidden_) return;
  Box d = eyes_.render(target_, view_);
  if (!d.empty()) {
    lv_area_t a = {(int32_t)d.x0, (int32_t)d.y0, (int32_t)d.x1 - 1, (int32_t)d.y1 - 1};
    lv_obj_invalidate_area(canvas_, &a);
  }
}

void Face::Emotion(const char* name) {
  std::string e = mapEmotion(name);
  if (e.empty()) {  // "neutral": the reply has no feeling, so the last one stops being the resting face
    if (name && *name) { brain_.base.clear(); base_left_ = 0; }
    return;
  }
  ESP_LOGI(TAG, "feel %s", e.c_str());  // the face's feeling, for the log (tests read it)
  brain_.feel(e);
  // The brain keeps the feeling as its resting face for a while after the reply, not for good: one sad or angry answer
  // stayed the idle face until it got sleepy (2 min), and came back at the next wake word.
  brain_.base = e == "think" ? "" : e;
  base_left_ = brain_.base.empty() ? 0 : 25.0f;
  override_ = e;
  override_left_ = 3.5f;
  thinking_ = false;
  Body::Get().OnEmotion(e);
}

void Face::Message(const char* role, const char* content) {
  std::string r = role ? role : "", c = content ? content : "";
  if (r == "user" && !c.empty()) { thinking_ = true; think_left_ = 30.0f; brain_.wake(); return; }
  if (r == "assistant") { thinking_ = false; return; }
  if (r != "system" || !text_) return;
  if (qr_card_) { held_text_ = c; return; }  // the QR card has its own words; this one waits
  bool on = !c.empty();
  if (on && h_ < 100) {  // 128x64: whole lines only, "..." where it ends (a 60-character alert wrapped to 4+ lines and lost its first ones off the top)
    const lv_font_t* f = lv_obj_get_style_text_font(text_, LV_PART_MAIN);
    const int lh = std::max(8, (int)(f ? lv_font_get_line_height(f) : 16));
    lv_label_set_long_mode(text_, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_height(text_, std::max(1, (h_ - 2) / lh) * lh);
    lv_obj_align(text_, LV_ALIGN_CENTER, 0, 0);
  }
  if (on) lv_label_set_text(text_, c.c_str());
  if (on == text_on_) return;
  text_on_ = on;
  if (on) lv_obj_remove_flag(text_, LV_OBJ_FLAG_HIDDEN); else lv_obj_add_flag(text_, LV_OBJ_FLAG_HIDDEN);
  if (h_ < 100) {  // tiny screens (128x64 OLED): the words take the whole screen for a while
    hidden_ = on;
    memset(target_.kind == Target::MONO1 ? buf_ + 8 : buf_, 0, target_.kind == Target::MONO1 ? (size_t)target_.rowBytes * h_ : (size_t)w_ * h_ * 2);
    lv_obj_invalidate(canvas_);
    return;
  }
  Layout();
}

void Face::Unsay(const char* content) {
  if (!content || !*content) return;
  if (qr_card_) { if (held_text_ == content) held_text_.clear(); return; }
  if (text_on_ && text_ && strcmp(lv_label_get_text(text_), content) == 0) Message("system", "");
}

void Face::Quiet(int64_t ms) { quiet_until_us_ = ms > 0 ? esp_timer_get_time() + std::min<int64_t>(ms, 24LL * 3600 * 1000) * 1000 : 0; }

void Face::Resay(const char* was, const char* now) {
  if (!was || !now || !*now) return;
  if (qr_card_) { if (held_text_ == was) held_text_ = now; return; }
  if (!text_on_ || !text_ || strcmp(lv_label_get_text(text_), was) != 0) return;  // something else is said there now: left alone
  Message("system", now);
  Layout();  // it may wrap to another number of lines
}

void Face::Layout() {
  if (qr_card_ && qr_band_ > 0) {  // small eyes peeking over the card
    view_ = View::fit(w_, qr_band_);
    view_.oy += qr_top_;
  } else if (text_on_) {
    // eyes move up to make room for the words; an update's bar at the top keeps them below it
    const int top = pill_ && pill_left_ < 0 ? lv_obj_get_y(pill_) + lv_obj_get_height(pill_) + std::max(4, h_ / 40) : 0;
    view_ = View::fit(w_, h_ * 62 / 100 - top);
    view_.oy = top > 0 ? view_.oy + top : std::max(0.0f, view_.oy - h_ * 0.02f);
  } else {
    view_ = View::fit(w_, h_);
  }
  view_.W = w_; view_.H = h_;  // clear and clip against the whole screen, not the eyes' area
}

void Face::SetFont(const lv_font_t* font) {
  font_ = font;
  if (!font) return;
  for (lv_obj_t* l : {text_, qr_line1_, qr_line2_, pill_text_})
    if (l) lv_obj_set_style_text_font(l, font, 0);
}

static lv_obj_t* qrLabel(lv_obj_t* scr, const lv_font_t* font, const char* text, lv_color_t color, int width) {
  lv_obj_t* l = lv_label_create(scr);
  if (font) lv_obj_set_style_text_font(l, font, 0);
  lv_obj_set_style_text_color(l, color, 0);
  lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
  lv_label_set_long_mode(l, LV_LABEL_LONG_WRAP);
  lv_obj_set_width(l, width);
  lv_label_set_text(l, text ? text : "");
  return l;
}

bool Face::Qr(const char* data, const char* line1, const char* line2, const char* short1) {
  if (!data || !*data) { QrHide(); return true; }
  if (!canvas_ || h_ < 48) return false;
  static uint8_t qr[lumiqr_BUFFER_LEN_FOR_VERSION(8)], tmp[lumiqr_BUFFER_LEN_FOR_VERSION(8)];
  if (!lumiqr_encodeText(data, tmp, qr, lumiqr_Ecc_LOW, 1, 8, lumiqr_Mask_AUTO, true)) return false;
  const int n = lumiqr_getSize(qr);
  const bool tiny = h_ < 100;  // 128x64 OLED and bar screens: the card on the left, words on the right
  int quiet = 2, scale = 0, band = 0, gap = std::max(4, h_ / 30);
  if (tiny) {
    scale = (h_ - 4) / (n + 2 * quiet);
    if (scale < 2) { quiet = 1; scale = (h_ - 2) / (n + 2); }
    if (scale < 2) return false;  // one pixel per module is too small for a phone camera
  }
  QrHide();
  if (pill_left_ > 0) PillHide();  // a line notice from before ("connected") would sit on the small eyes
  lv_obj_t* scr = lv_obj_get_parent(canvas_);
  const lv_color_t c1 = mono_ ? lv_color_white() : lv_color_hex(0xeceef0), c2 = mono_ ? lv_color_white() : lv_color_hex(0x9ba1a8);
  const bool has2 = line2 && *line2;
  int card = 0, tw = w_ - std::max(8, w_ / 20);  // 228 of 240: "Scan to add me to your Lumi" (216 px) left "Lumi" alone on a second line at 90% (12-01)
  if (tiny) {
    card = (n + 2 * quiet) * scale;
    tw = w_ - (h_ - card) / 2 * 2 - card - 4;
  }
  qr_line1_ = qrLabel(scr, font_, tiny && short1 ? short1 : line1, c1, tw);
  qr_line2_ = qrLabel(scr, font_, line2, c2, tw);
  lv_obj_update_layout(scr);
  int h1 = lv_obj_get_height(qr_line1_), h2 = has2 ? lv_obj_get_height(qr_line2_) : 0;
  if (tiny && h1 + h2 + 2 > h_) { lv_obj_add_flag(qr_line1_, LV_OBJ_FLAG_HIDDEN); h1 = 0; }  // the name/code matters most
  const int words = h1 + (h2 ? 2 + h2 : 0);
  if (!tiny) {
    // The biggest card that still leaves the eyes a band of at least 18% of the screen; without room
    // for eyes, the biggest card that fits over the words.
    const int need = std::max(30, h_ * 18 / 100);
    const int best = std::min(w_ * 80 / 100, h_ - words - gap * 3) / (n + 2 * quiet);
    // The QR comes first: the eyes only get in at the biggest scale or one step below it (never under 4 px).
    for (scale = std::min(best, std::min(w_ * 80 / 100, h_ * 64 / 100) / (n + 2 * quiet)); scale >= std::max(4, best - 1); scale--) {
      band = h_ - scale * (n + 2 * quiet) - words - gap * 4;
      if (band >= need) break;
    }
    if (scale < std::max(4, best - 1)) { scale = best; band = 0; }
    band = std::min(band, h_ * 30 / 100);
    if (scale < 2) { lv_obj_delete(qr_line1_); lv_obj_delete(qr_line2_); qr_line1_ = qr_line2_ = nullptr; return false; }
    card = (n + 2 * quiet) * scale;
  }
  const int qpx = n * scale;
  const uint32_t stride = lv_draw_buf_width_to_stride(qpx, LV_COLOR_FORMAT_I1);
  qr_buf_ = (uint8_t*)heap_caps_malloc(8 + stride * qpx, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (!qr_buf_) qr_buf_ = (uint8_t*)heap_caps_malloc(8 + stride * qpx, MALLOC_CAP_8BIT);
  if (!qr_buf_) { lv_obj_delete(qr_line1_); lv_obj_delete(qr_line2_); qr_line1_ = qr_line2_ = nullptr; return false; }
  memset(qr_buf_, 0, 8 + stride * qpx);
  for (int y = 0; y < qpx; y++) {
    uint8_t* row = qr_buf_ + 8 + y * stride;
    for (int x = 0; x < qpx; x++)
      if (lumiqr_getModule(qr, x / scale, y / scale)) row[x >> 3] |= 0x80 >> (x & 7);
  }
  qr_card_ = lv_obj_create(scr);
  lv_obj_remove_style_all(qr_card_);
  lv_obj_set_size(qr_card_, card, card);
  lv_obj_set_style_bg_color(qr_card_, lv_color_white(), 0);
  lv_obj_set_style_bg_opa(qr_card_, LV_OPA_COVER, 0);
  lv_obj_set_style_radius(qr_card_, tiny ? 3 : std::min(quiet * scale, card / 10), 0);
  lv_obj_remove_flag(qr_card_, (lv_obj_flag_t)(LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE));
  lv_obj_t* cv = lv_canvas_create(qr_card_);
  lv_canvas_set_buffer(cv, qr_buf_, qpx, qpx, LV_COLOR_FORMAT_I1);
  lv_canvas_set_palette(cv, 0, lv_color32_make(255, 255, 255, 255));
  lv_canvas_set_palette(cv, 1, lv_color32_make(0x12, 0x14, 0x17, 255));
  lv_obj_set_pos(cv, quiet * scale, quiet * scale);

  if (tiny) {
    int m = (h_ - card) / 2, tx = m + card + m + 2;
    lv_obj_set_pos(qr_card_, m, m);
    int ty = std::max(0, (h_ - words) / 2);
    lv_obj_set_pos(qr_line1_, tx, ty);
    lv_obj_set_pos(qr_line2_, tx, ty + (h1 ? h1 + 2 : 0));
  } else {
    int total = (band ? band + gap : 0) + card + gap + words;
    int y0 = std::max(0, (h_ - total) / 2), cy = y0 + (band ? band + gap : 0);
    lv_obj_set_pos(qr_card_, (w_ - card) / 2, cy);
    lv_obj_set_pos(qr_line1_, (w_ - tw) / 2, cy + card + gap);
    lv_obj_set_pos(qr_line2_, (w_ - tw) / 2, cy + card + gap + h1 + 2);
    qr_band_ = band; qr_top_ = y0;
  }
  if (!qr_band_) {  // no eyes: the card and the words take the screen
    hidden_ = true;
    memset(target_.kind == Target::MONO1 ? buf_ + 8 : buf_, 0, target_.kind == Target::MONO1 ? (size_t)target_.rowBytes * h_ : (size_t)w_ * h_ * 2);
    lv_obj_invalidate(canvas_);
  }
  held_text_.clear();
  if (text_on_) lv_obj_add_flag(text_, LV_OBJ_FLAG_HIDDEN);
  Layout();
  ESP_LOGI(TAG, "QR %dx%d modules, %d px each, card %d px, eyes band %d", n, n, scale, card, qr_band_);
  return true;
}

void Face::QrHide() {
  if (!qr_card_) return;
  lv_obj_delete(qr_card_);
  if (qr_line1_) lv_obj_delete(qr_line1_);
  if (qr_line2_) lv_obj_delete(qr_line2_);
  qr_card_ = qr_line1_ = qr_line2_ = nullptr;
  heap_caps_free(qr_buf_);
  qr_buf_ = nullptr;
  qr_band_ = 0;
  hidden_ = false;
  std::string t = held_text_;
  held_text_.clear();
  text_on_ = false;
  lv_obj_add_flag(text_, LV_OBJ_FLAG_HIDDEN);
  if (!t.empty()) Message("system", t.c_str());
  Layout();
  if (canvas_) lv_obj_invalidate(canvas_);
}

void Face::Web(const std::string& what, const std::string& mood) {
  if (what == "idle") { web_type_left_ = web_think_left_ = 0; return; }
  if (state_ != kDeviceStateIdle || qr_card_ || sleeping_) return;
  if (what == "typing") {
    web_type_left_ = 6.0f;  // again within 6 s: another 6 s
    web_think_left_ = 0;
    override_left_ = 0;
    Look(0.0f, 0.12f);  // toward whoever sits in front of it
    look_left_ = 6.0f;
  } else if (what == "thinking") {
    web_think_left_ = 60.0f;
    web_type_left_ = 0;
    override_left_ = 0;
    brain_.wake();
  } else if (what == "reply") {
    web_type_left_ = web_think_left_ = 0;
    if (isExpr(mood)) {
      Emotion(mood.c_str());
      if (override_left_ > 0) override_left_ = 4.5f;
    }
  }
}

void Face::Look(float x, float y) {
  eyes_.gtx = std::clamp(x, -1.0f, 1.0f);
  eyes_.gty = std::clamp(y, -1.0f, 1.0f);
  eyes_.nextGaze = 3.0f;
  look_left_ = 3.0f;
  brain_.wake();
}

void Face::State(int s) {
  state_ = s;
  if (qr_card_ && s != kDeviceStateStarting && s != kDeviceStateWifiConfiguring && s != kDeviceStateActivating && s != kDeviceStateUnknown)
    QrHide();  // setup is over
  if (s == kDeviceStateListening || s == kDeviceStateSpeaking) { brain_.wake(); sleeping_ = false; }
  if (s == kDeviceStateSpeaking || s == kDeviceStateIdle) thinking_ = false;
  if (s != kDeviceStateIdle) web_type_left_ = web_think_left_ = 0;  // a conversation, setup or an update has the face
  if (s == kDeviceStateIdle && override_left_ > 1.5f) override_left_ = 1.5f;
  if (s == kDeviceStateFatalError) { override_ = "sad"; override_left_ = 1e9f; }
  if (s == kDeviceStateIdle && pill_left_ > 1.5f) pill_left_ = 1.5f;  // "connected to ...": ready now, so not for 30 s
}

void Face::Sleep(bool on) {
  // The stock screen clears its system line when it goes to sleep; without that an alert stayed up through the sleep
  // (and on the 128x64 screen, where words take the whole screen, the eyes never came back until the next message).
  if (on) Message("system", "");
  sleeping_ = on;
  if (!on) brain_.wake();
  if (timer_) lv_timer_set_period(timer_, on ? 80 : 33);
}

// ---- the pill: short notices at the top ----
void Face::Pill(bool bar) {
  const bool tiny = h_ < 100;
  if (!pill_) {
    lv_obj_t* scr = lv_obj_get_parent(canvas_);
    pill_ = lv_obj_create(scr);
    lv_obj_remove_style_all(pill_);
    lv_obj_set_size(pill_, LV_SIZE_CONTENT, LV_SIZE_CONTENT);  // a plain lv_obj starts at LV_DPI_DEF square
    lv_obj_remove_flag(pill_, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(pill_, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_bg_color(pill_, mono_ ? lv_color_black() : lv_color_hex(0x1d2023), 0);
    lv_obj_set_style_bg_opa(pill_, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(pill_, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_pad_hor(pill_, tiny ? 6 : 14, 0);
    lv_obj_set_style_pad_ver(pill_, tiny ? 2 : 6, 0);
    lv_obj_set_style_pad_column(pill_, tiny ? 5 : 10, 0);
    lv_obj_set_flex_flow(pill_, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(pill_, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

    pill_bar_ = lv_bar_create(pill_);
    lv_obj_remove_style_all(pill_bar_);
    lv_bar_set_range(pill_bar_, 0, 100);
    lv_obj_set_flex_grow(pill_bar_, 1);
    lv_obj_set_height(pill_bar_, tiny || mono_ ? 4 : 6);
    for (lv_part_t part : {LV_PART_MAIN, LV_PART_INDICATOR}) {
      lv_obj_set_style_radius(pill_bar_, LV_RADIUS_CIRCLE, part);
      lv_obj_set_style_bg_opa(pill_bar_, LV_OPA_COVER, part);
    }
    lv_obj_set_style_bg_color(pill_bar_, mono_ ? lv_color_black() : lv_color_hex(0x3a3f45), LV_PART_MAIN);
    lv_obj_set_style_bg_color(pill_bar_, mono_ ? lv_color_white() : lv_color_hex(0xb4b9bf), LV_PART_INDICATOR);
    if (mono_) {
      lv_obj_set_style_border_width(pill_bar_, 1, LV_PART_MAIN);
      lv_obj_set_style_border_color(pill_bar_, lv_color_white(), LV_PART_MAIN);
    }

    pill_text_ = lv_label_create(pill_);
    if (font_) lv_obj_set_style_text_font(pill_text_, font_, 0);
    lv_obj_set_style_text_align(pill_text_, LV_TEXT_ALIGN_CENTER, 0);  // a line that wraps ("Connecting to <a long Wi-Fi name>...") stays centred in its pill
    lv_obj_set_style_text_color(pill_text_, mono_ ? lv_color_white() : lv_color_hex(0xc9cdd2), 0);
    lv_obj_align(pill_, LV_ALIGN_TOP_MID, 0, tiny ? 2 : std::max(6, h_ / 18));
  }
  if (bar) {
    lv_obj_remove_flag(pill_bar_, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_width(pill_, std::min(w_ * 72 / 100, 220));
    lv_obj_set_width(pill_text_, LV_SIZE_CONTENT);
    lv_label_set_long_mode(pill_text_, LV_LABEL_LONG_CLIP);
  } else {
    lv_obj_add_flag(pill_bar_, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_width(pill_, LV_SIZE_CONTENT);
    if (tiny) {  // one line that rolls: two would cover the whole face
      lv_label_set_long_mode(pill_text_, LV_LABEL_LONG_MODE_SCROLL_CIRCULAR);
      lv_obj_set_width(pill_text_, w_ - 16);
    } else {
      lv_label_set_long_mode(pill_text_, LV_LABEL_LONG_WRAP);
      lv_obj_set_width(pill_text_, LV_SIZE_CONTENT);
      lv_obj_set_style_max_width(pill_text_, w_ * 86 / 100 - 28, 0);
    }
  }
  lv_obj_remove_flag(pill_, LV_OBJ_FLAG_HIDDEN);
  lv_obj_move_foreground(pill_);
}

void Face::PillHide() {
  if (pill_) lv_obj_add_flag(pill_, LV_OBJ_FLAG_HIDDEN);
  pill_left_ = 0;
}

void Face::Notify(const char* text, int ms) {
  if (!canvas_ || !text || !*text) return;
  if (pill_left_ < 0) return;  // an update's progress stays
  if (qr_card_) return;         // setup screens say what matters on the card (seen: "connected" over the small eyes)
  Pill(false);
  lv_label_set_text(pill_text_, text);
  // while it is still starting (Wi-Fi, the server) a line stays until the next one; later ones are a glance
  const int cap = state_ == kDeviceStateStarting || state_ == kDeviceStateWifiConfiguring ? 30000 : 4000;
  pill_left_ = std::min(std::max(ms, 800), cap) / 1000.0f;
}

void Face::Level(int percent, int ms) {
  if (!canvas_) return;
  if (pill_left_ < 0) return;
  percent = std::clamp(percent, 0, 100);
  Pill(true);
  lv_bar_set_value(pill_bar_, percent, LV_ANIM_OFF);
  lv_label_set_text_fmt(pill_text_, "%d", percent);
  pill_left_ = std::min(std::max(ms, 800), 4000) / 1000.0f;
}

void Face::Progress(int percent) {
  if (!canvas_) return;
  if (percent < 0) { if (pill_left_ < 0) { PillHide(); Layout(); } return; }
  percent = std::clamp(percent, 0, 100);
  Pill(true);
  lv_bar_set_value(pill_bar_, percent, LV_ANIM_OFF);
  lv_label_set_text_fmt(pill_text_, "%d%%", percent);
  if (pill_left_ >= 0) {  // just came up: the eyes make room under it
    pill_left_ = -1;
    lv_obj_update_layout(pill_);
    Layout();
  }
}

}  // namespace lumi
