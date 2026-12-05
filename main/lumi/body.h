// Describes what this device is built from: screen, sound, camera, battery, I2C chips, motors.
// Detected at boot (board config plus I2C probing with chip-ID checks), sent with the OTA query ("body")
// and exposed through MCP (self.body.*). PWM servos cannot announce themselves, so setup moves each one
// and asks which part moved; the assignment is stored in NVS.
#pragma once
#include <cstdint>
#include <atomic>
#include <map>
#include <mutex>
#include <string>
#include <vector>

class McpServer;

namespace lumi {

struct Chip {
  int bus;
  uint8_t addr;
  std::string chip, kind;  // kind: audio, imu, touch, power, servo_driver, display, sensor, io, unknown
};

struct Servo {
  int id;            // 0.. = GPIO servos, 100+ch = PCA9685 channel
  int pin = -1;      // GPIO servos
  int ch = -1;       // PCA9685 channel
  std::string part;  // head_pan, head_tilt, arm_left, ... ("" = not known yet)
  int center = 90, min = 0, max = 180;
};

class Body {
 public:
  static Body& Get();
  void Detect();                    // once, after the board is up and before the network
  void AddTools(McpServer& mcp);    // self.body.*
  std::string Json() const;         // what goes into the OTA query and self.body.describe
  bool Wiggle(int id);
  bool SetPart(int id, const std::string& part);
  bool Move(const std::string& part, int angle, int ms);
  void Gesture(const std::string& name);  // nod, shake, tilt, up, down, happy (queued, non-blocking)
  void OnEmotion(const std::string& lumi_expr);
  bool HasParts() const;
  // Per-part motion limits, applied to every motion including the face's gestures: the offset is clamped to
  // +-max, inverted if flip, then trim is added. Stored in NVS.
  // limits is JSON: {"<part>": {"max": 10..90, "flip": bool, "trim": -30..30}, ...}. It replaces the whole set
  // (omitted parts and {} mean no limit). Returns false if the text is not JSON. Writing the same set again is a no-op.
  bool SetLimits(const std::string& limits);
  void Stop();  // drop queued motions, cut the running one, release every servo (no PWM); face gestures stay idle for 10 min

 private:
  Body() = default;
  void ProbeI2c();
  void SetupServos();
  void LoadParts();
  Servo* Find(int id);
  Servo* ByPart(const std::string& part);
  void Write(const Servo& s, float angle);
  bool Queue(std::vector<std::pair<int, std::pair<float, int>>> steps);  // (servo id, (angle offset, ms)); false: nothing queued (busy)
  void Release(const Servo& s);  // no pulse: the servo holds nothing
  struct Limit { int max = 90; bool flip = false; int trim = 0; };
  void LoadLimits();
  static std::map<std::string, Limit> ParseLimits(const std::string& js, bool* ok);
  static std::string LimitsJson(const std::map<std::string, Limit>& m);
  int64_t stopped_us_ = 0;  // time of the last Stop(); the face's own gestures are suppressed for a while after it
  float Limited(const Servo& s, float offset) const;
  std::map<std::string, Limit> limits_;  // by part, under parts_mu_
  std::atomic<uint32_t> stop_gen_{0};    // Stop() bumps it: the running motion ends at its next step
  static void Task(void* arg);

  std::vector<Chip> chips_;
  std::vector<Servo> servos_;
  int pca_bus_ = -1;
  uint8_t pca_addr_ = 0;
  bool detected_ = false, board_motors_ = false, auto_gestures_ = true;
  void* queue_ = nullptr;
  std::string last_emotion_;
  int64_t last_gesture_us_ = 0;
  mutable std::mutex parts_mu_;  // Servo::part is set from MCP (SetPart) and read from the face task (OnEmotion)
};

}  // namespace lumi
