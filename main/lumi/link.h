// Lumi's line to the owner's phone while the device waits for its wake word: a small WebSocket that stays
// open between conversations, so the Lumi app can change the face, the volume or the motors, or make it
// speak, at any time. Calls come in as MCP, to the same tools the voice server uses.
// It steps aside during a conversation (one TLS connection at a time, for boards without PSRAM); the
// server sends those calls over the voice channel instead. Stock xiaozhi firmware has no such line, so
// there the phone works only while a conversation is open.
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
  void Start();             // after activation: needs the token and "lumi_ctl" from the OTA answer
  void OnState(int state);  // every device state change (main task)
  static void AddTools(McpServer& mcp);  // self.face.show, self.face.look (for the phone)
  // A freshly installed firmware (OTA, rollback pending) is kept "unproven" until the ctl line has connected once on it;
  // if it never gets that far and restarts, the bootloader goes back to the old firmware. True: held back, the line will
  // mark it valid (or a 10-minute timer does, so a server outage after an update can't turn into a rollback at the next power cut).
  bool HoldValid();
  // What it answers to (main task): "wake" {by, say, en, cn} to the server. by: "mn-en"/"mn-cn" (its name, on the device), "wakenet" (the
  // fixed word of older assets), "" (none). Sent after the hello once the audio engine is up (WakeIdle: the idle state turned it on), and
  // after a new name or language. en/cn: the name's phrases the server sent last (absent: Lumi's own).
  void SendWake();
  void WakeIdle();

 private:
  static void Entry(void* self);
  void Task();
  void Handle(const std::string& msg);  // main task
  std::string Hello();
  void SendVitals(bool force);  // main task: state again with "bat" (0-100, boards that have a battery) and "rssi" (dBm, Wi-Fi), when they changed
  bool Send(const std::string& s);
  void Drop();

  std::mutex mu_;
  std::shared_ptr<WebSocket> ws_;
  void* task_ = nullptr;
  volatile bool paused_ = false, alive_ = false;
  std::atomic<uint32_t> gen_{0};  // which socket is the current one (a late close of an old one must not end the new one)
  volatile int state_ = 0;
  void MarkValid(const char* why);
  std::atomic<bool> hold_{false};
  volatile bool replaced_ = false;  // the current socket was closed with 4001 (another device holds this Client-Id)
  void* valid_timer_ = nullptr;
  volatile int64_t last_rx_us_ = 0;
  int64_t vitals_us_ = 0;             // when the last vitals check was asked for (link task)
  int sent_bat_ = -1, sent_rssi_ = 0; // what the server was told last (main task); bat -1: nothing yet
  bool sent_rssi_valid_ = false;
  bool wake_pending_ = false;  // main task: a "wake" report waits for the audio engine
};

// Setup screens: shows the QR card on Lumi's face (display locked). False: no face or too small.
bool ShowQr(const char* data, const char* line1, const char* line2, const char* short1 = nullptr);
void ShowQuiet(int64_t ms);       // do not disturb for ms from now (0: off): the sleepy resting face
void ShowProgress(int percent);  // an update's bar on the face; negative takes it down
void Resay(const char* was, const char* now);  // the face's words become now if they are still was
void ShowLevel(int percent);     // a level set from the phone or by Lumi (volume, brightness): the bar its own keys show
// Korean firmware says it in Korean, every other build in English.
const char* Tr(const char* ko, const char* en);

}  // namespace lumi
