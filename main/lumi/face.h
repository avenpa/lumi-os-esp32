// The screen when Lumi is the firmware: only the eyes on black (Lumi's signature). Words appear
// only when the owner must read them (Wi-Fi setup, the 6-digit code, an update, an error).
#pragma once
#include <lvgl.h>

#include <string>

#include "eyes.h"

namespace lumi {

class Face {
 public:
  Face(lv_obj_t* screen, int width, int height, bool mono, const lv_font_t* font);
  // The theme's text font changed (assets loaded a font): the old one is freed, so every label moves to the new one.
  void SetFont(const lv_font_t* font);
  ~Face();
  void Emotion(const char* name);                       // server / app emotion names
  void Message(const char* role, const char* content);  // system text shows, the rest only steers the eyes
  void Unsay(const char* content);  // the system text goes, if it is still this one (the start hint, after its seconds)
  void Resay(const char* was, const char* now);  // the system text becomes now, if it is still was (the start hint: a new name)
  void State(int device_state);
  void Sleep(bool on);
  // Setup screens: a white card with the QR (dark modules, phones read it on any screen), the small eyes
  // above it, one line to say what it is for and one quieter line (the Wi-Fi name, the code). Leaves
  // when setup is over (any state but starting, Wi-Fi setup, activating) or with an empty data.
  // False when the screen is too small to scan (under 48 px): the caller shows words instead.
  bool Qr(const char* data, const char* line1, const char* line2, const char* short1 = nullptr);  // short1: line1 for tiny screens
  // The web chat of the same Lumi (what: typing, thinking, reply, idle): eyes only, and only while the device is idle
  // (never over a conversation, the setup screens or an update). mood: an expression name for a reply.
  void Web(const std::string& what, const std::string& mood);
  // do not disturb for ms from now (0: off): the resting face is the sleepy one (a conversation, an alert or a reply still show theirs)
  void Quiet(int64_t ms);
  void Look(float x, float y);  // owner's phone: look there (-1..1) for a few seconds
  // Short notices in a small pill at the top, gone after ms: a line (connecting to Wi-Fi...) or a bar with its
  // number (volume). Progress keeps the bar up (an update) until it gets a negative value.
  void Notify(const char* text, int ms);
  void Level(int percent, int ms);
  void Progress(int percent);
  static Face* active;          // the one on this device (or nullptr)

 private:
  static void Tick(lv_timer_t* t);
  void Frame();
  void Show(const std::string& e);
  void QrHide();
  void Layout();  // where the eyes go: the whole screen, above the words, or above the QR card
  void Pill(bool bar);  // build the pill once; bar: the level bar shows, else just the line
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
  int qr_band_ = 0, qr_top_ = 0;        // eyes' band height above the card (0 = no eyes while the QR shows)
  std::string held_text_;   // a system line that came while the QR was up: shown after it
  float look_left_ = 0, web_type_left_ = 0, web_think_left_ = 0;
  lv_timer_t* timer_ = nullptr;
  uint8_t* buf_ = nullptr;
  int64_t quiet_until_us_ = 0;  // esp_timer time; the server says how long, not until when (its clock is local time)
  bool mono_ = false, sleeping_ = false, thinking_ = false, text_on_ = false, hidden_ = false;
  int state_ = 0, w_ = 0, h_ = 0;
  int64_t last_us_ = 0;
  std::string override_, shown_;
  float override_left_ = 0, talk_t_ = 0;
  float base_left_ = 0;   // seconds the reply's feeling stays the resting face (the robot's base is the day's mood; here it is one reply's)
  float think_left_ = 0;  // a heard sentence with no answer: the thinking face gives up after this
};

}  // namespace lumi
