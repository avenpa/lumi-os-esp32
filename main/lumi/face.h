// Screen layout when Lumi owns the display: only the eyes on black. Text appears only when it must be read
// (Wi-Fi setup, the 6-digit code, an update, an error).
#pragma once
#include <lvgl.h>

#include <string>

#include "eyes.h"

namespace lumi {

class Face {
 public:
  Face(lv_obj_t* screen, int width, int height, bool mono, const lv_font_t* font);
  // Call when the theme's text font changes (assets loaded a font). The old font is freed, so every label is moved to the new one.
  void SetFont(const lv_font_t* font);
  ~Face();
  void Emotion(const char* name);                       // emotion names from the server or app
  void Message(const char* role, const char* content);  // system text is shown; other roles only steer the eyes
  void Unsay(const char* content);  // remove the system text if it is still this one (used for the start hint)
  void Resay(const char* was, const char* now);  // replace the system text if it is still `was` (used for the start hint)
  void State(int device_state);
  void Sleep(bool on);
  // Setup screen: a white card with the QR code (dark modules on white scan on any screen), small eyes above it, one
  // line saying what it is for and a quieter line (Wi-Fi name or code). Hidden when setup ends (any state except
  // starting, Wi-Fi setup, activating) or when data is empty. Returns false if the screen is too small to scan
  // (under 48 px); the caller shows text instead.
  bool Qr(const char* data, const char* line1, const char* line2, const char* short1 = nullptr);  // short1: line1 for tiny screens
  // Shows the web chat's state (what: typing, thinking, reply, idle) as eyes only, and only while the device is idle
  // (never over a conversation, setup screens or an update). mood: an expression name for a reply.
  void Web(const std::string& what, const std::string& mood);
  // Do not disturb for the next ms (0: off): the resting face is the sleepy one; a conversation, alert or reply still shows its own.
  void Quiet(int64_t ms);
  void Look(float x, float y);  // look toward (-1..1) for a few seconds (phone control)
  // Short notices in a small pill at the top, hidden after ms: a line of text or a bar with a value (volume).
  // Progress keeps the bar up (e.g. an update) until it receives a negative value.
  void Notify(const char* text, int ms);
  void Level(int percent, int ms);
  void Progress(int percent);
  static Face* active;          // the instance on this device (or nullptr)

 private:
  static void Tick(lv_timer_t* t);
  void Frame();
  void Show(const std::string& e);
  void QrHide();
  void Layout();  // place the eyes: whole screen, above the text, or above the QR card
  void Pill(bool bar);  // build the pill once; bar: show the level bar, else just the line
  void PillHide();

  Eyes eyes_;
  Brain brain_;
  View view_;
  Target target_;
  lv_obj_t* canvas_ = nullptr;
  lv_obj_t* text_ = nullptr;
  lv_obj_t* qr_card_ = nullptr;
  lv_obj_t* qr_line1_ = nullptr;
  lv_obj_t* qr_line2_ = nullptr;
  uint8_t* qr_buf_ = nullptr;
  lv_obj_t *pill_ = nullptr, *pill_bar_ = nullptr, *pill_text_ = nullptr;
  float pill_left_ = 0;  // seconds left; < 0: stays (progress)
  const lv_font_t* font_ = nullptr;
  int qr_band_ = 0, qr_top_ = 0;        // height of the eye band above the card (0: no eyes while the QR shows)
  std::string held_text_;   // system line that arrived while the QR was up; shown afterwards
  float look_left_ = 0, web_type_left_ = 0, web_think_left_ = 0;
  lv_timer_t* timer_ = nullptr;
  uint8_t* buf_ = nullptr;
  int64_t quiet_until_us_ = 0;  // esp_timer time; callers pass a duration, not a wall-clock deadline
  bool mono_ = false, sleeping_ = false, thinking_ = false, text_on_ = false, hidden_ = false;
  int state_ = 0, w_ = 0, h_ = 0;
  int64_t last_us_ = 0;
  std::string override_, shown_;
  float override_left_ = 0, talk_t_ = 0;
  float base_left_ = 0;   // seconds the reply's feeling stays the resting face
  float think_left_ = 0;  // a heard sentence with no answer: the thinking face gives up after this
};

}  // namespace lumi
