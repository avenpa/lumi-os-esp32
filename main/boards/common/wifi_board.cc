#include "wifi_board.h"

#include "display.h"
#include "application.h"
#include "system_info.h"
#include "settings.h"
#include "assets/lang_config.h"
#include "lumi/link.h"

#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <esp_network.h>
#include <esp_log.h>
#include <esp_mac.h>
#include <esp_event.h>
#include <esp_wifi.h>
#include <utility>
#include <cstring>

#include <material_symbols.h>
#include <wifi_manager.h>
#include <wifi_station.h>
#include <ssid_manager.h>
#ifdef CONFIG_USE_ESP_BLUFI_WIFI_PROVISIONING
#include "blufi.h"
#endif

static const char *TAG = "WifiBoard";

// Connection timeout in seconds
static constexpr int CONNECT_TIMEOUT_SEC = 60;
// While the setup hotspot is open and a network is saved: how often to give up the hotspot and retry the saved network.
static constexpr int CONFIG_RETRY_SEC = 90;

WifiBoard::WifiBoard() {
    // Create connection timeout timer
    esp_timer_create_args_t timer_args = {
        .callback = OnWifiConnectTimeout,
        .arg = this,
        .dispatch_method = ESP_TIMER_TASK,
        .name = "wifi_connect_timer",
        .skip_unhandled_events = true
    };
    esp_timer_create(&timer_args, &connect_timer_);

    esp_timer_create_args_t retry_args = {
        .callback = OnConfigRetryTimer,
        .arg = this,
        .dispatch_method = ESP_TIMER_TASK,
        .name = "wifi_retry_timer",
        .skip_unhandled_events = true
    };
    esp_timer_create(&retry_args, &config_retry_timer_);
}

WifiBoard::~WifiBoard() {
    if (connect_timer_) {
        esp_timer_stop(connect_timer_);
        esp_timer_delete(connect_timer_);
    }
    if (config_retry_timer_) {
        esp_timer_stop(config_retry_timer_);
        esp_timer_delete(config_retry_timer_);
    }
}

std::string WifiBoard::GetBoardType() {
    return "wifi";
}

void WifiBoard::StartNetwork() {
    auto& wifi_manager = WifiManager::GetInstance();

    // Initialize WiFi manager
    WifiManagerConfig config;
#if CONFIG_LUMI_EYES
    config.ssid_prefix = "Lumi";
#else
    config.ssid_prefix = "Xiaozhi";
#endif
    config.language = Lang::CODE;
    config.show_ota_config = true;
    config.show_sleep_config = true;

    // Set a DHCP hostname so the router shows a friendly name instead of "espressif".
    // Uses the same "<prefix>-<last 2 MAC bytes>" scheme as the config AP SSID.
    uint8_t mac[6];
    if (esp_read_mac(mac, ESP_MAC_WIFI_STA) == ESP_OK) {
        char hostname[32];
        snprintf(hostname, sizeof(hostname), "%s-%02X%02X", config.ssid_prefix.c_str(), mac[4], mac[5]);
        config.station_hostname = hostname;
    }
    wifi_manager.Initialize(config);

    // Set unified event callback - forward to NetworkEvent with SSID data
    wifi_manager.SetEventCallback([this](WifiEvent event, const std::string& data) {
        switch (event) {
            case WifiEvent::Scanning:
                OnNetworkEvent(NetworkEvent::Scanning);
                break;
            case WifiEvent::Connecting:
                OnNetworkEvent(NetworkEvent::Connecting, data);
                break;
            case WifiEvent::Connected:
                OnNetworkEvent(NetworkEvent::Connected, data);
                break;
            case WifiEvent::Disconnected:
                OnNetworkEvent(NetworkEvent::Disconnected);
                break;
            case WifiEvent::ConfigModeEnter:
                OnNetworkEvent(NetworkEvent::WifiConfigModeEnter);
                break;
            case WifiEvent::ConfigModeExit:
                OnNetworkEvent(NetworkEvent::WifiConfigModeExit);
                break;
        }
    });

    // Try to connect or enter config mode
    TryWifiConnect();
}

void WifiBoard::TryWifiConnect() {
    auto& ssid_manager = SsidManager::GetInstance();
    bool have_ssid = !ssid_manager.GetSsidList().empty();

    if (have_ssid) {
        // Start connection attempt with timeout
        ESP_LOGI(TAG, "Starting WiFi connection attempt");
        esp_timer_start_once(connect_timer_, CONNECT_TIMEOUT_SEC * 1000000ULL);
        WifiManager::GetInstance().StartStation();
    } else {
        // No SSID configured, enter config mode
        // Wait for the board version to be shown
        vTaskDelay(pdMS_TO_TICKS(1500));
        StartWifiConfigMode();
    }
}

void WifiBoard::OnNetworkEvent(NetworkEvent event, const std::string& data) {
    switch (event) {
        case NetworkEvent::Connected:
            // Stop timeout timer
            esp_timer_stop(connect_timer_);
            esp_timer_stop(config_retry_timer_);
            auto_retry_ = false;
            config_announced_ = false;
#ifdef CONFIG_USE_ESP_BLUFI_WIFI_PROVISIONING
            // make sure blufi resources has been released
            Blufi::GetInstance().deinit();
#endif
            in_config_mode_ = false;
            ESP_LOGI(TAG, "Connected to WiFi: %s", data.c_str());
            break;
        case NetworkEvent::Scanning:
            ESP_LOGI(TAG, "WiFi scanning");
            break;
        case NetworkEvent::Connecting:
            ESP_LOGI(TAG, "WiFi connecting to %s", data.c_str());
            break;
        case NetworkEvent::Disconnected:
            ESP_LOGW(TAG, "WiFi disconnected");
            break;
        case NetworkEvent::WifiConfigModeEnter:
            ESP_LOGI(TAG, "WiFi config mode entered");
            in_config_mode_ = true;
            break;
        case NetworkEvent::WifiConfigModeExit:
            ESP_LOGI(TAG, "WiFi config mode exited");
            in_config_mode_ = false;
            esp_timer_stop(config_retry_timer_);
            // Try to connect with the new credentials
            TryWifiConnect();
            break;
        default:
            break;
    }

    // Notify external callback if set
    if (network_event_callback_) {
        network_event_callback_(event, data);
    }
}

void WifiBoard::SetNetworkEventCallback(NetworkEventCallback callback) {
    network_event_callback_ = std::move(callback);
}

void WifiBoard::OnWifiConnectTimeout(void* arg) {
    auto* board = static_cast<WifiBoard*>(arg);
    ESP_LOGW(TAG, "WiFi connection timeout, entering config mode");

    WifiManager::GetInstance().StopStation();
    // Keep the saved network: the hotspot is for setup, but if nobody comes we go back and retry (see below).
    board->auto_retry_ = !SsidManager::GetInstance().GetSsidList().empty();
    board->StartWifiConfigMode();
}

void WifiBoard::OnConfigRetryTimer(void* arg) {
    auto* board = static_cast<WifiBoard*>(arg);
    if (!board->in_config_mode_ || !WifiManager::GetInstance().IsConfigMode()) {
        esp_timer_stop(board->config_retry_timer_);
        return;
    }
    // Someone is on the hotspot (a phone on the setup page): leave them alone and look again next time.
    wifi_sta_list_t list;
    if (esp_wifi_ap_get_sta_list(&list) == ESP_OK && list.num > 0) {
        ESP_LOGI(TAG, "Setup hotspot in use (%d), not retrying the saved network", list.num);
        return;
    }
    if (board->retry_busy_) return;
    board->retry_busy_ = true;
    // Closing the hotspot stops the web server and joins other tasks, so it cannot run in the timer task.
    xTaskCreate([](void* a) {
        auto* b = static_cast<WifiBoard*>(a);
        ESP_LOGI(TAG, "Setup hotspot idle, trying the saved network again");
        // Leaving config mode fires ConfigModeExit, which calls TryWifiConnect (station + 60 s timeout)
        WifiManager::GetInstance().StopConfigAp();
        b->retry_busy_ = false;
        vTaskDelete(NULL);
    }, "wifi_retry", 6144, board, 2, NULL);
}

#if CONFIG_LUMI_EYES
// Two QRs, shown one after the other. First the hotspot (WIFI:), which the phone camera joins. iPhones that join this
// way usually do not open the setup page on their own (no captive-portal sheet; joining from Settings does show it),
// so once a phone is on the hotspot the card switches to the page's address, which the camera opens in a browser.
// It switches back when the last phone leaves.
static bool LumiSetupQr(bool joined) {
    auto& wifi_manager = WifiManager::GetInstance();
    if (joined) {
        std::string url = wifi_manager.GetApWebUrl();
        if (url.empty()) url = "http://192.168.4.1";
        std::string host = url.rfind("http://", 0) == 0 ? url.substr(7) : url;
        return lumi::ShowQr(url.c_str(), lumi::Tr("한 번 더 스캔하면 설정이 열려요", "Scan again to open setup"),
                            host.c_str(), lumi::Tr("한 번 더", "Once more"));
    }
    std::string ssid = wifi_manager.GetApSsid();
    // The hotspot is WPA2 with a random password per setup session; the QR carries it so the camera joins in one tap,
    // and the card prints it for typing.
    std::string pw = wifi_manager.GetApPassword();
    std::string qr = "WIFI:T:WPA;S:" + ssid + ";P:" + pw + ";;";
    std::string line1 = std::string(lumi::Tr("비밀번호 ", "Password ")) + pw;
    return !ssid.empty() && !pw.empty() && lumi::ShowQr(qr.c_str(), line1.c_str(), ssid.c_str(), pw.c_str());
}
#endif

void WifiBoard::StartWifiConfigMode() {
    in_config_mode_ = true;
    esp_timer_stop(config_retry_timer_);
    if (auto_retry_) {
        esp_timer_start_periodic(config_retry_timer_, CONFIG_RETRY_SEC * 1000000ULL);
    }
    // The setup card and its sound appear once; a retry that ends up here again shows the card quietly.
    const bool announce = !config_announced_;
    config_announced_ = true;
    // Transition to wifi configuring state
    Application::GetInstance().SetDeviceState(kDeviceStateWifiConfiguring);
#ifdef CONFIG_USE_HOTSPOT_WIFI_PROVISIONING
    auto& wifi_manager = WifiManager::GetInstance();

    wifi_manager.StartConfigAp();

#if CONFIG_LUMI_EYES
    // A phone joining or leaving the hotspot switches the card between the two QRs (see LumiSetupQr).
    static bool hooked = false;
    if (!hooked) {
        hooked = true;
        esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, [](void*, esp_event_base_t, int32_t id, void*) {
            if (id != WIFI_EVENT_AP_STACONNECTED && id != WIFI_EVENT_AP_STADISCONNECTED) return;
            bool joined = id == WIFI_EVENT_AP_STACONNECTED;
            wifi_sta_list_t list;
            if (!joined && esp_wifi_ap_get_sta_list(&list) == ESP_OK) joined = list.num > 0;
            Application::GetInstance().Schedule([joined]() {
                if (Application::GetInstance().GetDeviceState() == kDeviceStateWifiConfiguring) LumiSetupQr(joined);
            });
        }, nullptr);
    }
#endif

    // Show config prompt after a short delay
    Application::GetInstance().Schedule([&wifi_manager, announce]() {
#if CONFIG_LUMI_EYES
        // Lumi: QR first, text only when the screen is too small for one. Skip it if setup already ended meanwhile
        // (the card would stay up: the face only removes it on a state change).
        if (Application::GetInstance().GetDeviceState() != kDeviceStateWifiConfiguring) return;
        if (LumiSetupQr(false)) {
            Board::GetInstance().GetDisplay()->SetStatus(Lang::Strings::WIFI_CONFIG_MODE);
            if (announce) Application::GetInstance().PlaySound(Lang::Sounds::OGG_WIFICONFIG);
            return;
        }
#endif
        std::string hint = Lang::Strings::CONNECT_TO_HOTSPOT;
        hint += wifi_manager.GetApSsid();
        hint += strncmp(Lang::CODE, "ko", 2) == 0 ? " (비밀번호 " : " (password ";
        hint += wifi_manager.GetApPassword();
        hint += ")";
        hint += Lang::Strings::ACCESS_VIA_BROWSER;
        hint += wifi_manager.GetApWebUrl();

        Application::GetInstance().Alert(Lang::Strings::WIFI_CONFIG_MODE, hint.c_str(), "gear",
                                     announce ? Lang::Sounds::OGG_WIFICONFIG : std::string_view());
        // No screen or a screen too small for the QR: say the password with the same digit sounds as the activation code.
        if (announce) Application::GetInstance().PlayDigits(wifi_manager.GetApPassword());
    });
#elif CONFIG_USE_ESP_BLUFI_WIFI_PROVISIONING
    (void)announce;
    auto &blufi = Blufi::GetInstance();
    // initialize esp-blufi protocol
    blufi.init();
#endif
}

void WifiBoard::EnterWifiConfigMode() {
    ESP_LOGI(TAG, "EnterWifiConfigMode called");
    auto_retry_ = false;  // the user asked for setup: the hotspot stays until they are done
    GetDisplay()->ShowNotification(Lang::Strings::ENTERING_WIFI_CONFIG_MODE);

    auto& app = Application::GetInstance();
    auto state = app.GetDeviceState();

    if (state == kDeviceStateSpeaking || state == kDeviceStateNotifying ||
        state == kDeviceStateListening || state == kDeviceStateIdle) {
        // Reset protocol (close audio channel, reset protocol)
        Application::GetInstance().ResetProtocol();

        xTaskCreate([](void* arg) {
            auto* board = static_cast<WifiBoard*>(arg);

            // Wait for 1 second to allow speaking to finish gracefully
            vTaskDelay(pdMS_TO_TICKS(1000));

            // Stop any ongoing connection attempt
            esp_timer_stop(board->connect_timer_);
            WifiManager::GetInstance().StopStation();

            // Enter config mode
            board->StartWifiConfigMode();

            vTaskDelete(NULL);
        }, "wifi_cfg_delay", 4096, this, 2, NULL);
        return;
    }

    if (state != kDeviceStateStarting) {
        ESP_LOGE(TAG, "EnterWifiConfigMode called but device state is not starting or speaking, device state: %d", state);
        return;
    }

    // Stop any ongoing connection attempt
    esp_timer_stop(connect_timer_);
    WifiManager::GetInstance().StopStation();

    StartWifiConfigMode();
}

bool WifiBoard::IsInWifiConfigMode() const {
    return WifiManager::GetInstance().IsConfigMode();
}

NetworkInterface* WifiBoard::GetNetwork() {
    static EspNetwork network;
    return &network;
}

const char* WifiBoard::GetNetworkStateIcon() {
    auto& wifi = WifiManager::GetInstance();

    if (wifi.IsConfigMode()) {
        return MATERIAL_SYMBOLS_WIFI;
    }
    if (!wifi.IsConnected()) {
        return MATERIAL_SYMBOLS_WIFI_OFF;
    }

    int rssi = wifi.GetRssi();
    if (rssi >= -65) {
        return MATERIAL_SYMBOLS_WIFI;
    } else if (rssi >= -75) {
        return MATERIAL_SYMBOLS_WIFI_2_BAR;
    }
    return MATERIAL_SYMBOLS_WIFI_1_BAR;
}

std::string WifiBoard::GetBoardJson() {
    auto& wifi = WifiManager::GetInstance();
    std::string json = R"({"type":")" + std::string(BOARD_TYPE) + R"(",)";
    json += R"("name":")" + std::string(BOARD_NAME) + R"(",)";
    json += R"("manufacturer":")" + std::string(BOARD_MANUFACTURER) + R"(",)";

    if (!wifi.IsConfigMode()) {
        json += R"("ssid":")" + wifi.GetSsid() + R"(",)";
        json += R"("rssi":)" + std::to_string(wifi.GetRssi()) + R"(,)";
        json += R"("channel":)" + std::to_string(wifi.GetChannel()) + R"(,)";
        json += R"("ip":")" + wifi.GetIpAddress() + R"(",)";
    }

    json += R"("mac":")" + SystemInfo::GetMacAddress() + R"("})";
    return json;
}

void WifiBoard::SetPowerSaveLevel(PowerSaveLevel level) {
    WifiPowerSaveLevel wifi_level;
    switch (level) {
        case PowerSaveLevel::LOW_POWER:
            wifi_level = WifiPowerSaveLevel::LOW_POWER;
            break;
        case PowerSaveLevel::BALANCED:
            wifi_level = WifiPowerSaveLevel::BALANCED;
            break;
        case PowerSaveLevel::PERFORMANCE:
        default:
            wifi_level = WifiPowerSaveLevel::PERFORMANCE;
            break;
    }
    WifiManager::GetInstance().SetPowerSaveLevel(wifi_level);
}

std::string WifiBoard::GetDeviceStatusJson() {
    auto& board = Board::GetInstance();
    auto root = cJSON_CreateObject();

    // Audio speaker
    auto audio_speaker = cJSON_CreateObject();
    if (auto codec = board.GetAudioCodec()) {
        cJSON_AddNumberToObject(audio_speaker, "volume", codec->output_volume());
    }
    cJSON_AddItemToObject(root, "audio_speaker", audio_speaker);

    // Screen
    auto screen = cJSON_CreateObject();
    if (auto backlight = board.GetBacklight()) {
        cJSON_AddNumberToObject(screen, "brightness", backlight->brightness());
    }
    if (auto display = board.GetDisplay(); display && display->height() > 64) {
        if (auto theme = display->GetTheme()) {
            cJSON_AddStringToObject(screen, "theme", theme->name().c_str());
        }
    }
    cJSON_AddItemToObject(root, "screen", screen);

    // Battery
    int level = 0;
    bool charging = false, discharging = false;
    if (board.GetBatteryLevel(level, charging, discharging)) {
        auto battery = cJSON_CreateObject();
        cJSON_AddNumberToObject(battery, "level", level);
        cJSON_AddBoolToObject(battery, "charging", charging);
        cJSON_AddItemToObject(root, "battery", battery);
    }

    // Network
    auto& wifi = WifiManager::GetInstance();
    auto network = cJSON_CreateObject();
    cJSON_AddStringToObject(network, "type", "wifi");
    cJSON_AddStringToObject(network, "ssid", wifi.GetSsid().c_str());
    int rssi = wifi.GetRssi();
    const char* signal = rssi >= -60 ? "strong" : (rssi >= -70 ? "medium" : "weak");
    cJSON_AddStringToObject(network, "signal", signal);
    cJSON_AddItemToObject(root, "network", network);

    // Chip temperature
    float temp = 0.0f;
    if (board.GetTemperature(temp)) {
        auto chip = cJSON_CreateObject();
        cJSON_AddNumberToObject(chip, "temperature", temp);
        cJSON_AddItemToObject(root, "chip", chip);
    }

    AddSystemStatus(root);

    auto str = cJSON_PrintUnformatted(root);
    std::string result(str);
    cJSON_free(str);
    cJSON_Delete(root);
    return result;
}
