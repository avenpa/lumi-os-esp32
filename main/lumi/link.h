// Control line to the user's phone while the device waits for its wake word: a small WebSocket kept open between
// conversations so the Lumi app can change the face, volume or motors, or make the device speak, at any time. Calls
// arrive as MCP and go to the same tools the voice server uses.
// It steps aside during a conversation (one TLS connection at a time, for boards without PSRAM); the server sends
// those calls over the voice channel instead. Stock xiaozhi firmware has no such line, so there the phone works
// only while a conversation is open.
#pragma once
#include <atomic>
#include <memory>
#include <mutex>
#include <string>

class WebSocket;
class McpServer;

namespace lumi {

class Link {
 public:
  static Link& Get();
  void Start();             // call after activation: needs the token and "lumi_ctl" from the OTA response
  void OnState(int state);  // every device state change (main task)
  static void AddTools(McpServer& mcp);  // self.face.show, self.face.look
  // A freshly installed firmware (OTA, rollback pending) stays unproven until the control line has connected once on it;
  // if it restarts before that, the bootloader rolls back. Returns true if validation is held back: the line will mark
  // the image valid, or a 3-minute timer will, so a server outage after an update cannot cause a rollback at the next power cut.
  bool HoldValid();
  // Reports what the device answers to (main task): "wake" {by, say, en, cn}. by: "mn-en"/"mn-cn" (a name model on
  // the device), "wakenet" (the fixed word of older assets) or "" (none). Sent after the hello once the audio engine
  // is up, and after a new name or language. en/cn: the phrases the server sent last (absent: Lumi's own).
  void SendWake();
  void WakeIdle();

 private:
  static void Entry(void* self);
  void Task();
  void Handle(const std::string& msg);  // main task
  std::string Hello();
  void SendVitals(bool force);  // main task: send state again with "bat" (0-100, boards with a battery) and "rssi" (dBm, Wi-Fi) when they changed
  bool Send(const std::string& s);
  void Drop();

  std::mutex mu_;
  std::shared_ptr<WebSocket> ws_;
  void* task_ = nullptr;
  volatile bool paused_ = false, alive_ = false;
  std::atomic<uint32_t> gen_{0};  // identifies the current socket, so a late close of an old one cannot end the new one
  volatile int state_ = 0;
  void MarkValid(const char* why);
  std::atomic<bool> hold_{false};
  volatile bool replaced_ = false;  // the current socket was closed with 4001 (another device holds this Client-Id)
  void* valid_timer_ = nullptr;
  volatile int64_t last_rx_us_ = 0;
  int64_t vitals_us_ = 0;             // when the last vitals check was requested (link task)
  int sent_bat_ = -1, sent_rssi_ = 0; // last values reported (main task); bat -1: none yet
  bool sent_rssi_valid_ = false;
  bool wake_pending_ = false;  // main task: a "wake" report waits for the audio engine
};

// Setup screens: shows the QR card on Lumi's face (display locked). False: no face, or the screen is too small.
bool ShowQr(const char* data, const char* line1, const char* line2, const char* short1 = nullptr);
void ShowQuiet(int64_t ms);       // do not disturb for ms (0: off): the resting face is the sleepy one
void ShowProgress(int percent);  // show an update's progress bar on the face; negative removes it
void Resay(const char* was, const char* now);  // the face's text becomes `now` if it is still `was`
void ShowLevel(int percent);     // show a level set remotely (volume, brightness) using the same bar as the device's own keys
// Korean firmware uses the Korean string, every other build the English one.
const char* Tr(const char* ko, const char* en);

}  // namespace lumi
