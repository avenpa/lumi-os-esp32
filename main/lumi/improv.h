// Improv Wi-Fi over the USB serial console (https://www.improv-wifi.com/serial/, version 1): a browser that is
// plugged into the board can ask who it is and hand it a Wi-Fi name and password. When the device is online
// and has been through its first OTA check, the answer to "connect to Wi-Fi" is a URL: the page that adds this
// device to the owner's Lumi (https://device.avenpa.com/x/<code>) or, if it is already added, its own page
// (https://device.avenpa.com/d/<client id>). The packets share the console with ESP log lines; the reader skips
// anything that is not an "IMPROV" packet and every packet goes out in one write.
#pragma once
#include <atomic>
#include <mutex>
#include <string>

namespace lumi {

class Improv {
 public:
  static Improv& Get();
  void Start();  // once, early: needs the console driver and nothing else
  // After the OTA check: activation_url is the "add me" page while the device is not added yet (else empty);
  // ota_url is the OTA address the device talks to (its origin gives the device page address).
  void SetOta(const std::string& activation_url, const std::string& ota_url);

 private:
  static void Entry(void* self);
  void Task();
  int Read(uint8_t* buf, int max, int ms);
  void Write(const uint8_t* data, size_t n);
  void Packet(uint8_t type, const uint8_t* data, size_t n);
  void SendState(uint8_t s);
  void SendError(uint8_t e);
  void SendResult(uint8_t cmd, const std::string* strings, size_t count);
  void OnPacket(uint8_t type, const uint8_t* data, size_t n);
  void OnRpc(const uint8_t* data, size_t n);
  void Provision(const std::string& ssid, const std::string& password);
  bool Online();
  void SendUrlResult();

  std::string url_;  // under url_mu_: the activation task sets it while this task reads it
  std::mutex url_mu_;
  std::string Url() { std::lock_guard<std::mutex> g(url_mu_); return url_; }
  std::atomic<bool> have_url_{false};
  uint8_t state_ = 0x02;
  bool pending_ = false;      // a "connected" result is owed to the client (waiting for the OTA check)
  uint8_t pending_cmd_ = 1;
  int64_t pending_until_us_ = 0;
  bool hooked_ = false;
  std::atomic<int> auth_fail_{0}, no_ap_{0};
  bool started_ = false;
  bool uart_ok_ = false, usb_ok_ = false;  // which console line has its driver (input read from each)
};

}  // namespace lumi
