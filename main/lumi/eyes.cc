// Port of emo-robot lumi/face/eyes.cpp (expressions, springs, blink, gaze, brain) with the cairo
// drawing replaced by a signed-distance renderer: every pixel's cover is computed from the shapes,
// so edges are anti-aliased at any scale and only the eyes' box is touched each frame.
#include "eyes.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace lumi {

static uint32_t g_rng = 0x9e3779b9u;
void seed(uint32_t s) { g_rng = s ? s : 1; }
static float rnd() {
  g_rng ^= g_rng << 13; g_rng ^= g_rng >> 17; g_rng ^= g_rng << 5;
  return (g_rng >> 8) * (1.0f / 16777216.0f);
}
static float lerp(float a, float b, float m) { return a + (b - a) * m; }
static float clamp01(float x) { return x < 0 ? 0 : x > 1 ? 1 : x; }
static constexpr float PI = 3.14159265f;

static float Expr::*const F[] = {&Expr::w, &Expr::h, &Expr::r, &Expr::lidTop, &Expr::tilt, &Expr::lidBot, &Expr::winkR,
                                 &Expr::shut, &Expr::sL, &Expr::sR, &Expr::gap, &Expr::y, &Expr::shake, &Expr::roll, &Expr::bounce};

static const char* const NAMES[] = {"neutral", "boot", "happy", "sad", "angry", "surprised", "sleepy", "sleep", "curious",
                                    "dizzy", "bored", "scared", "wink", "bliss", "listen", "think", "smile", "love", "excited",
                                    "laugh", "shy", "worried", "proud", "annoyed", "confused", "relieved", "cry", "determined",
                                    "yawn", "lookL", "lookR"};
bool isExpr(const std::string& n) {
  for (auto* s : NAMES) if (n == s) return true;
  return false;
}
Expr expr(const std::string& n) {  // same values as the robot (expressions.js + eyes.cpp)
  Expr e;
  if (n == "boot") { e.w = 90; e.gap = 30; e.h = 56; e.r = 1; }
  else if (n == "happy") { e.h = 66; e.lidBot = 0.52f; }
  else if (n == "sad") { e.lidTop = 0.25f; e.tilt = -0.3f; e.h = 72; e.y = 6; }
  else if (n == "angry") { e.lidTop = 0.18f; e.tilt = 0.3f; e.h = 76; e.w = 66; }
  else if (n == "surprised") { e.w = 74; e.h = 96; e.r = 0.9f; e.gap = 90; }
  else if (n == "sleepy") { e.lidTop = 0.5f; e.y = 6; }
  else if (n == "sleep") { e.lidTop = 0.93f; e.h = 70; e.y = 8; e.fx = "zzz"; }
  else if (n == "curious") { e.sL = 0.85f; e.sR = 1.25f; e.fx = "q"; }
  else if (n == "dizzy") e.fx = "dizzy";
  else if (n == "bored") { e.lidTop = 0.42f; e.h = 70; e.y = 4; }
  else if (n == "scared") { e.w = 58; e.h = 80; e.tilt = -0.14f; e.lidTop = 0.06f; e.shake = 1.4f; e.gap = 80; }
  else if (n == "wink") { e.winkR = 1; e.lidBot = 0.2f; }
  else if (n == "bliss") e.shut = 1;
  else if (n == "listen") { e.w = 70; e.h = 88; e.gap = 88; }
  else if (n == "think") { e.h = 74; e.sL = 0.96f; e.sR = 1.04f; e.roll = 1; e.fx = "dots"; }
  else if (n == "smile") { e.h = 70; e.lidBot = 0.28f; }
  else if (n == "love") { e.w = 68; e.h = 74; e.lidBot = 0.34f; e.y = 2; }
  else if (n == "excited") { e.w = 70; e.h = 90; e.r = 0.9f; e.gap = 90; e.lidBot = 0.12f; e.bounce = 1; }
  else if (n == "laugh") { e.h = 62; e.lidBot = 0.55f; e.bounce = 1.3f; }
  else if (n == "shy") { e.w = 60; e.h = 66; e.lidBot = 0.3f; e.y = 8; e.gap = 78; e.look = true; e.lx = 0.6f; e.ly = 0.75f; }
  else if (n == "worried") { e.lidTop = 0.2f; e.tilt = -0.4f; e.h = 78; e.y = 3; }
  else if (n == "proud") { e.w = 70; e.h = 72; e.lidTop = 0.32f; e.tilt = -0.12f; e.lidBot = 0.36f; e.y = -8; }
  else if (n == "annoyed") { e.lidTop = 0.5f; e.tilt = 0.05f; e.h = 72; e.look = true; e.lx = -0.75f; e.ly = 0.1f; }
  else if (n == "confused") { e.sL = 1.15f; e.sR = 0.82f; e.lidTop = 0.12f; e.look = true; e.lx = 0.45f; e.ly = -0.55f; }
  else if (n == "relieved") { e.lidTop = 0.22f; e.lidBot = 0.38f; e.y = 5; e.h = 74; }
  else if (n == "cry") { e.lidTop = 0.28f; e.tilt = -0.34f; e.lidBot = 0.14f; e.h = 70; e.y = 8; e.shake = 0.5f; }
  else if (n == "determined") { e.w = 70; e.h = 68; e.lidTop = 0.26f; e.tilt = 0.24f; }
  else if (n == "yawn") { e.w = 76; e.h = 34; e.r = 0.9f; e.y = 6; e.lidTop = 0.1f; }
  else if (n == "lookL" || n == "lookR") { e.look = true; e.lx = n == "lookL" ? -0.95f : 0.95f; e.ly = 0.1f; }
  return e;
}
static bool shapeFx(const std::string& f) { return f == "dizzy"; }

static void spring(float& x, float tgt, float& v, float k, float dt) {
  float a = k * (tgt - x) - 2 * std::sqrt(k) * v; v += a * dt; x += v * dt;
}

void Eyes::update(float dt) {
  dt = std::min(dt, 0.05f); t += dt; const Expr& T = tgt; bool asleep = T.fx == "zzz";
  if (T.fx != fx) {
    popShape = popShape || shapeFx(fx) || shapeFx(T.fx);
    if ((pop -= dt / 0.16f) <= 0) { pop = 0; fx = T.fx; }
  } else if ((pop += dt / 0.22f) >= 1) { pop = 1; popShape = false; }
  if (tgt.bounce > 0) tgt.bounce = std::max(0.0f, tgt.bounce - dt * 0.7f);
  if (T.roll) { rolled = true; gtx = std::sin(t * 0.8f) * 0.5f; gty = -0.85f; }
  else if (asleep) { gtx = std::sin(t / 47) * 0.6f; gty = std::sin(t / 71) * 0.4f; }
  else if (rolled) { rolled = false; gtx = gty = 0; nextGaze = 1.5f; }
  else if (T.look) { gtx = T.lx; gty = T.ly; nextGaze = 0.8f; }
  else if ((nextGaze -= dt) < 0) {
    nextGaze = 2 + rnd() * 3;
    bool home = rnd() < 0.4f; gtx = home ? 0 : (rnd() * 2 - 1) * 0.8f; gty = home ? 0 : (rnd() * 2 - 1) * 0.5f;
  }
  for (int n = (int)std::ceil(dt / 0.008f), i = 0; i < n; i++) {
    for (int k = 0; k < 15; k++) spring(p.*F[k], T.*F[k], vel[k], 110, dt / n);
    spring(gx, gtx, gvx, 200, dt / n); spring(gy, gty, gvy, 200, dt / n);
  }
  if (!asleep && blinkT < 0 && (nextBlink -= dt) < 0) { blinkT = 0; dbl = rnd() < 0.1f; }
  if (blinkT >= 0) {
    blinkT += dt; float c = 0.09f, o = 0.16f, u = blinkT < c ? blinkT / c : std::max(0.0f, 1 - (blinkT - c) / o);
    blink = u * u * (3 - 2 * u);
    if (blinkT > c + o) { blinkT = -1; blink = 0; nextBlink = dbl ? 0.12f : 3 + rnd() * 4; dbl = false; }
  }
}

// ---- renderer ----
void Box::add(const Box& b) {
  if (b.empty()) return;
  if (empty()) { *this = b; return; }
  x0 = std::min(x0, b.x0); y0 = std::min(y0, b.y0); x1 = std::max(x1, b.x1); y1 = std::max(y1, b.y1);
}
View View::fit(int W, int H) {
  View v; v.W = W; v.H = H;
  v.s = std::min(W / Eyes::W, H / Eyes::H);
  if (W >= 200 && H >= 200 && W / (float)H < 1.25f) v.s *= 1.15f;  // square/round screens: a little bigger
  v.ox = (W - Eyes::W * v.s) / 2; v.oy = (H - Eyes::H * v.s) / 2;
  return v;
}
void Target::setColor(uint8_t r, uint8_t g, uint8_t b) {
  for (int i = 0; i < 256; i++) {
    uint16_t c = (uint16_t)(((r * i / 255) >> 3) << 11 | ((g * i / 255) >> 2) << 5 | ((b * i / 255) >> 3));
    lut[i] = c;
  }
}

namespace {
struct Eye { int side; float w, h, cx, cy, x0, y0, wink, top, rad; };
struct Prim {
  enum K { EYE, STROKE, DISC } k;
  float bx0, by0, bx1, by1;  // logical box
  float a = 1;               // opacity
  int eye = 0;               // EYE: index
  int p0 = 0, pn = 0;        // STROKE: points
  float lw = 1;              // STROKE: width
  float cx = 0, cy = 0, r = 0;  // DISC
};
struct Scene {
  Eye e[2];
  bool lids = false;
  float tilt = 0, lidBot = 0;
  std::vector<Prim> prims;
  std::vector<float> pts;  // x,y pairs
  void stroke(const float* xy, int n, float lw, float a) {
    if (a <= 0.004f) return;
    Prim q{Prim::STROKE, 1e9f, 1e9f, -1e9f, -1e9f};
    q.a = a; q.lw = lw; q.p0 = (int)pts.size() / 2; q.pn = n;
    for (int i = 0; i < n; i++) {
      pts.push_back(xy[2 * i]); pts.push_back(xy[2 * i + 1]);
      q.bx0 = std::min(q.bx0, xy[2 * i]); q.bx1 = std::max(q.bx1, xy[2 * i]);
      q.by0 = std::min(q.by0, xy[2 * i + 1]); q.by1 = std::max(q.by1, xy[2 * i + 1]);
    }
    q.bx0 -= lw; q.by0 -= lw; q.bx1 += lw; q.by1 += lw;
    prims.push_back(q);
  }
  void disc(float cx, float cy, float r, float a) {
    if (a <= 0.004f) return;
    Prim q{Prim::DISC, cx - r - 1, cy - r - 1, cx + r + 1, cy + r + 1}; q.a = a; q.cx = cx; q.cy = cy; q.r = r;
    prims.push_back(q);
  }
};

inline float sdRoundRect(float px, float py, float hw, float hh, float r) {
  float qx = std::fabs(px) - hw + r, qy = std::fabs(py) - hh + r;
  float ox = std::max(qx, 0.0f), oy = std::max(qy, 0.0f);
  // the root only in the corners: along the straight sides one of ox, oy is 0 and sqrt(x*x) is exactly x
  return (ox > 0 && oy > 0 ? std::sqrt(ox * ox + oy * oy) : ox + oy) + std::min(std::max(qx, qy), 0.0f) - r;
}
inline float distSeg(float px, float py, float ax, float ay, float bx, float by) {
  float dx = bx - ax, dy = by - ay, l = dx * dx + dy * dy;
  float u = l > 0 ? clamp01(((px - ax) * dx + (py - ay) * dy) / l) : 0;
  float ex = ax + u * dx - px, ey = ay + u * dy - py;
  return std::sqrt(ex * ex + ey * ey);
}

// A lower-case z and a question mark as strokes (the robot fills Pretendard Bold outlines).
void glyphZ(Scene& sc, float px, float bx, float by, float a) {
  float xh = 0.55f * px, zw = 0.5f * px, lw = 0.15f * px;
  float p[] = {bx, by - xh, bx + zw, by - xh, bx, by, bx + zw, by};
  sc.stroke(p, 4, lw, a);
}
void glyphQ(Scene& sc, float px, float bx, float by, float a) {
  float cx = bx + 0.28f * px, cy = by - 0.52f * px, r = 0.19f * px, lw = 0.14f * px, p[40];
  int n = 0;
  for (int i = 0; i <= 14; i++) {  // from left, over the top, round to the right and down
    float ang = PI * (1.05f + 1.25f * i / 14.0f);
    p[n++] = cx + std::cos(ang) * r; p[n++] = cy + std::sin(ang) * r;
  }
  p[n++] = cx; p[n++] = by - 0.26f * px;
  sc.stroke(p, n / 2, lw, a);
  sc.disc(cx, by - 0.06f * px, lw * 0.62f, a);
}
}  // namespace

Box Eyes::render(Target& out, const View& v) {
  Scene sc;
  float breathe = 1 + std::sin(t * 1.4f) * 0.02f;
  float dx = std::sin(t * 0.3f) * 1.5f + sway, dy = std::cos(t * 0.23f) * 1.5f - bob - std::fabs(std::sin(t * 9)) * p.bounce * 4;
  float sh0 = p.shake ? std::sin(t * 60) * p.shake : 0, sh1 = p.shake ? std::cos(t * 47) * p.shake : 0;
  float ps = pop * pop * (3 - 2 * pop), shp = popShape ? ps : 1;
  for (int i = 0; i < 2; i++) {
    int side = i ? 1 : -1;
    float s = (side < 0 ? p.sL : p.sR) * (1 + 0.12f * swell) * shp;
    float w = p.w * s * (1 + 0.06f * talk), h = p.h * s * breathe * (1 - 0.3f * talk);
    float cx = W / 2 + side * p.gap / 2 + gx * 14 + dx + sh0, cy = H / 2 + p.y + gy * 10 + dy + sh1;
    sc.e[i] = {side, w, h, cx, cy, cx - w / 2, cy - h / 2, side > 0 ? p.winkR : 0, 0, 0};
  }
  if (shapeFx(fx)) {
    for (auto& e : sc.e) {
      float R = std::min(e.w, e.h) * 0.5f, rot = t * 6 * e.side, xy[200]; int n = 0;
      for (float a = 0; a < 6 * PI && n < 198; a += 0.2f) { float r = R * a / (6 * PI); xy[n++] = e.cx + std::cos(a + rot) * r; xy[n++] = e.cy + std::sin(a + rot) * r; }
      sc.stroke(xy, n / 2, 4, 1);
    }
  } else {
    sc.tilt = p.tilt; sc.lidBot = p.lidBot;
    float base = std::max(p.lidTop, p.shut);
    for (int i = 0; i < 2; i++) {
      Eye& e = sc.e[i];
      e.top = std::min(1.0f, base + (1 - base) * std::max(blink, e.wink));
      e.rad = p.r * std::min(e.w, e.h) / 2;
      if (e.top < 0.999f) {
        Prim q{Prim::EYE, e.x0 - 1, e.y0 - 1, e.x0 + e.w + 1, e.y0 + e.h + 1}; q.eye = i;
        sc.prims.push_back(q);
      }
    }
    for (auto& e : sc.e) {  // fully shut: one line, a wink curves down, a bliss ^ up
      float a = (std::max(e.wink, p.shut) - 0.75f) / 0.25f; if (a <= 0) continue;
      int dir = p.shut > e.wink ? -1 : 1;
      float x0 = e.cx - e.w * 0.3f, y0 = e.cy - dir * e.h * 0.05f, qx = e.cx, qy = e.cy + dir * e.h * 0.14f, x1 = e.cx + e.w * 0.3f, y1 = y0;
      float xy[26]; int n = 0;
      for (int k = 0; k <= 12; k++) { float u = k / 12.0f, m = 1 - u; xy[n++] = m * m * x0 + 2 * m * u * qx + u * u * x1; xy[n++] = m * m * y0 + 2 * m * u * qy + u * u * y1; }
      sc.stroke(xy, 13, e.h * 0.16f, std::min(1.0f, a));
    }
  }
  if (fx == "zzz") for (int i = 0; i < 3; i++) {
    float u = std::fmod(t * 0.35f + i / 3.0f, 1.0f);
    glyphZ(sc, 10 + u * 12, W * 0.72f + u * 20, H * 0.35f - u * 40, (1 - u) * ps);
  }
  if (fx == "q") glyphQ(sc, 26, W * 0.82f, H * 0.22f + std::sin(t * 4) * 3, ps);
  if (fx == "dots") for (int i = 0; i < 3; i++)
    sc.disc(W / 2 - 14 + i * 14, H / 2 + 58, 3.5f, ps * (0.25f + 0.75f * std::max(0.0f, std::sin(t * 4 - i * 0.9f))));

  // screen box of this frame, plus what the last one drew (to clear it)
  Box cur;
  for (auto& q : sc.prims) {
    Box b{(int)std::floor(v.ox + q.bx0 * v.s) - 1, (int)std::floor(v.oy + q.by0 * v.s) - 1, (int)std::ceil(v.ox + q.bx1 * v.s) + 2,
          (int)std::ceil(v.oy + q.by1 * v.s) + 2};
    cur.add(b);
  }
  Box dirty = cur; dirty.add(last_);
  dirty.x0 = std::max(dirty.x0, 0); dirty.y0 = std::max(dirty.y0, 0); dirty.x1 = std::min(dirty.x1, v.W); dirty.y1 = std::min(dirty.y1, v.H);
  last_ = cur;
  if (dirty.empty()) return dirty;

  const float is = 1 / v.s;  // logical units per pixel

  // Per-eye constants of this frame (the lid line, the lower lid's circle): once here instead of once a pixel.
  struct EyeK { float hw, hh, r, xl, yL, ddx, ddy, len, R, ccy; bool lid; };
  EyeK K[2];
  for (int i = 0; i < 2; i++) {
    const Eye& e = sc.e[i];
    EyeK& k = K[i];
    k.hw = e.w / 2; k.hh = e.h / 2; k.r = std::min(e.rad, std::min(e.w, e.h) / 2);
    k.lid = e.top > 0 || sc.lidBot > 0;
    float yo = e.y0 + e.top * e.h, yi = e.y0 + std::max(0.0f, e.top + sc.tilt) * e.h;
    float xr = e.x0 + e.w + 2; int inner = -e.side;
    k.xl = e.x0 - 2; k.yL = inner > 0 ? yo : yi;
    float yR = inner > 0 ? yi : yo;
    k.ddx = xr - k.xl; k.ddy = yR - k.yL; k.len = std::sqrt(k.ddx * k.ddx + k.ddy * k.ddy);
    k.R = e.w * 3; k.ccy = e.y0 + e.h - sc.lidBot * e.h + k.R;
  }
  // How much of eye i covers a logical point. margin (px): how much further the lower lid's circle has to stay away.
  auto eyeA = [&](int i, float lx, float ly, float margin) -> float {
    const Eye& e = sc.e[i];
    const EyeK& k = K[i];
    float a = clamp01(0.5f - sdRoundRect(lx - e.cx, ly - e.cy, k.hw, k.hh, k.r) * v.s);
    if (a > 0 && k.lid) {
      float above = -(k.ddx * (ly - k.yL) - k.ddy * (lx - k.xl)) / k.len;  // > 0: above the lid line
      a *= 1 - clamp01(0.5f + above * v.s);
      if (sc.lidBot > 0) {
        float ex = lx - e.cx, ey = ly - k.ccy;
        a *= 1 - clamp01(0.5f + margin + (k.R - std::sqrt(ex * ex + ey * ey)) * v.s);
      }
    }
    return a;
  };

  uint16_t full16 = out.lut[255];
  if (out.swap) full16 = (uint16_t)(full16 >> 8 | full16 << 8);
  const int rowBytes = out.rowBytes ? out.rowBytes : (out.stride + 7) / 8;
  auto put = [&](int y, int x, uint8_t c) {
    if (out.kind == Target::RGB565) { uint16_t px = out.lut[c]; ((uint16_t*)out.buf)[y * out.stride + x] = out.swap ? (uint16_t)(px >> 8 | px << 8) : px; }
    else if (out.kind == Target::GRAY8) ((uint8_t*)out.buf)[y * out.stride + x] = c;
    else { uint8_t* d1 = (uint8_t*)out.buf + y * rowBytes; uint8_t m = 0x80 >> (x & 7); if (c >= 110) d1[x >> 3] |= m; else d1[x >> 3] &= ~m; }
  };
  auto fill = [&](int y, int x0, int x1, bool on) {  // a run of fully lit or fully dark pixels
    if (out.kind == Target::RGB565) { uint16_t* d = (uint16_t*)out.buf + y * out.stride, px = on ? full16 : (out.swap ? (uint16_t)(out.lut[0] >> 8 | out.lut[0] << 8) : out.lut[0]); for (int x = x0; x < x1; x++) d[x] = px; }
    else if (out.kind == Target::GRAY8) memset((uint8_t*)out.buf + y * out.stride + x0, on ? 255 : 0, x1 - x0);
    else for (int x = x0; x < x1; x++) put(y, x, on ? 255 : 0);
  };

  // Most of an eye is solid. Tiles of TxT pixels whose four corner pixels are fully inside one eye are filled
  // without working out each pixel: an eye is the inside of a rounded rectangle under a straight lid line (both
  // convex, so all pixels between the corners are inside too) and outside the lower lid's big circle (not convex,
  // hence the 1 px margin: across a tile that circle bulges in by a small fraction of a pixel). Only the pixels
  // near an edge go through the per-pixel path, which gives the same values as before.
  constexpr int T = 8;
  const int ntx = (dirty.x1 - dirty.x0 + T - 1) / T;
  uint8_t solid[64];  // a 512 px wide dirty box at most
  const bool tiles = ntx <= (int)sizeof solid;
  std::vector<const Prim*> row;
  for (int ty = dirty.y0; ty < dirty.y1; ty += T) {
    const int ty1 = std::min(ty + T, dirty.y1);
    if (tiles) {
      const float lyA = (ty + 0.5f - v.oy) * is, lyB = (ty1 - 0.5f - v.oy) * is;
      for (int tx = 0; tx < ntx; tx++) {
        const int x0 = dirty.x0 + tx * T, x1 = std::min(x0 + T, dirty.x1);
        const float lxA = (x0 + 0.5f - v.ox) * is, lxB = (x1 - 0.5f - v.ox) * is;
        solid[tx] = 0;
        for (auto& q : sc.prims) {
          if (q.k != Prim::EYE || lxA < q.bx0 || lxB > q.bx1 || lyA < q.by0 || lyB > q.by1) continue;
          if (eyeA(q.eye, lxA, lyA, 1) == 1 && eyeA(q.eye, lxB, lyA, 1) == 1 && eyeA(q.eye, lxA, lyB, 1) == 1 &&
              eyeA(q.eye, lxB, lyB, 1) == 1) { solid[tx] = 1; break; }
        }
      }
    }
    for (int y = ty; y < ty1; y++) {
      const float ly = (y + 0.5f - v.oy) * is;
      row.clear();
      for (auto& q : sc.prims) if (ly >= q.by0 && ly <= q.by1) row.push_back(&q);
      if (row.empty()) { fill(y, dirty.x0, dirty.x1, false); continue; }
      for (int x = dirty.x0; x < dirty.x1;) {
        if (tiles && solid[(x - dirty.x0) / T]) {
          const int xe = std::min(dirty.x0 + ((x - dirty.x0) / T + 1) * T, dirty.x1);
          fill(y, x, xe, true);
          x = xe;
          continue;
        }
        float lx = (x + 0.5f - v.ox) * is, I = 0;
        for (const Prim* q : row) {
          if (lx < q->bx0 || lx > q->bx1) continue;
          float a = 0;
          if (q->k == Prim::EYE) {
            a = eyeA(q->eye, lx, ly, 0);
          } else if (q->k == Prim::STROKE) {
            float d = 1e9f; const float* P = &sc.pts[q->p0 * 2];
            for (int k = 0; k + 1 < q->pn; k++) d = std::min(d, distSeg(lx, ly, P[2 * k], P[2 * k + 1], P[2 * k + 2], P[2 * k + 3]));
            a = q->a * clamp01(0.5f - (d - q->lw / 2) * v.s);
          } else {
            float ex = lx - q->cx, ey = ly - q->cy;
            a = q->a * clamp01(0.5f - (std::sqrt(ex * ex + ey * ey) - q->r) * v.s);
          }
          I = I + a * (1 - I);
        }
        put(y, x, (uint8_t)(I * 255 + 0.5f));
        x++;
      }
    }
  }
  return dirty;
}

// ---- brain (brain.js) ----
static const float IDLE_SLEEPY = 120, IDLE_SLEEP = 300;
static float clamp1(float x) { return std::max(-1.0f, std::min(1.0f, x)); }
static const Clip C_SHAKE{2.5f, {{0, "dizzy"}}}, C_PET{2.2f, {{0, "relieved"}, {1.2f, "smile"}}},
    C_WAKE{2.4f, {{0, "surprised"}, {0.5f, "yawn"}, {1.3f, "smile"}}};
static const Clip* clipOf(const std::string& n) {
  if (n == "shake") return &C_SHAKE;
  if (n == "pet") return &C_PET;
  if (n == "wake") return &C_WAKE;
  return nullptr;
}
Brain::Brain(Eyes& y) : eyes(y), spontT(8 + rnd() * 12) {}
void Brain::play(const Clip& c) {
  if (&c != &own) own = c;
  clip = &own; ct = 0; si = 0;
}
void Brain::event(const std::string& name) {
  float dv = name == "pet" ? 0.4f : name == "shake" ? -0.3f : 0, de = name == "pet" ? 0.1f : name == "shake" ? 0.3f : 0;
  auto c = clipOf(name); if (!c) return;
  if (asleep()) { e = clamp1(e + 0.4f); idle = 0; play(C_WAKE); return; }
  v = clamp1(v + dv); e = clamp1(e + de); play(*c);
}
void Brain::tap() {
  taps = eyes.t - tapT < 2.5f ? taps + 1 : 1; tapT = eyes.t; idle = 0;
  if (asleep()) { e = clamp1(e + 0.4f); taps = 0; return play(C_WAKE); }
  if (taps >= 9) { v = clamp1(v - 0.15f); return play(Clip{2.6f, {{0, "angry"}, {1.2f, "annoyed"}}}); }
  if (taps >= 6) { v = clamp1(v - 0.05f); return play(Clip{1.8f, {{0, "annoyed"}}}); }
  if (taps >= 4) return play(Clip{1.6f, {{0, rnd() < 0.5f ? "confused" : "dizzy"}}});
  v = clamp1(v + 0.12f); e = clamp1(e + 0.05f);
  if (e < -0.4f && rnd() < 0.6f) return play(Clip{2.2f, {{0, "sleepy"}, {0.25f, "yawn"}, {1.2f, "sleepy"}}});
  static const std::pair<const char*, Clip> R[] = {
      {"giggle", {1.3f, {{0, "laugh"}}}}, {"shy", {1.9f, {{0, "shy"}}}}, {"surprise", {1.5f, {{0, "surprised"}, {0.35f, "smile"}}}},
      {"wink", {1.1f, {{0, "wink"}}}}, {"excited", {1.4f, {{0, "excited"}}}}, {"peek", {1.7f, {{0, "lookL"}, {0.45f, "lookR"}, {0.9f, "smile"}}}},
      {"love", {1.8f, {{0, "love"}}}}, {"proud", {1.4f, {{0, "proud"}}}}};
  std::vector<int> pool = {0, 1, 2, 3, 5, 4};
  if (v > 0.35f) { pool.push_back(6); pool.push_back(6); pool.push_back(7); }
  int k;
  do k = pool[(int)(rnd() * pool.size()) % pool.size()]; while (R[k].first == lastTap);
  lastTap = R[k].first; play(R[k].second);
}
void Brain::feel(const std::string& x) {
  static const struct { const char* n; float dv, de; } D[] = {
      {"happy", 0.2f, 0.05f}, {"smile", 0.12f, 0}, {"laugh", 0.25f, 0.1f}, {"love", 0.3f, 0.05f}, {"excited", 0.25f, 0.25f},
      {"proud", 0.2f, 0.1f}, {"relieved", 0.15f, -0.05f}, {"surprised", 0, 0.15f}, {"sad", -0.25f, -0.1f}, {"cry", -0.3f, -0.1f},
      {"worried", -0.15f, 0}, {"annoyed", -0.15f, 0.05f}, {"angry", -0.2f, 0.1f}, {"sleepy", 0, -0.2f}};
  for (auto& d : D) if (x == d.n) { v = clamp1(v + d.dv); e = clamp1(e + d.de); }
}
std::string Brain::mood() const {
  if (v < -0.55f && e > -0.3f) return "angry";
  if (e < -0.5f) return "sleepy";
  if (!base.empty() && isExpr(base) && std::fabs(v) < 0.5f) return base;
  if (v > 0.5f) return "smile";
  if (v < -0.5f) return "sad";
  if (v < -0.2f && e < 0) return "bored";
  return "neutral";
}
void Brain::update(float dt) {
  v -= v * std::min(1.0f, dt * 0.05f);
  e += ((night ? -0.6f : 0.2f) - e) * std::min(1.0f, dt * 0.03f);
  idle += dt;
  if (clip) {
    ct += dt; auto& s = clip->steps;
    while (si < s.size() && s[si].first <= ct) show(s[si++].second);
    if (ct >= clip->dur) clip = nullptr;
    return;
  }
  if ((spontT -= dt) < 0) {
    spontT = 14 + rnd() * 20;
    if (idle < IDLE_SLEEPY) {
      std::vector<Clip> l = {{1.8f, {{0, "curious"}}}, {2.6f, {{0, "lookL"}, {0.9f, "lookR"}, {1.8f, "neutral"}}}, {1.2f, {{0, "wink"}}}, {2.5f, {{0, "relieved"}}}};
      if (e < 0.1f) l.push_back({2.4f, {{0, "sleepy"}, {0.3f, "yawn"}, {1.3f, "sleepy"}}});
      if (v > 0.3f) { l.push_back({2, {{0, "smile"}}}); l.push_back({1.2f, {{0, "laugh"}}}); }
      if (v < -0.2f) l.push_back({2.4f, {{0, "bored"}}});
      play(l[(int)(rnd() * l.size()) % l.size()]);
      return;
    }
  }
  show(idle > IDLE_SLEEP ? "sleep" : idle > IDLE_SLEEPY ? "sleepy" : mood());
}

}  // namespace lumi
