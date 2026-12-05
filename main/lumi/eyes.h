// Lumi eyes for small screens: the robot's eye engine (emo-robot lumi/face/eyes.cpp, same numbers and
// order) with a tiny anti-aliased renderer instead of cairo. No ESP-IDF here, so the same file renders
// on the host for screenshots (host/render.cc).
#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace lumi {

struct Expr {
  float w = 64, h = 76, r = 0.8f, lidTop = 0, tilt = 0, lidBot = 0, winkR = 0, shut = 0, sL = 1, sR = 1, gap = 84, y = 0,
        shake = 0, roll = 0, bounce = 0, lx = 0, ly = 0;
  bool look = false;
  std::string fx;  // "", "zzz", "q", "dots", "dizzy"
};
bool isExpr(const std::string& n);
Expr expr(const std::string& n);
void seed(uint32_t s);

struct Box {
  int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
  bool empty() const { return x1 <= x0 || y1 <= y0; }
  void add(const Box& b);
};

// Where the 240x160 eye space lands on the screen.
struct View {
  int W = 240, H = 160;  // screen pixels
  float s = 1, ox = 0, oy = 0;
  static View fit(int W, int H);
};

// Pixel sink: intensity 0..255 of the eye colour over black, one row span at a time.
struct Target {
  enum Kind { RGB565, GRAY8, MONO1 } kind = RGB565;
  void* buf = nullptr;
  int stride = 0;           // pixels per row
  int rowBytes = 0;         // MONO1: bytes per row (0 = (stride + 7) / 8)
  bool swap = false;        // RGB565 byte swap
  uint16_t lut[256] = {};   // RGB565 shades of the eye colour
  void setColor(uint8_t r, uint8_t g, uint8_t b);
};

struct Eyes {
  static constexpr float W = 240, H = 160;
  float t = 0, blink = 0, nextBlink = 2, nextGaze = 1, blinkT = -1, pop = 1;
  float bob = 0, sway = 0, talk = 0, swell = 0;
  Expr p, tgt;
  float vel[15] = {};
  float gx = 0, gy = 0, gtx = 0, gty = 0, gvx = 0, gvy = 0;
  std::string fx;
  bool popShape = false, rolled = false, dbl = false;
  void set(const std::string& e) { tgt = expr(e); }
  void snap() { p = tgt; fx = tgt.fx; pop = 1; }
  void update(float dt);
  // Draws the frame, clearing what the last frame covered. Returns the changed screen box.
  Box render(Target& out, const View& v);

 private:
  Box last_;
};

struct Clip {
  float dur;
  std::vector<std::pair<float, std::string>> steps;
};

// Mood and idle life (brain.js): events and spoken feelings nudge mood (v) and energy (e);
// left alone it looks around, yawns, gets sleepy after 2 min and sleeps after 5.
struct Brain {
  explicit Brain(Eyes& y);
  Eyes& eyes;
  float v = 0, e = 0.2f, idle = 0, spontT, ct = 0, tapT = -10;
  int taps = 0;
  size_t si = 0;
  std::string shown, base, lastTap;
  const Clip* clip = nullptr;
  Clip own;  // storage for a clip made on the fly
  bool night = false;
  void event(const std::string& name);
  void tap();
  void feel(const std::string& x);
  void wake() { idle = 0; }
  std::string mood() const;
  void update(float dt);
  bool asleep() const { return shown == "sleep"; }
  void play(const Clip& c);
  void show(const std::string& n) {
    if (n != shown) { shown = n; eyes.set(n); }
  }
};

}  // namespace lumi
