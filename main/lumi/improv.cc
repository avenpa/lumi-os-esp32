#include "improv.h"

#include <esp_app_desc.h>
#include <esp_event.h>
#include <esp_log.h>
#include <esp_mac.h>
#include <esp_timer.h>
#include <esp_wifi.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <sdkconfig.h>
#include <ssid_manager.h>
#include <wifi_manager.h>

#include <cstdio>
#include <cstring>

#include "application.h"
#include "board.h"
#include "device_state.h"

#if CONFIG_ESP_CONSOLE_UART
#include <driver/uart.h>
#endif
// UART console with the chip's own USB as the second one (the S3 boards' default): a board plugged in by its native USB
// port only reaches us there. Its output already goes both ways (stdout); the input is read from both too.
#define LUMI_IMPROV_USB (CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG || (CONFIG_ESP_CONSOLE_UART && CONFIG_ESP_CONSOLE_SECONDARY_USB_SERIAL_JTAG))
#if LUMI_IMPROV_USB
#include <driver/usb_serial_jtag.h>
#include <driver/usb_serial_jtag_vfs.h>
#endif
#if CONFIG_ESP_CONSOLE_UART
#include <driver/uart_vfs.h>
#endif

#define TAG "LumiImprov"

namespace lumi {

enum : uint8_t { kStateReady = 0x02, kStateProvisioning = 0x03, kStateProvisioned = 0x04 };
enum : uint8_t { kErrNone = 0x00, kErrInvalid = 0x01, kErrUnknownRpc = 0x02, kErrConnect = 0x03, kErrUnknown = 0xFF };
enum : uint8_t { kTypeState = 0x01, kTypeError = 0x02, kTypeRpc = 0x03, kTypeResult = 0x04 };
enum : uint8_t { kCmdWifi = 0x01, kCmdState = 0x02, kCmdInfo = 0x03, kCmdDeviceName = 0x06, kCmdNetwork = 0x07 };

Improv& Improv::Get() {
  static Improv i;
  return i;
}

void Improv::Start() {
  if (started_) return;
#if CONFIG_ESP_CONSOLE_UART || LUMI_IMPROV_USB
  bool any = false;
#if CONFIG_ESP_CONSOLE_UART
  uart_ok_ = uart_driver_install((uart_port_t)CONFIG_ESP_CONSOLE_UART_NUM, 1024, 0, 0, nullptr, 0) == ESP_OK;
  any |= uart_ok_;
#endif
#if LUMI_IMPROV_USB
  usb_serial_jtag_driver_config_t cfg = USB_SERIAL_JTAG_DRIVER_CONFIG_DEFAULT();
  cfg.rx_buffer_size = 1024;
  usb_ok_ = usb_serial_jtag_driver_install(&cfg) == ESP_OK;
  any |= usb_ok_;
#endif
  if (!any) {
    ESP_LOGW(TAG, "console driver not installed: no Improv");
    return;
  }
#else
  ESP_LOGI(TAG, "no serial console on this board: no Improv");
  return;
#endif
  // Packets are binary and go out through stdout, which turned every 0x0A byte into "\r\n" (LIBC_STDOUT_LINE_ENDING_CRLF):
  // a checksum, a length or a byte of 10 (1 packet in 256 by the checksum alone) arrived broken and the browser dropped it.
  // Log lines end in a bare "\n" from here on, which serial monitors and the installer's log show the same.
#if CONFIG_ESP_CONSOLE_UART
  uart_vfs_dev_port_set_tx_line_endings(CONFIG_ESP_CONSOLE_UART_NUM, ESP_LINE_ENDINGS_LF);
#endif
#if LUMI_IMPROV_USB
  usb_serial_jtag_vfs_set_tx_line_endings(ESP_LINE_ENDINGS_LF);
#endif
  started_ = true;
  xTaskCreate(Entry, "lumi_improv", 5120, this, 1, nullptr);
}

void Improv::Entry(void* self) { static_cast<Improv*>(self)->Task(); }

int Improv::Read(uint8_t* buf, int max, int ms) {
#if CONFIG_ESP_CONSOLE_UART && LUMI_IMPROV_USB
  // both lines, a short look at each until one has bytes or the time is up
  const int64_t until = esp_timer_get_time() + (int64_t)ms * 1000;
  do {
    int n = uart_ok_ ? uart_read_bytes((uart_port_t)CONFIG_ESP_CONSOLE_UART_NUM, buf, max, pdMS_TO_TICKS(10)) : 0;
    if (n > 0) return n;
    n = usb_ok_ ? usb_serial_jtag_read_bytes(buf, max, pdMS_TO_TICKS(10)) : 0;
    if (n > 0) return n;
  } while (esp_timer_get_time() < until);
  return 0;
#elif CONFIG_ESP_CONSOLE_UART
  return uart_read_bytes((uart_port_t)CONFIG_ESP_CONSOLE_UART_NUM, buf, max, pdMS_TO_TICKS(ms));
#elif LUMI_IMPROV_USB
  return usb_serial_jtag_read_bytes(buf, max, pdMS_TO_TICKS(ms));
#else
  vTaskDelay(pdMS_TO_TICKS(ms));
  return 0;
#endif
}

// One fwrite = one piece of the stdout stream: a log line cannot land in the middle of a packet.
void Improv::Write(const uint8_t* data, size_t n) {
  fwrite(data, 1, n, stdout);
  fflush(stdout);
}

void Improv::Packet(uint8_t type, const uint8_t* data, size_t n) {
  uint8_t out[300];
  if (n > 255) return;
  memcpy(out, "IMPROV", 6);
  out[6] = 1;
  out[7] = type;
  out[8] = (uint8_t)n;
  if (n) memcpy(out + 9, data, n);
  uint8_t sum = 0;
  for (size_t i = 0; i < 9 + n; i++) sum += out[i];
  out[9 + n] = sum;
  out[10 + n] = '\n';
  Write(out, 11 + n);
}

void Improv::SendState(uint8_t s) {
  state_ = s;
  Packet(kTypeState, &s, 1);
}
void Improv::SendError(uint8_t e) { Packet(kTypeError, &e, 1); }

void Improv::SendResult(uint8_t cmd, const std::string* strings, size_t count) {
  uint8_t body[256];
  size_t n = 2;
  body[0] = cmd;
  for (size_t i = 0; i < count; i++) {
    size_t l = std::min<size_t>(strings[i].size(), 250 - n);
    body[n++] = (uint8_t)l;
    memcpy(body + n, strings[i].data(), l);
    n += l;
  }
  body[1] = (uint8_t)(n - 2);
  Packet(kTypeResult, body, n);
}

static std::string Chip() {
  std::string c = CONFIG_IDF_TARGET;  // "esp32s3"
  for (auto& ch : c) ch = toupper(ch);
  if (c.size() > 5 && c.rfind("ESP32", 0) == 0) c.insert(5, "-");  // ESP32S3 -> ESP32-S3
  return c;
}

static std::string DeviceName() {
  uint8_t mac[6];
  char n[24] = "Lumi";
  if (esp_read_mac(mac, ESP_MAC_WIFI_STA) == ESP_OK) snprintf(n, sizeof(n), "Lumi-%02X%02X", mac[4], mac[5]);
  return n;
}

bool Improv::Online() {
  auto& wm = WifiManager::GetInstance();
  if (wm.IsInitialized()) return wm.IsConnected();
  auto s = Application::GetInstance().GetDeviceState();  // a board without Wi-Fi (Ethernet, modem): online once it left setup
  return s != kDeviceStateStarting && s != kDeviceStateWifiConfiguring && s != kDeviceStateUnknown && s != kDeviceStateFatalError;
}

void Improv::SetOta(const std::string& activation_url, const std::string& ota_url) {
  std::string u = activation_url;
  if (u.empty()) {  // already added: the device's own page, on the same host the OTA talks to
    size_t scheme = ota_url.find("://");
    size_t end = scheme == std::string::npos ? std::string::npos : ota_url.find('/', scheme + 3);
    std::string origin = scheme == std::string::npos ? "" : ota_url.substr(0, end);
    if (origin.empty()) return;
    u = origin + "/d/" + Board::GetInstance().GetUuid();
  }
  { std::lock_guard<std::mutex> g(url_mu_); url_ = u; }
  have_url_ = true;
  ESP_LOGI(TAG, "result URL %s", u.c_str());
}

void Improv::SendUrlResult() {
  std::string urls[1] = {have_url_ ? Url() : std::string()};
  SendResult(pending_cmd_, urls, have_url_ ? 1 : 0);
  pending_ = false;
}

void Improv::OnRpc(const uint8_t* d, size_t n) {
  if (n < 2 || d[1] != n - 2) { SendError(kErrInvalid); return; }
  SendError(kErrNone);
  switch (d[0]) {
    case kCmdWifi: {
      if (n < 3) { SendError(kErrInvalid); return; }
      size_t sl = d[2];
      if (3 + sl + 1 > n) { SendError(kErrInvalid); return; }
      size_t pl = d[3 + sl];
      if (4 + sl + pl > n) { SendError(kErrInvalid); return; }
      std::string ssid((const char*)d + 3, sl), pass((const char*)d + 4 + sl, pl);
      if (ssid.empty()) { SendError(kErrInvalid); return; }
      Provision(ssid, pass);
      break;
    }
    case kCmdState:
      if (Online()) {
        SendState(kStateProvisioned);
        pending_ = true; pending_cmd_ = kCmdWifi; pending_until_us_ = esp_timer_get_time() + 40LL * 1000000;
      } else {
        SendState(kStateReady);
      }
      break;
    case kCmdInfo: {
      const esp_app_desc_t* app = esp_app_get_description();
      std::string v[4] = {"Lumi", app ? app->version : "", Chip(), DeviceName()};
      SendResult(kCmdInfo, v, 4);
      break;
    }
    case kCmdDeviceName: {
      std::string v[1] = {DeviceName()};
      SendResult(kCmdDeviceName, v, 1);
      break;
    }
    case kCmdNetwork: {
      std::string v[2] = {std::to_string((Online() ? 1 : 0) | 2), Url()};
      SendResult(kCmdNetwork, v, Online() && have_url_ ? 2 : 1);
      break;
    }
    default:
      SendError(kErrUnknownRpc);
  }
}

void Improv::Provision(const std::string& ssid, const std::string& password) {
  ESP_LOGI(TAG, "Wi-Fi from the browser: '%s'", ssid.c_str());
  SendState(kStateProvisioning);
  pending_ = false;
  auto& wm = WifiManager::GetInstance();
  if (!wm.IsInitialized()) {  // not a Wi-Fi board: nothing to connect; say where the device page is once the OTA check is done
    SendState(Online() ? kStateProvisioned : kStateReady);
    if (Online()) { pending_ = true; pending_cmd_ = kCmdWifi; pending_until_us_ = esp_timer_get_time() + 40LL * 1000000; }
    else SendError(kErrConnect);
    return;
  }
  if (!hooked_) {
    hooked_ = true;
    esp_event_handler_register(WIFI_EVENT, WIFI_EVENT_STA_DISCONNECTED, [](void*, esp_event_base_t, int32_t, void* data) {
      auto* e = static_cast<wifi_event_sta_disconnected_t*>(data);
      auto& self = Improv::Get();
      switch (e->reason) {
        case WIFI_REASON_AUTH_EXPIRE: case WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT: case WIFI_REASON_AUTH_FAIL:
        case WIFI_REASON_HANDSHAKE_TIMEOUT: case WIFI_REASON_MIC_FAILURE: self.auth_fail_++; break;
        case WIFI_REASON_NO_AP_FOUND: self.no_ap_++; break;
        default: break;
      }
    }, nullptr);
  }
  auth_fail_ = 0;
  no_ap_ = 0;
  // AddSsid replaces the password of a network it already knows: keep the old one to put back if this one fails
  // (a mistyped password for the home Wi-Fi used to delete the working entry with it)
  bool known = false;
  std::string old_password;
  for (auto& e : SsidManager::GetInstance().GetSsidList()) if (e.ssid == ssid) { known = true; old_password = e.password; break; }
  SsidManager::GetInstance().AddSsid(ssid, password);
  if (wm.IsConfigMode()) wm.StopConfigAp();  // the board's own handler then starts the station
  else { wm.StopStation(); wm.StartStation(); }

  bool ok = false;
  for (int i = 0; i < 120 && !ok; i++) {  // 30 s
    vTaskDelay(pdMS_TO_TICKS(250));
    if (wm.IsConnected() && wm.GetSsid() == ssid) ok = true;
    else if (auth_fail_ >= 2 || no_ap_ >= 2) break;
  }
  if (!ok) {
    ESP_LOGW(TAG, "could not join '%s' (wrong password %d, not found %d)", ssid.c_str(), (int)auth_fail_, (int)no_ap_);
    if (known && old_password != password) {
      SsidManager::GetInstance().AddSsid(ssid, old_password);
    } else if (!known) {
      auto& list = SsidManager::GetInstance().GetSsidList();
      for (int i = 0; i < (int)list.size(); i++) {
        if (list[i].ssid == ssid) { SsidManager::GetInstance().RemoveSsid(i); break; }
      }
    }
    if (!SsidManager::GetInstance().GetSsidList().empty()) { wm.StopStation(); wm.StartStation(); }  // back to the networks it knew
    SendError(kErrConnect);
    SendState(kStateReady);
    return;
  }
  SendState(kStateProvisioned);
  pending_ = true;
  pending_cmd_ = kCmdWifi;
  pending_until_us_ = esp_timer_get_time() + 45LL * 1000000;
}

void Improv::OnPacket(uint8_t type, const uint8_t* d, size_t n) {
  if (type == kTypeRpc) OnRpc(d, n);
  else SendError(kErrInvalid);
}

void Improv::Task() {
  // Reader: skip everything until "IMPROV", then version, type, length, data, checksum.
  static const char kHead[] = "IMPROV";
  uint8_t pkt[300];
  size_t have = 0;  // bytes of the packet so far, after the header
  int matched = 0;
  bool in_pkt = false;
  vTaskDelay(pdMS_TO_TICKS(1500));
  SendState(Online() ? kStateProvisioned : kStateReady);
  for (;;) {
    uint8_t b[64];
    int got = Read(b, sizeof(b), 100);
    if (got < 0) { vTaskDelay(pdMS_TO_TICKS(100)); got = 0; }  // a driver error returns at once: don't spin
    if (pending_) {
      if (have_url_) SendUrlResult();
      else if (esp_timer_get_time() > pending_until_us_) SendUrlResult();
    }
    for (int i = 0; i < got; i++) {
      uint8_t c = b[i];
      if (!in_pkt) {
        if (c == (uint8_t)kHead[matched]) { if (++matched == 6) { in_pkt = true; have = 0; matched = 0; } }
        else matched = (c == 'I') ? 1 : 0;
        continue;
      }
      pkt[have++] = c;
      // pkt: [0]=version [1]=type [2]=length [3..]=data, then checksum
      if (have >= 3 && have == (size_t)(3 + pkt[2] + 1)) {
        uint8_t sum = 0;
        for (const char* h = kHead; *h; h++) sum += (uint8_t)*h;
        for (size_t k = 0; k < have - 1; k++) sum += pkt[k];
        in_pkt = false;
        if (pkt[0] != 1 || sum != pkt[have - 1]) { SendError(kErrInvalid); continue; }
        OnPacket(pkt[1], pkt + 3, pkt[2]);
      }
    }
  }
}

}  // namespace lumi
