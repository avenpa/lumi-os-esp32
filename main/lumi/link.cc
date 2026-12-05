#include "link.h"

#include <esp_attr.h>

#include <cJSON.h>
#include <esp_log.h>
#include <esp_random.h>
#include <esp_ota_ops.h>
#include <esp_timer.h>
#include <esp_wifi.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include <algorithm>
#include <cstdlib>

#include <esp_app_desc.h>

#include "application.h"
#include "body.h"
#include "assets/lang_config.h"
#include "board.h"
#include "device_state.h"
#include "display.h"
#include "face.h"
#include "settings.h"
#include "mcp_server.h"
#include "settings.h"
#include "system_info.h"

#define TAG "LumiLink"

// Set before the restart a refused key causes, so the next refusal after it only waits (RTC_NOINIT: kept across a restart,
// random after power-up, hence the magic value).
static RTC_NOINIT_ATTR uint32_t s_refused;
static constexpr uint32_t kRefusedMagic = 0x4c52464bu;

namespace lumi {

static const char* stateName(int s) {
  switch (s) {
    case kDeviceStateIdle: return "idle";
    case kDeviceStateConnecting: return "connecting";
    case kDeviceStateListening: return "listening";
    case kDeviceStateSpeaking: return "speaking";
    case kDeviceStateUpgrading: return "upgrading";
    case kDeviceStateActivating: return "activating";
    case kDeviceStateWifiConfiguring: return "wifi";
    case kDeviceStateFatalError: return "error";
    default: return "starting";
  }
}

// A conversation (or an update) owns the network: the link steps aside.
static bool busy(int s) {
  return s == kDeviceStateConnecting || s == kDeviceStateListening || s == kDeviceStateSpeaking ||
         s == kDeviceStateUpgrading || s == kDeviceStateAudioTesting;
}

Link& Link::Get() {
  static Link l;
  return l;
}

void Link::Start() {
#if CONFIG_LUMI_LINK
  if (task_) return;
  Settings s("websocket", false);
  ESP_LOGI(TAG, "lumi_ctl '%s', token %d chars", s.GetString("lumi_ctl").c_str(), (int)s.GetString("token").size());
  if (s.GetString("lumi_ctl").empty()) {
    ESP_LOGI(TAG, "server gave no lumi_ctl: phone control only during conversations");
    return;
  }
  state_ = (int)Application::GetInstance().GetDeviceState();
  paused_ = busy(state_);
  xTaskCreate(Entry, "lumi_link", 4096 * 2, this, 2, (TaskHandle_t*)&task_);
#endif
}

void Link::MarkValid(const char* why) {
  if (!hold_.exchange(false)) return;  // once: the timer (esp_timer task) and this task may both get here
  if (valid_timer_) { esp_timer_stop((esp_timer_handle_t)valid_timer_); esp_timer_delete((esp_timer_handle_t)valid_timer_); valid_timer_ = nullptr; }
  esp_ota_img_states_t st;
  if (esp_ota_get_state_partition(esp_ota_get_running_partition(), &st) == ESP_OK && st == ESP_OTA_IMG_PENDING_VERIFY) {
    ESP_LOGI(TAG, "firmware marked valid (%s)", why);
    esp_ota_mark_app_valid_cancel_rollback();
  }
}

bool Link::HoldValid() {
#if CONFIG_LUMI_LINK
  esp_ota_img_states_t st;
  if (esp_ota_get_state_partition(esp_ota_get_running_partition(), &st) != ESP_OK || st != ESP_OTA_IMG_PENDING_VERIFY) return false;
  Settings s("websocket", false);
  if (s.GetString("lumi_ctl").empty()) return false;  // no line to wait for
  hold_ = true;
  if (!valid_timer_) {
    esp_timer_create_args_t a = {};
    // A firmware that crashes at the line (2.7.0's stack overflow) does so within seconds; 10 minutes left a board that was
    // unplugged during its first setup (still waiting to be added) rolling back to the old one and updating again.
    a.callback = [](void*) { Get().MarkValid("3 minutes without a crash"); };
    a.name = "lumi_valid";
    esp_timer_create(&a, (esp_timer_handle_t*)&valid_timer_);
    esp_timer_start_once((esp_timer_handle_t)valid_timer_, 3LL * 60 * 1000000);
  }
  ESP_LOGI(TAG, "new firmware: valid once the line to the server has connected");
  return true;
#else
  return false;
#endif
}

void Link::Entry(void* self) { static_cast<Link*>(self)->Task(); }

void Link::OnState(int s) {
  state_ = s;
  bool b = busy(s);
  if (b && !paused_) { paused_ = true; Drop(); }
  else if (!b) {
    paused_ = false;
    Send(std::string("{\"type\":\"state\",\"state\":\"") + stateName(s) + "\"}");
  }
  if (task_) xTaskNotifyGive((TaskHandle_t)task_);
}

void Link::Drop() {
  std::shared_ptr<WebSocket> ws;
  { std::lock_guard<std::mutex> g(mu_); ws.swap(ws_); }
  if (ws) ws->Close();
  alive_ = false;
}

bool Link::Send(const std::string& s) {
  // The socket is taken under the lock and used outside it: a send that stalls (TLS, up to 10 s on a bad link) held the
  // lock, and the main task (state changes, replies) then waited on it too.
  std::shared_ptr<WebSocket> ws;
  { std::lock_guard<std::mutex> g(mu_); ws = ws_; }
  if (!ws || !ws->IsConnected()) return false;
  return ws->Send(s);
}

void Link::Task() {
  int backoff = 2;
  for (;;) {
    if (paused_) { ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(30000)); continue; }
    Settings st("websocket", false);
    std::string url = st.GetString("lumi_ctl"), token = st.GetString("token");
    if (url.empty() || token.empty()) { ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(60000)); continue; }
    if (token.find(' ') == std::string::npos) token = "Bearer " + token;

    std::shared_ptr<WebSocket> ws = Board::GetInstance().GetNetwork()->CreateWebSocket(2);
    if (!ws) { vTaskDelay(pdMS_TO_TICKS(backoff * 1000)); backoff = std::min(60, backoff * 2); continue; }
    ws->SetHeader("Authorization", token.c_str());
    ws->SetHeader("Protocol-Version", "1");
    ws->SetHeader("Device-Id", SystemInfo::GetMacAddress().c_str());
    ws->SetHeader("Client-Id", Board::GetInstance().GetUuid().c_str());
    ws->OnData([](const char* data, size_t len, bool binary) {
      if (binary) return;
      Get().last_rx_us_ = esp_timer_get_time();
      Application::GetInstance().Schedule([m = std::string(data, len)]() { Get().Handle(m); });
    });
    std::weak_ptr<WebSocket> weak = ws;
    ws->OnPing([weak](const char* data, size_t len) {  // sent from the main task (see websocket_protocol.cc)
      Application::GetInstance().Schedule([weak, p = std::string(data, len)]() {
        if (auto w = weak.lock()) w->SendPong(p.data(), p.size());
      });
    });
    ws->OnPong([](const char*, size_t) { Get().last_rx_us_ = esp_timer_get_time(); });
    const uint32_t gen = ++gen_;
    ws->OnDisconnected([this, gen, weak]() {
      if (gen != gen_) return;  // an earlier socket closing late: not this connection
      // 4001 "replaced": another board with this Client-Id took the line (a cloned flash). Fighting it would swap the
      // line every second or two between the two, so this one waits a minute before it asks again.
      if (auto w = weak.lock()) { if (w->CloseCode() == 4001) replaced_ = true; }
      alive_ = false;
      if (task_) xTaskNotifyGive((TaskHandle_t)task_);
    });

    if (paused_) continue;  // a conversation started while we were getting ready
    auto ok = ws->Connect(url.c_str());
    if (!ok || paused_) {
      if (!ok) ESP_LOGW(TAG, "connect failed (%s), again in %ds", ok.error().ToString().c_str(), backoff);
      ws->Close();
      // The server answered (any HTTP status): Wi-Fi, DNS, TLS and this firmware work. Mark it good now; otherwise the
      // restart below rolled a just-updated firmware back to the old one (it was still waiting for the line).
      if (!ok && ws->HttpStatus() > 0) MarkValid("the server answered");
      if (!ok && (ws->HttpStatus() == 401 || ws->HttpStatus() == 403)) {
        // The server no longer knows this key (the device was removed from its account, or a newer key replaced it).
        // Asking again cannot fix that: drop the key and restart, so the boot's OTA check shows the add code / QR again
        // (or, still added, hands a new key). Once: s_refused survives the restart (not a power cycle), so a server that
        // keeps refusing the key it just handed out gets asked every minute instead of a restart every boot.
        if (s_refused != kRefusedMagic) {
          s_refused = kRefusedMagic;
          { Settings w("websocket", true); w.SetString("token", ""); }
          ESP_LOGW(TAG, "the server refused this key (HTTP %d): forgetting it and restarting", ws->HttpStatus());
          Application::GetInstance().Schedule([]() { Application::GetInstance().Reboot(); });
          ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
          continue;
        }
        backoff = 60;
        ESP_LOGW(TAG, "the server refused the key again after a restart: asking again in %ds", backoff);
      }
      if (!ok) { ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(backoff * 1000)); backoff = std::min(60, backoff * 2); }
      continue;
    }
    s_refused = 0;
    const int64_t up_since = esp_timer_get_time();
    { std::lock_guard<std::mutex> g(mu_); ws_ = ws; }
    alive_ = true;
    last_rx_us_ = esp_timer_get_time();
    Send(Hello());
    vitals_us_ = esp_timer_get_time();
    Application::GetInstance().Schedule([]() { Get().SendVitals(true); });  // right after the hello: the battery and the signal, when there are any
    Application::GetInstance().Schedule([]() { Get().SendWake(); });  // what it answers to (or once its audio is up)
    ESP_LOGI(TAG, "connected");
    MarkValid("line connected");

    // Wait. A ping every 25 s keeps NAT and the server's idle timer happy; no answer for 70 s = gone.
    while (alive_ && !paused_) {
      if (ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(25000)) == 0) {
        if (esp_timer_get_time() - last_rx_us_ > 70LL * 1000000) { ESP_LOGW(TAG, "no answer, reconnecting"); break; }
        if (esp_timer_get_time() - vitals_us_ >= 60LL * 1000000) {  // about once a minute (this wakes every 25 s): sent only when it changed
          vitals_us_ = esp_timer_get_time();
          Application::GetInstance().Schedule([]() { Get().SendVitals(false); });
        }
        std::shared_ptr<WebSocket> w;
        { std::lock_guard<std::mutex> g(mu_); w = ws_; }
        if (w) w->Ping();
      }
    }
    Drop();
    // Back to 2 s only after a line that held: a server that takes the line and closes it at once (a policy close,
    // a refused hello) got a full TLS handshake every 2-4 s, for good.
    const bool held = esp_timer_get_time() - up_since > 30LL * 1000000;
    if (held) backoff = 2;
    if (replaced_) {
      replaced_ = false;
      const int64_t until = esp_timer_get_time() + (60 + (int)(esp_random() % 21) - 10) * 1000000LL;  // 60 s, +-10 s
      ESP_LOGW(TAG, "the line was taken by another device with this id (4001): waiting before asking again");
      while (esp_timer_get_time() < until) ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(1000));
    } else if (!paused_) {
      ESP_LOGI(TAG, "line closed, again in %ds", backoff);
      ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(backoff * 1000));
      if (!held) backoff = std::min(60, backoff * 2);
    }
  }
}

// Runs f with the display locked when this screen shows Lumi's face.
template <class F> static bool withFace(F f) {
  auto display = Board::GetInstance().GetDisplay();
  if (!display || !Face::active) return false;
  DisplayLockGuard lock(display);
  f(*Face::active);
  return true;
}

// What this device is: the app version and what the web page may ask of it.
std::string Link::Hello() {
  const esp_app_desc_t* app = esp_app_get_description();
  cJSON* o = cJSON_CreateObject();
  cJSON_AddStringToObject(o, "type", "hello");
  cJSON_AddNumberToObject(o, "lumi", 1);
  cJSON_AddStringToObject(o, "state", stateName(state_));
  cJSON_AddStringToObject(o, "ver", app ? app->version : "");
  cJSON_AddStringToObject(o, "kind", "esp");
  cJSON_AddStringToObject(o, "lang", Lang::CODE);  // the language of its own words and prompts now
  static const std::string boot = [] {  // random per boot, the same for every reconnect until the next restart: tells two boards with one Client-Id from one board that reconnects
    char b[13];
    snprintf(b, sizeof(b), "%08x%04x", (unsigned)esp_random(), (unsigned)(esp_random() & 0xffff));
    return std::string(b);
  }();
  cJSON_AddStringToObject(o, "boot", boot.c_str());
  cJSON* caps = cJSON_AddArrayToObject(o, "caps");
  cJSON_AddItemToArray(caps, cJSON_CreateString("web"));
  const esp_partition_t* running = esp_ota_get_running_partition();
  if (running && running->subtype != ESP_PARTITION_SUBTYPE_APP_FACTORY && esp_ota_get_next_update_partition(nullptr))  // a 4 MB table has no second slot: no OTA
    cJSON_AddItemToArray(caps, cJSON_CreateString("update"));
  auto& board = Board::GetInstance();
  if (board.GetAudioCodec()) cJSON_AddItemToArray(caps, cJSON_CreateString("volume"));
  if (board.GetBacklight()) cJSON_AddItemToArray(caps, cJSON_CreateString("brightness"));
  if (Body::Get().HasParts()) cJSON_AddItemToArray(caps, cJSON_CreateString("body"));
#ifdef LANG_MULTI
  cJSON_AddItemToArray(caps, cJSON_CreateString("lang"));  // its languages are all in this build: "lang" switches at once
#endif
#if CONFIG_USE_CUSTOM_WAKE_WORD
  cJSON_AddItemToArray(caps, cJSON_CreateString("wake"));  // it answers to its name, and takes a new one ("wake")
#endif
  char* js = cJSON_PrintUnformatted(o);
  std::string out = js ? js : "{}";
  cJSON_free(js);
  cJSON_Delete(o);
  return out;
}

// The battery (a board that can read one) and the Wi-Fi signal, as optional fields of a "state" message. A field is left out when
// this hardware cannot tell: nothing is made up. force: the first time after connecting; else only when something changed
// (the battery by a point, the signal by 3 dB or more: it flickers by 1-2 dB on its own).
void Link::SendVitals(bool force) {
  int bat = -1, level = 0;
  bool charging = false, discharging = false;
  if (Board::GetInstance().GetBatteryLevel(level, charging, discharging)) bat = std::clamp(level, 0, 100);
  wifi_ap_record_t ap;
  const bool has_rssi = esp_wifi_sta_get_ap_info(&ap) == ESP_OK;
  if (bat < 0 && !has_rssi) return;
  const bool changed = bat != sent_bat_ || has_rssi != sent_rssi_valid_ || (has_rssi && std::abs(ap.rssi - sent_rssi_) >= 3);
  if (!force && !changed) return;
  std::string s = std::string("{\"type\":\"state\",\"state\":\"") + stateName(state_) + "\"";
  if (bat >= 0) s += ",\"bat\":" + std::to_string(bat);
  if (has_rssi) s += ",\"rssi\":" + std::to_string((int)ap.rssi);
  s += "}";
  if (Send(s)) { sent_bat_ = bat; sent_rssi_valid_ = has_rssi; sent_rssi_ = has_rssi ? ap.rssi : 0; }
}

// From the server (main task). "mcp": a tool call from the phone; "talk": open a conversation (the server
// then says what the owner typed); "ping": nothing.
void Link::Handle(const std::string& msg) {
  cJSON* root = cJSON_ParseWithLength(msg.data(), msg.size());
  if (!root) return;
  cJSON* type = cJSON_GetObjectItem(root, "type");
  if (cJSON_IsString(type)) {
    if (!strcmp(type->valuestring, "mcp")) {
      cJSON* payload = cJSON_GetObjectItem(root, "payload");
      if (cJSON_IsObject(payload)) {
        McpServer::GetInstance().ParseMessage(payload, [](const std::string& reply) {
          Get().Send("{\"type\":\"mcp\",\"payload\":" + reply + "}");
        });
      }
    } else if (!strcmp(type->valuestring, "talk")) {
      Application::GetInstance().WakeWordInvoke("lumi:phone");
    } else if (!strcmp(type->valuestring, "web")) {
      // The same Lumi in the web chat: the eyes follow. Only while idle (the face ignores the rest of the time too).
      cJSON* what = cJSON_GetObjectItem(root, "what");
      cJSON* mood = cJSON_GetObjectItem(root, "mood");
      if (cJSON_IsString(what) && Application::GetInstance().GetDeviceState() == kDeviceStateIdle) {
        std::string w = what->valuestring, m = cJSON_IsString(mood) ? mood->valuestring : "";
        withFace([&](Face& f) { f.Web(w, m); });
      }
    } else if (!strcmp(type->valuestring, "update")) {
      Application::GetInstance().CheckUpdateNow();
#ifdef LANG_MULTI
    } else if (!strcmp(type->valuestring, "lang")) {  // the language its owner picked (or the account's): kept for the next boots too
      cJSON* lang = cJSON_GetObjectItem(root, "lang");
      if (cJSON_IsString(lang) && strcmp(lang->valuestring, Lang::CODE) != 0 && Lang::Use(lang->valuestring)) {
        Settings("lumi", true).SetString("lang", Lang::CODE);
        ESP_LOGI(TAG, "language now %s", Lang::CODE);
        if (Application::GetInstance().GetDeviceState() == kDeviceStateIdle)
          if (auto* display = Board::GetInstance().GetDisplay()) display->SetStatus(Lang::Strings::STANDBY);
        Application::GetInstance().GetAudioService().ReloadWakeWords();  // what it tells people to say in that language (루미야, Hey Lumi); one English model hears both
        Application::GetInstance().RefreshStartupWakeWordHint();
        SendWake();
      }
      Send(std::string("{\"type\":\"lang\",\"lang\":\"") + Lang::CODE + "\"}");  // what it runs now (the same when that one isn't built in)
#endif
    } else if (!strcmp(type->valuestring, "wake")) {  // the name its owner gave it, as phrases for the name model (worker/wake.js)
      // en: "hey nova|nova" (letters, a-z and spaces; the English model hears a Korean board too); say_en / say_ko: what the screen and
      // the page tell people to say. Kept for the next boots; heard at once.
      auto ok = [](cJSON* v, size_t max, bool letters) {
        if (!cJSON_IsString(v) || strlen(v->valuestring) > max) return false;
        if (letters) for (const char* c = v->valuestring; *c; c++) if (!((*c >= 'a' && *c <= 'z') || *c == ' ' || *c == '|')) return false;
        return true;
      };
      cJSON* en = cJSON_GetObjectItem(root, "en");
      cJSON *say_en = cJSON_GetObjectItem(root, "say_en"), *say_ko = cJSON_GetObjectItem(root, "say_ko");
      if (ok(en, 240, true) && *en->valuestring && ok(say_en, 60, false) && ok(say_ko, 60, false)) {
        {
          Settings st("lumi", true);
          st.SetString("wake_en", en->valuestring);
          st.SetString("wake_say_en", say_en->valuestring);
          st.SetString("wake_say_ko", say_ko->valuestring);
        }
        ESP_LOGI(TAG, "its name now: %s", en->valuestring);
        Application::GetInstance().GetAudioService().ReloadWakeWords();
        Application::GetInstance().RefreshStartupWakeWordHint();
      } else {
        ESP_LOGW(TAG, "a name it can't take: left as it was");
      }
      SendWake();
    } else if (!strcmp(type->valuestring, "quiet")) {  // do not disturb, set for all the owner's devices (worker/presence.js; again at each hello)
      // left: how long, in ms (0: off). Its resting face is the sleepy one till then; it still wakes to its name, and alarms still ring
      // (the server leaves out what it keeps quiet). 12-01: its page said "Do not disturb" over open eyes, the board never took the message.
      cJSON* left = cJSON_GetObjectItem(root, "left");
      ShowQuiet(cJSON_IsNumber(left) && left->valuedouble > 0 ? (int64_t)left->valuedouble : 0);
    } else if (!strcmp(type->valuestring, "ring_done")) {  // a ring (alarm, medicine, timer) was answered on another device or the phone
      cJSON* id = cJSON_GetObjectItem(root, "id");
      if (cJSON_IsString(id)) Application::GetInstance().RingDone(id->valuestring);
    }
  }
  cJSON_Delete(root);
}

void Link::SendWake() {
  auto& audio = Application::GetInstance().GetAudioService();
  if (!audio.WakeReady()) { wake_pending_ = true; return; }
  wake_pending_ = false;
  cJSON* o = cJSON_CreateObject();
  cJSON_AddStringToObject(o, "type", "wake");
  cJSON_AddStringToObject(o, "by", audio.WakeModel().c_str());
  const auto words = audio.GetWakeWords();
  cJSON_AddStringToObject(o, "say", words.empty() ? "" : words.front().c_str());
  Settings st("lumi", false);
  for (const char* k : {"wake_en", "wake_say_en", "wake_say_ko"}) {
    std::string v = st.GetString(k, "\x01");
    if (v != "\x01") cJSON_AddStringToObject(o, k + 5, v.c_str());  // en, say_en, say_ko: what the server sent last
  }
  char* js = cJSON_PrintUnformatted(o);
  if (js) Send(js);
  cJSON_free(js);
  cJSON_Delete(o);
}

void Link::WakeIdle() {
  if (wake_pending_ && alive_) SendWake();
}

bool ShowQr(const char* data, const char* line1, const char* line2, const char* short1) {
  bool ok = false;
  withFace([&](Face& f) { ok = f.Qr(data, line1, line2, short1); });
  return ok;
}

void ShowQuiet(int64_t ms) { withFace([&](Face& f) { f.Quiet(ms); }); }

void ShowProgress(int percent) { withFace([&](Face& f) { f.Progress(percent); }); }

void Resay(const char* was, const char* now) { withFace([&](Face& f) { f.Resay(was, now); }); }

void ShowLevel(int percent) { withFace([&](Face& f) { f.Level(percent, 1500); }); }

const char* Tr(const char* ko, const char* en) { return strncmp(Lang::CODE, "ko", 2) == 0 ? ko : en; }

void Link::AddTools(McpServer& mcp) {
  mcp.AddUserOnlyTool("self.face.show", "Show one of Lumi's expressions for a few seconds.",
                      PropertyList({Property("expression", kPropertyTypeString)}),
                      [](const PropertyList& p) -> ReturnValue {
                        std::string e = p["expression"].value<std::string>();
                        if (!isExpr(e)) return false;
                        return Board::GetInstance().GetDisplay()->SetEmotion(e.c_str());
                      });
  mcp.AddUserOnlyTool("self.face.look", "Look somewhere for a few seconds: x, y from -100 to 100.",
                      PropertyList({Property("x", kPropertyTypeInteger, 0, -100, 100),
                                    Property("y", kPropertyTypeInteger, 0, -100, 100)}),
                      [](const PropertyList& p) -> ReturnValue {
                        float x = p["x"].value<int>() / 100.0f, y = p["y"].value<int>() / 100.0f;
                        return withFace([x, y](Face& f) { f.Look(x, y); });
                      });
}

}  // namespace lumi
