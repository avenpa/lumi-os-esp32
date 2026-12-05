// What this Lumi is built into: screen, sound, camera, battery, chips on the I2C buses, motors.
// Found at boot (board facts + I2C probing with chip-ID checks), sent with the OTA query ("body")
// and through MCP (self.body.*). Plain PWM servos cannot say they are there, so first setup moves
// each one and asks the owner which part moved (the server runs that talk; parts are kept in NVS).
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
  // The owner's limits for a part (device.avenpa's motor settings), for every motion of it, the face's gestures too:
  // the offset is cut to +-max, turned around when flip, then trim is added (the server's order). Kept in NVS.
  // limits: JSON text {"<part>": {"max": 10..90, "flip": bool, "trim": -30..30}, ...}, the whole set (a part left out, or {}:
  // back to no limit). false: not JSON. The same set again is not written again.
  bool SetLimits(const std::string& limits);
  void Stop();  // drop the motions waiting, cut the one running, and let every servo go limp (no PWM); the face's own
                // gestures rest until the owner moves something again (or 10 minutes)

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
  int64_t stopped_us_ = 0;  // Stop() at: no gestures of its own for a while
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
  mutable std::mutex parts_mu_;  // Servo::part: set from MCP (SetPart), read from the face's task (OnEmotion)
};

}  // namespace lumi
