#include "body.h"

#include <cJSON.h>
#include <driver/i2c_master.h>
#include <driver/ledc.h>
#include <esp_log.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/task.h>
#include <nvs.h>
#include <soc/soc_caps.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>

#include "audio_codec.h"
#include "board.h"
#include "display.h"
#include "mcp_server.h"
#include "settings.h"

#define TAG "LumiBody"

#ifndef CONFIG_LUMI_SERVO_GPIOS
#define CONFIG_LUMI_SERVO_GPIOS ""
#endif

namespace lumi {

static const char* const PARTS[] = {"head_pan", "head_tilt", "arm_left", "arm_right", "leg_left", "leg_right",
                                    "wheel_left", "wheel_right", "tail", "ears", "other", "none"};
static bool knownPart(const std::string& p) {
  for (auto* s : PARTS) if (p == s) return true;
  return false;
}

Body& Body::Get() {
  static Body b;
  return b;
}

// ---- I2C: who answers, and is it who the address says it might be ----
static bool readReg(i2c_master_bus_handle_t bus, uint8_t addr, uint8_t reg, uint8_t* out) {
  i2c_device_config_t cfg = {};
  cfg.dev_addr_length = I2C_ADDR_BIT_LEN_7;
  cfg.device_address = addr;
  cfg.scl_speed_hz = 100000;
  i2c_master_dev_handle_t dev = nullptr;
  if (i2c_master_bus_add_device(bus, &cfg, &dev) != ESP_OK) return false;
  bool ok = i2c_master_transmit_receive(dev, &reg, 1, out, 1, 50) == ESP_OK;
  i2c_master_bus_rm_device(dev);
  return ok;
}
static bool writeRegs(i2c_master_bus_handle_t bus, uint8_t addr, const uint8_t* data, size_t n) {
  i2c_device_config_t cfg = {};
  cfg.dev_addr_length = I2C_ADDR_BIT_LEN_7;
  cfg.device_address = addr;
  cfg.scl_speed_hz = 400000;
  i2c_master_dev_handle_t dev = nullptr;
  if (i2c_master_bus_add_device(bus, &cfg, &dev) != ESP_OK) return false;
  bool ok = i2c_master_transmit(dev, data, n, 50) == ESP_OK;
  i2c_master_bus_rm_device(dev);
  return ok;
}

static Chip identify(i2c_master_bus_handle_t bus, int port, uint8_t a) {
  Chip c{port, a, "", "unknown"};
  uint8_t v = 0, w = 0;
  auto r = [&](uint8_t reg, uint8_t& out) { return readReg(bus, a, reg, &out); };
  if ((a == 0x18 || a == 0x19) && r(0xFD, v) && v == 0x83) { c.chip = "ES8311"; c.kind = "audio"; }
  else if ((a == 0x10 || a == 0x11) ) { c.chip = "ES8388?"; c.kind = "audio"; }
  else if (a >= 0x40 && a <= 0x43 && r(0xFD, v) && v == 0x72) { c.chip = "ES7210"; c.kind = "audio"; }
  // PCA9685: MODE2's top bits are 0, the prescaler is at least 3 and the all-call address register holds its 0xE0 (0x70 << 1);
  // nothing here writes it. Without that last one, other chips at 0x40-0x47 that answer small numbers (INA219, HTU21,
  // HDC1080...) passed, and the setup then wrote the PCA's registers into them and listed 16 servos that were not there.
  else if (a >= 0x40 && a <= 0x47 && r(0x01, v) && (v & 0xE0) == 0 && r(0xFE, w) && w >= 3 && r(0x05, v) && v == 0xE0) { c.chip = "PCA9685"; c.kind = "servo_driver"; }
  else if ((a == 0x68 || a == 0x69) && r(0x75, v) && (v == 0x68 || v == 0x70 || v == 0x71 || v == 0x19)) {
    c.chip = v == 0x19 ? "MPU6886" : v == 0x68 ? "MPU6050" : "MPU6500"; c.kind = "imu";
  } else if ((a == 0x68 || a == 0x69) && r(0x00, v) && v == 0x24) { c.chip = "BMI270"; c.kind = "imu"; }
  else if ((a == 0x6A || a == 0x6B) && r(0x00, v) && v == 0x05) { c.chip = "QMI8658"; c.kind = "imu"; }
  else if ((a == 0x6A || a == 0x6B) && r(0x0F, v) && (v == 0x69 || v == 0x6A || v == 0x6C)) { c.chip = "LSM6DS"; c.kind = "imu"; }
  else if (a == 0x34 && r(0x03, v) && (v == 0x4A || v == 0x03)) { c.chip = v == 0x4A ? "AXP2101" : "AXP192"; c.kind = "power"; }
  else if (a == 0x36) { c.chip = "MAX17048?"; c.kind = "power"; }
  else if (a == 0x15 && r(0xA7, v) && v >= 0xB4 && v <= 0xB6) { c.chip = "CST816"; c.kind = "touch"; }
  else if (a == 0x38 && r(0xA3, v) && (v == 0x36 || v == 0x64 || v == 0x06)) { c.chip = "FT6x36"; c.kind = "touch"; }
  else if (a == 0x5D || a == 0x14) { c.chip = "GT911?"; c.kind = "touch"; }
  else if (a == 0x5A) { c.chip = "MPR121?"; c.kind = "touch"; }
  else if (a == 0x3C || a == 0x3D) { c.chip = "SSD1306/SH1106"; c.kind = "display"; }
  else if (a == 0x29 && r(0xC0, v) && v == 0xEE) { c.chip = "VL53L0X"; c.kind = "distance"; }
  else if ((a == 0x76 || a == 0x77) && r(0xD0, v) && (v == 0x58 || v == 0x60)) { c.chip = v == 0x60 ? "BME280" : "BMP280"; c.kind = "sensor"; }
  else if (a == 0x44 || a == 0x45) { c.chip = "SHT3x?"; c.kind = "sensor"; }
  else if (a == 0x23) { c.chip = "BH1750?"; c.kind = "sensor"; }
  else if (a == 0x51) { c.chip = "PCF8563?"; c.kind = "clock"; }
  else if (a >= 0x20 && a <= 0x27) { c.chip = "IO expander?"; c.kind = "io"; }
  else if (a == 0x30 || a == 0x21) { c.chip = "camera?"; c.kind = "camera"; }
  return c;
}

void Body::ProbeI2c() {
  for (int port = 0; port < (int)SOC_HP_I2C_NUM; port++) {
    i2c_master_bus_handle_t bus = nullptr;
    if (i2c_master_get_bus_handle((i2c_port_num_t)port, &bus) != ESP_OK || !bus) continue;
    for (uint8_t a = 0x08; a <= 0x77; a++) {
      if (i2c_master_probe(bus, a, 20) != ESP_OK) continue;
      Chip c = identify(bus, port, a);
      ESP_LOGI(TAG, "i2c%d 0x%02x %s (%s)", port, a, c.chip.c_str(), c.kind.c_str());
      if (c.kind == "servo_driver" && pca_bus_ < 0) { pca_bus_ = port; pca_addr_ = a; }
      chips_.push_back(c);
    }
  }
}

// ---- servos ----
static constexpr ledc_timer_t SERVO_TIMER = LEDC_TIMER_3;
static constexpr int SERVO_CH0 = 2;  // channel 0/1 are often the backlight

void Body::SetupServos() {
  // GPIO servos the maker listed (menuconfig: Lumi -> servo GPIOs, e.g. "38,39")
  std::string list = CONFIG_LUMI_SERVO_GPIOS;
  int n = 0;
  for (size_t i = 0; i < list.size();) {
    size_t j = list.find(',', i); if (j == std::string::npos) j = list.size();
    int pin = atoi(list.substr(i, j - i).c_str()); i = j + 1;
    if (pin <= 0) continue;
    if (n == 0) {
      ledc_timer_config_t t = {};
      t.speed_mode = LEDC_LOW_SPEED_MODE; t.duty_resolution = LEDC_TIMER_14_BIT; t.timer_num = SERVO_TIMER; t.freq_hz = 50; t.clk_cfg = LEDC_AUTO_CLK;
      if (ledc_timer_config(&t) != ESP_OK) return;
    }
    ledc_channel_config_t c = {};
    c.gpio_num = pin; c.speed_mode = LEDC_LOW_SPEED_MODE; c.channel = (ledc_channel_t)(SERVO_CH0 + n); c.timer_sel = SERVO_TIMER; c.duty = 0;
    if (ledc_channel_config(&c) != ESP_OK) continue;
    Servo s; s.id = n; s.pin = pin;
    servos_.push_back(s); n++;
  }
  if (pca_bus_ >= 0) {  // 50 Hz: prescale = 25 MHz / (4096 * 50) - 1 = 121
    i2c_master_bus_handle_t bus = nullptr;
    if (i2c_master_get_bus_handle((i2c_port_num_t)pca_bus_, &bus) == ESP_OK) {
      uint8_t sleep[] = {0x00, 0x10}, pre[] = {0xFE, 121}, wake[] = {0x00, 0x20}, restart[] = {0x00, 0xA0};
      writeRegs(bus, pca_addr_, sleep, 2); writeRegs(bus, pca_addr_, pre, 2); writeRegs(bus, pca_addr_, wake, 2);
      vTaskDelay(pdMS_TO_TICKS(2)); writeRegs(bus, pca_addr_, restart, 2);
      for (int ch = 0; ch < 16; ch++) { Servo s; s.id = 100 + ch; s.ch = ch; servos_.push_back(s); }
    }
  }
}

void Body::LoadParts() {
  Settings st("lumi_body", false);
  auto_gestures_ = st.GetBool("gestures", true);
  for (auto& s : servos_) {
    s.part = st.GetString("p" + std::to_string(s.id));
    s.center = st.GetInt("c" + std::to_string(s.id), 90);
  }
}

Servo* Body::Find(int id) {
  for (auto& s : servos_) if (s.id == id) return &s;
  return nullptr;
}
Servo* Body::ByPart(const std::string& part) {
  std::lock_guard<std::mutex> g(parts_mu_);
  for (auto& s : servos_) if (s.part == part) return &s;
  return nullptr;
}
bool Body::HasParts() const {
  std::lock_guard<std::mutex> g(parts_mu_);
  for (auto& s : servos_) if (!s.part.empty() && s.part != "none") return true;
  return false;
}

void Body::Write(const Servo& s, float angle) {
  angle = std::max((float)s.min, std::min((float)s.max, angle));
  float us = 500 + angle / 180.0f * 2000;
  if (s.pin >= 0) {
    uint32_t duty = (uint32_t)(us * (1 << 14) / 20000);
    ledc_set_duty(LEDC_LOW_SPEED_MODE, (ledc_channel_t)(SERVO_CH0 + s.id), duty);
    ledc_update_duty(LEDC_LOW_SPEED_MODE, (ledc_channel_t)(SERVO_CH0 + s.id));
  } else if (s.ch >= 0 && pca_bus_ >= 0) {
    i2c_master_bus_handle_t bus = nullptr;
    if (i2c_master_get_bus_handle((i2c_port_num_t)pca_bus_, &bus) != ESP_OK) return;
    uint16_t off = (uint16_t)(us * 4096 / 20000);
    uint8_t b[] = {(uint8_t)(0x06 + 4 * s.ch), 0, 0, (uint8_t)(off & 0xFF), (uint8_t)(off >> 8)};
    writeRegs(bus, pca_addr_, b, sizeof b);
  }
}

// One motion = up to 16 steps; the task glides each servo there in 20 ms steps.
struct Motion {
  int n;
  struct { int id; float angle; int ms; } s[16];
};
void Body::Task(void* arg) {
  auto* self = (Body*)arg;
  float now[132];
  for (auto& x : now) x = -1;
  Motion m;
  while (xQueueReceive((QueueHandle_t)self->queue_, &m, portMAX_DELAY) == pdTRUE) {
    if (m.n < 0) {  // Stop(): every servo limp
      for (auto& s : self->servos_) self->Release(s);
      continue;
    }
    const uint32_t gen = self->stop_gen_;
    for (int i = 0; i < m.n && gen == self->stop_gen_; i++) {
      Servo* sv = self->Find(m.s[i].id);
      if (!sv) continue;
      int k = sv->id >= 100 ? 16 + sv->id - 100 : sv->id;
      float from = now[k] < 0 ? sv->center : now[k], to = m.s[i].angle;
      int steps = std::max(1, m.s[i].ms / 20);
      for (int j = 1; j <= steps && gen == self->stop_gen_; j++) {
        float u = (float)j / steps, e = u * u * (3 - 2 * u);
        self->Write(*sv, from + (to - from) * e);
        vTaskDelay(pdMS_TO_TICKS(20));
      }
      if (gen == self->stop_gen_) now[k] = to;
      else now[k] = from + (to - from) * 0.5f;  // cut on the way: about there (the next move glides from near where it stopped)
    }
  }
}
bool Body::Queue(std::vector<std::pair<int, std::pair<float, int>>> steps) {
  if (!queue_) return false;
  Motion m{};
  for (auto& st : steps) {
    if (m.n >= 16) break;
    Servo* sv = Find(st.first);
    if (!sv) continue;
    m.s[m.n++] = {st.first, sv->center + Limited(*sv, st.second.first), st.second.second};
  }
  return m.n && xQueueSend((QueueHandle_t)queue_, &m, 0) == pdTRUE;  // a full queue (4 motions waiting) drops it: say so
}

float Body::Limited(const Servo& s, float offset) const {
  std::lock_guard<std::mutex> g(parts_mu_);
  auto it = s.part.empty() ? limits_.end() : limits_.find(s.part);
  if (it == limits_.end()) return offset;
  const Limit& l = it->second;
  offset = std::clamp(offset, (float)-l.max, (float)l.max);
  if (l.flip) offset = -offset;
  return offset + l.trim;
}

std::map<std::string, Body::Limit> Body::ParseLimits(const std::string& js, bool* ok) {
  std::map<std::string, Limit> out;
  cJSON* root = js.empty() ? nullptr : cJSON_Parse(js.c_str());
  if (ok) *ok = cJSON_IsObject(root);
  if (!cJSON_IsObject(root)) { cJSON_Delete(root); return out; }
  for (cJSON* p = root->child; p; p = p->next) {
    if (!p->string || !knownPart(p->string) || !strcmp(p->string, "none") || !cJSON_IsObject(p)) continue;
    cJSON *mx = cJSON_GetObjectItem(p, "max"), *fl = cJSON_GetObjectItem(p, "flip"), *tr = cJSON_GetObjectItem(p, "trim");
    Limit l;
    if (cJSON_IsNumber(mx)) l.max = std::clamp(mx->valueint, 10, 90);
    l.flip = cJSON_IsTrue(fl);
    if (cJSON_IsNumber(tr)) l.trim = std::clamp(tr->valueint, -30, 30);
    out[p->string] = l;
  }
  cJSON_Delete(root);
  return out;
}

std::string Body::LimitsJson(const std::map<std::string, Limit>& m) {
  cJSON* root = cJSON_CreateObject();
  for (auto& [name, l] : m) {
    cJSON* o = cJSON_AddObjectToObject(root, name.c_str());
    cJSON_AddNumberToObject(o, "max", l.max);
    cJSON_AddBoolToObject(o, "flip", l.flip);
    cJSON_AddNumberToObject(o, "trim", l.trim);
  }
  char* t = cJSON_PrintUnformatted(root);
  std::string js = t ? t : "{}";
  cJSON_free(t);
  cJSON_Delete(root);
  return js;
}

void Body::LoadLimits() {
  Settings st("lumi_body", false);
  auto m = ParseLimits(st.GetString("limits"), nullptr);
  std::lock_guard<std::mutex> g(parts_mu_);
  limits_ = std::move(m);
}

bool Body::SetLimits(const std::string& limits) {
  bool ok = false;
  auto m = ParseLimits(limits, &ok);
  if (!ok) return false;
  const std::string js = LimitsJson(m);
  {
    std::lock_guard<std::mutex> g(parts_mu_);
    if (LimitsJson(limits_) == js) return true;  // sent again at every hello: nothing to write
    limits_ = std::move(m);
  }
  ESP_LOGI(TAG, "limits %s", js.c_str());
  nvs_handle_t h;  // not Settings::SetString (it aborts on a full NVS)
  if (nvs_open("lumi_body", NVS_READWRITE, &h) != ESP_OK) return false;
  bool saved = nvs_set_str(h, "limits", js.c_str()) == ESP_OK && nvs_commit(h) == ESP_OK;
  nvs_close(h);
  return saved;
}

void Body::Release(const Servo& s) {
  if (s.pin >= 0) {
    ledc_set_duty(LEDC_LOW_SPEED_MODE, (ledc_channel_t)(SERVO_CH0 + s.id), 0);
    ledc_update_duty(LEDC_LOW_SPEED_MODE, (ledc_channel_t)(SERVO_CH0 + s.id));
  } else if (s.ch >= 0 && pca_bus_ >= 0) {
    i2c_master_bus_handle_t bus = nullptr;
    if (i2c_master_get_bus_handle((i2c_port_num_t)pca_bus_, &bus) != ESP_OK) return;
    uint8_t b[] = {(uint8_t)(0x06 + 4 * s.ch), 0, 0, 0, 0x10};  // LEDn_OFF_H bit 4: full off
    writeRegs(bus, pca_addr_, b, sizeof b);
  }
}

void Body::Stop() {
  if (!queue_) return;
  stopped_us_ = esp_timer_get_time();
  stop_gen_++;
  xQueueReset((QueueHandle_t)queue_);
  Motion m{};
  m.n = -1;
  xQueueSendToFront((QueueHandle_t)queue_, &m, pdMS_TO_TICKS(100));
}

bool Body::Wiggle(int id) {
  if (!Find(id)) return false;
  stopped_us_ = 0;  // the owner moves it: gestures may come back
  return Queue({{id, {20, 250}}, {id, {-20, 400}}, {id, {20, 400}}, {id, {0, 250}}});
}
bool Body::SetPart(int id, const std::string& part) {
  Servo* s = Find(id);
  if (!s || !knownPart(part)) return false;
  { std::lock_guard<std::mutex> g(parts_mu_); s->part = part == "none" ? "none" : part; }
  // Not Settings::SetString: it aborts (ESP_ERROR_CHECK) when the NVS is full or would not open, which turned a model's
  // tool call into a restart. The part stays known until the next restart either way.
  nvs_handle_t h;
  if (nvs_open("lumi_body", NVS_READWRITE, &h) != ESP_OK) return false;
  bool ok = nvs_set_str(h, ("p" + std::to_string(id)).c_str(), s->part.c_str()) == ESP_OK && nvs_commit(h) == ESP_OK;
  nvs_close(h);
  if (!ok) ESP_LOGW(TAG, "servo %d: could not save part %s", id, s->part.c_str());
  return ok;
}
bool Body::Move(const std::string& part, int angle, int ms) {
  // "" is every servo nobody has named yet and "none" one with nothing on it: a model sending part="" moved one of those
  if (part.empty() || part == "none" || !knownPart(part)) return false;
  Servo* s = ByPart(part);
  if (!s) return false;
  stopped_us_ = 0;
  return Queue({{s->id, {(float)std::max(-90, std::min(90, angle)), std::max(60, std::min(3000, ms))}}});
}
void Body::Gesture(const std::string& g) {
  Servo *tilt = ByPart("head_tilt"), *pan = ByPart("head_pan"), *al = ByPart("arm_left"), *ar = ByPart("arm_right");
  std::vector<std::pair<int, std::pair<float, int>>> q;
  if (g == "nod" && tilt) q = {{tilt->id, {14, 220}}, {tilt->id, {-4, 220}}, {tilt->id, {10, 200}}, {tilt->id, {0, 260}}};
  else if (g == "shake" && pan) q = {{pan->id, {18, 220}}, {pan->id, {-18, 360}}, {pan->id, {10, 300}}, {pan->id, {0, 240}}};
  else if (g == "tilt" && (pan || tilt)) { if (pan) q.push_back({pan->id, {12, 300}}); if (tilt) q.push_back({tilt->id, {-8, 300}}); if (pan) q.push_back({pan->id, {0, 600}}); if (tilt) q.push_back({tilt->id, {0, 400}}); }
  else if (g == "up" && tilt) q = {{tilt->id, {-16, 250}}, {tilt->id, {0, 900}}};
  else if (g == "down" && tilt) q = {{tilt->id, {18, 600}}, {tilt->id, {0, 1400}}};
  else if (g == "happy") {
    if (al || ar) { for (int i = 0; i < 2; i++) { if (al) q.push_back({al->id, {40, 220}}); if (ar) q.push_back({ar->id, {-40, 220}}); if (al) q.push_back({al->id, {0, 220}}); if (ar) q.push_back({ar->id, {0, 220}}); } }
    else if (tilt) q = {{tilt->id, {10, 180}}, {tilt->id, {0, 180}}, {tilt->id, {10, 180}}, {tilt->id, {0, 200}}};
  }
  if (!q.empty()) Queue(q);
}
void Body::OnEmotion(const std::string& e) {
  if (!auto_gestures_ || board_motors_ || !HasParts()) return;
  // after "stop everything" its own gestures rest until the owner moves something again, or 10 minutes (as the server does)
  if (stopped_us_ && esp_timer_get_time() - stopped_us_ < 600LL * 1000000) return;
  // The same feeling again moves again, just not within a few seconds (it used to never move again: every
  // happy reply after the first one stayed still until a different emotion came).
  int64_t now = esp_timer_get_time();
  if (e == last_emotion_ && now - last_gesture_us_ < 4000000) return;
  last_emotion_ = e;
  last_gesture_us_ = now;
  if (e == "happy" || e == "laugh" || e == "excited" || e == "love") Gesture("happy");
  else if (e == "sad" || e == "cry") Gesture("down");
  else if (e == "surprised" || e == "scared") Gesture("up");
  else if (e == "curious" || e == "confused") Gesture("tilt");
}

void Body::Detect() {
  if (detected_) return;
  detected_ = true;
  ProbeI2c();
#if defined(CONFIG_BOARD_TYPE_OTTO_ROBOT) || defined(CONFIG_BOARD_TYPE_ELECTRON_BOT) || defined(CONFIG_BOARD_TYPE_ESP_SPARKBOT) || defined(CONFIG_BOARD_TYPE_EDA_ROBOT_PRO)
  board_motors_ = true;  // the board drives its own motors and has its own MCP tools for them
#endif
  SetupServos();
  LoadParts();
  LoadLimits();
  if (!servos_.empty()) {
    queue_ = xQueueCreate(4, sizeof(Motion));
    xTaskCreate(Task, "lumi_body", 4096, this, 3, nullptr);  // a Motion, 132 floats and the I2C driver below
  }
  ESP_LOGI(TAG, "body: %d chips, %d servos%s", (int)chips_.size(), (int)servos_.size(), board_motors_ ? ", board motors" : "");
}

std::string Body::Json() const {
  auto& board = Board::GetInstance();
  cJSON* j = cJSON_CreateObject();
  cJSON_AddNumberToObject(j, "v", 1);
  cJSON_AddStringToObject(j, "board", BOARD_NAME);
  if (auto d = board.GetDisplay(); d && d->width() > 0) {
    cJSON* s = cJSON_AddObjectToObject(j, "screen");
    cJSON_AddNumberToObject(s, "w", d->width());
    cJSON_AddNumberToObject(s, "h", d->height());
    cJSON_AddBoolToObject(s, "mono", d->IsMonochrome());
  }
  if (auto c = board.GetAudioCodec()) {
    cJSON* a = cJSON_AddObjectToObject(j, "audio");
    cJSON_AddNumberToObject(a, "in_hz", c->input_sample_rate());
    cJSON_AddNumberToObject(a, "out_hz", c->output_sample_rate());
  }
  cJSON_AddBoolToObject(j, "camera", board.GetCamera() != nullptr);
  cJSON_AddBoolToObject(j, "backlight", board.GetBacklight() != nullptr);
  int level = 0; bool charging = false, discharging = false;
  if (board.GetBatteryLevel(level, charging, discharging)) {
    cJSON* b = cJSON_AddObjectToObject(j, "battery");
    cJSON_AddNumberToObject(b, "level", level);
    cJSON_AddBoolToObject(b, "charging", charging);
  }
  cJSON* chips = cJSON_AddArrayToObject(j, "chips");
  for (auto& c : chips_) {
    cJSON* o = cJSON_CreateObject();
    char addr[8]; snprintf(addr, sizeof addr, "0x%02x", c.addr);
    cJSON_AddNumberToObject(o, "bus", c.bus);
    cJSON_AddStringToObject(o, "addr", addr);
    cJSON_AddStringToObject(o, "chip", c.chip.c_str());
    cJSON_AddStringToObject(o, "kind", c.kind.c_str());
    cJSON_AddItemToArray(chips, o);
  }
  cJSON* sv = cJSON_AddArrayToObject(j, "servos");
  for (auto& s : servos_) {
    cJSON* o = cJSON_CreateObject();
    cJSON_AddNumberToObject(o, "id", s.id);
    cJSON_AddStringToObject(o, "via", s.pin >= 0 ? "gpio" : "pca9685");
    if (s.pin >= 0) cJSON_AddNumberToObject(o, "pin", s.pin); else cJSON_AddNumberToObject(o, "ch", s.ch);
    { std::lock_guard<std::mutex> g(parts_mu_); cJSON_AddStringToObject(o, "part", s.part.c_str()); }
    cJSON_AddItemToArray(sv, o);
  }
  {
    std::lock_guard<std::mutex> g(parts_mu_);
    if (!limits_.empty()) {
      cJSON* lim = cJSON_AddObjectToObject(j, "limits");
      for (auto& [name, l] : limits_) {
        cJSON* o = cJSON_AddObjectToObject(lim, name.c_str());
        cJSON_AddNumberToObject(o, "max", l.max);
        cJSON_AddBoolToObject(o, "flip", l.flip);
        cJSON_AddNumberToObject(o, "trim", l.trim);
      }
    }
  }
  cJSON_AddBoolToObject(j, "board_motors", board_motors_);
  char* txt = cJSON_PrintUnformatted(j);
  std::string out = txt ? txt : "{}";
  cJSON_free(txt);
  cJSON_Delete(j);
  return out;
}

void Body::AddTools(McpServer& mcp) {
  mcp.AddTool("self.body.describe",
              "What this robot is built into: screen size, audio, camera, battery, chips found on I2C, and its "
              "servo motors with the body part each one moves (empty part = not known yet).",
              PropertyList(), [this](const PropertyList&) -> ReturnValue { return Json(); });
  if (servos_.empty()) return;
  mcp.AddTool("self.body.wiggle",
              "Move one servo a little back and forth so the owner can say which part of the body moved. Used in "
              "first setup.",
              PropertyList({Property("servo", kPropertyTypeInteger, 0, 115)}),
              [this](const PropertyList& p) -> ReturnValue { return Wiggle(p["servo"].value<int>()); });
  mcp.AddTool("self.body.set_part",
              "Remember which body part a servo moves. part: head_pan, head_tilt, arm_left, arm_right, leg_left, "
              "leg_right, wheel_left, wheel_right, tail, ears, other, none (none = nothing is attached).",
              PropertyList({Property("servo", kPropertyTypeInteger, 0, 115), Property("part", kPropertyTypeString)}),
              [this](const PropertyList& p) -> ReturnValue {
                return SetPart(p["servo"].value<int>(), p["part"].value<std::string>());
              });
  mcp.AddTool("self.body.move", "Move a body part to an angle from its rest position (-90..90 degrees) over ms.",
              PropertyList({Property("part", kPropertyTypeString), Property("angle", kPropertyTypeInteger, -90, 90),
                            Property("ms", kPropertyTypeInteger, 400, 60, 3000)}),
              [this](const PropertyList& p) -> ReturnValue {
                return Move(p["part"].value<std::string>(), p["angle"].value<int>(), p["ms"].value<int>());
              });
  mcp.AddTool("self.body.gesture", "Play a body gesture: nod, shake, tilt, up, down, happy.",
              PropertyList({Property("name", kPropertyTypeString)}),
              [this](const PropertyList& p) -> ReturnValue { Gesture(p["name"].value<std::string>()); return true; });
  // The owner's settings (device.avenpa). Listed in tools/list (the server offers only listed tools to the page and
  // decides which reach the model), so not user-only tools (those are left out of the list).
  mcp.AddTool("self.body.set_limits",
                      "The owner's limits for the body parts, for every motion (the face's own gestures too). limits: JSON "
                      "text {\"<part>\": {\"max\": 10..90, \"flip\": bool, \"trim\": -30..30}}, the whole set: a part "
                      "left out has no limit, {} clears all. Each offset from rest is cut to +-max, reversed when flip, then "
                      "trim is added. Kept across restarts.",
                      PropertyList({Property("limits", kPropertyTypeString)}),
                      [this](const PropertyList& p) -> ReturnValue { return SetLimits(p["limits"].value<std::string>()); });
  mcp.AddTool("self.body.stop", "Stop every motion now (the running one and the ones waiting) and let all servos go limp.",
                      PropertyList(), [this](const PropertyList&) -> ReturnValue { Stop(); return true; });
}

}  // namespace lumi
