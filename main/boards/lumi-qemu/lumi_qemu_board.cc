// Lumi in QEMU (Espressif qemu-system-xtensa -M esp32s3): the bread-compact-wifi-lcd board as far as the firmware can
// tell, for running it without hardware. Same chip, same 240x320 screen size, same LVGL buffers (SpiLcdDisplay, 20 lines,
// one buffer, RGB565 byte-swapped as for an ST7789). What QEMU has instead of the real parts:
//   screen   a 240x320 framebuffer in PSRAM (RGB565, byte-swapped as the ST7789 takes it) that the emulator host reads
//            (lumi_fb, lumi_fb_seq: QMP memsave), behind a panel and panel IO that take as long as the board's SPI bus would:
//            40 MHz, 16 bits a pixel, one transfer at a time, done-callback when the bytes would have gone (as SPI DMA does).
//            So LVGL waits for the "bus" as on the board, and the frame rate includes the transfer time. The copy into the
//            framebuffer is the one thing the board does not do with its CPU (its DMA reads the buffer), so the CPU load is
//            slightly higher here. (QEMU's own virtual RGB panel crashed QEMU without a display backend and rejected some
//            writes, so it is not used.)
//   network  QEMU's Ethernet (open_eth, user networking: the host is 10.0.2.2) instead of Wi-Fi.
//   sound    no hardware: a codec that returns silence and accepts playback at the sample rate (blocking like I2S DMA), so the
//            audio tasks run at their real pace. For tests it can bridge to the host instead (off unless the flash's NVS says
//            so: namespace "qemu", key "audio" = a TCP port on 10.0.2.2): the host sends the microphone (16 kHz PCM) and a
//            button, and receives what the speaker plays (24 kHz PCM). Frames: [type u8][length u16 LE][bytes]; 1 mic,
//            2 button, 3 speaker.
// It prints "LUMIPERF ..." every 2 s: frames, SPI busy share, free CPU per core (FreeRTOS run-time stats).
#include "board.h"
#include "audio_codec.h"
#include "display/lcd_display.h"
#include "application.h"
#include "system_info.h"
#include "config.h"
#include "settings.h"

#include <esp_log.h>
#include <esp_timer.h>
#include <esp_heap_caps.h>
#include <esp_netif.h>
#include <esp_event.h>
#include <esp_eth.h>
#include <esp_network.h>
#include <material_symbols.h>
#include <esp_lcd_panel_interface.h>
#include <esp_lcd_panel_io_interface.h>
#include <esp_lcd_panel_ops.h>
#include <esp_lvgl_port.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <freertos/stream_buffer.h>
#include <lwip/sockets.h>
#include <esp_freertos_hooks.h>
#include <esp_attr.h>
#include <cJSON.h>
#include <algorithm>
#include <atomic>
#include <cstring>
#include <vector>

#define TAG "LumiQemu"

// ---------- the screen: QEMU's panel, as slow as the board's SPI ----------
// What the emulator host reads: the screen and a counter of changes to it.
extern "C" {
uint16_t* volatile lumi_fb __attribute__((used)) = nullptr;
volatile uint32_t lumi_fb_seq __attribute__((used)) = 0;
}

namespace {
struct TimedIo {
    esp_lcd_panel_io_t base;
    esp_lcd_panel_io_color_trans_done_cb_t done = nullptr;
    void* done_ctx = nullptr;
};
struct TimedPanel {
    esp_lcd_panel_t base;
    TimedIo* io = nullptr;
    esp_timer_handle_t timer = nullptr;
    int64_t busy_until = 0;    // the "bus" is busy until then (µs, esp_timer time)
    std::atomic<int> pending{0};
};
TimedIo s_io;
TimedPanel s_panel;
std::atomic<uint32_t> s_flushes{0}, s_frames{0};
std::atomic<int64_t> s_bus_us{0};
constexpr int SPI_HZ = 40 * 1000 * 1000;   // io_config.pclk_hz of bread-compact-wifi-lcd
constexpr int SPI_SETUP_US = 12;           // CASET/RASET/RAMWR commands before the pixels (3 small transactions)

void TransferDone(void*) {
    auto* p = &s_panel;
    while (p->pending.load() > 0) {
        p->pending--;
        if (p->io->done) p->io->done(&p->io->base, nullptr, p->io->done_ctx);
    }
}
esp_err_t IoRegister(esp_lcd_panel_io_t* io, const esp_lcd_panel_io_callbacks_t* cbs, void* ctx) {
    auto* t = reinterpret_cast<TimedIo*>(io);
    t->done = cbs->on_color_trans_done; t->done_ctx = ctx;
    return ESP_OK;
}
esp_err_t IoNop(esp_lcd_panel_io_t*, int, const void*, size_t) { return ESP_OK; }
esp_err_t IoRx(esp_lcd_panel_io_t*, int, void*, size_t) { return ESP_OK; }
esp_err_t IoDel(esp_lcd_panel_io_t*) { return ESP_OK; }

esp_err_t PanelDraw(esp_lcd_panel_t* panel, int x1, int y1, int x2, int y2, const void* data) {
    auto* p = reinterpret_cast<TimedPanel*>(panel);
    if (lumi_fb && x1 >= 0 && y1 >= 0 && x2 <= DISPLAY_WIDTH && y2 <= DISPLAY_HEIGHT && x1 < x2 && y1 < y2) {
        const uint16_t* src = static_cast<const uint16_t*>(data);
        for (int y = y1; y < y2; y++, src += x2 - x1) memcpy(&lumi_fb[y * DISPLAY_WIDTH + x1], src, (x2 - x1) * 2);
        lumi_fb_seq = lumi_fb_seq + 1;
    }
    esp_err_t r = ESP_OK;  // what the board's bus would take:
    int64_t bytes = int64_t(x2 - x1) * (y2 - y1) * 2, us = SPI_SETUP_US + bytes * 8 * 1000000 / SPI_HZ;
    int64_t now = esp_timer_get_time(), start = p->busy_until > now ? p->busy_until : now;
    p->busy_until = start + us;
    s_bus_us += us; s_flushes++;
    p->pending++;
    esp_timer_stop(p->timer);
    esp_timer_start_once(p->timer, p->busy_until - now);
    return r;
}
esp_err_t PanelPass(esp_lcd_panel_t*) { return ESP_OK; }
esp_err_t PanelBool(esp_lcd_panel_t*, bool) { return ESP_OK; }
esp_err_t PanelBool2(esp_lcd_panel_t*, bool, bool) { return ESP_OK; }
esp_err_t PanelGap(esp_lcd_panel_t*, int, int) { return ESP_OK; }

void CountFrame(lv_event_t*) { s_frames++; }
}  // namespace

// The device's clock, readable by the emulator host (QMP memsave of this symbol's address). The host pauses and
// resumes QEMU so this stays in step with the wall clock (QEMU runs with -icount sleep=off: idle time is skipped, busy time is 4 ns per instruction).
extern "C" { volatile int64_t lumi_guest_us __attribute__((used)) = 0; }
static void IRAM_ATTR GuestClockTick() { lumi_guest_us = esp_timer_get_time(); }

static std::atomic<bool> s_net_up{false};  // the Ethernet has its address (sockets before that abort in lwIP)

// ---------- sound: silence at the real pace, or the host's bridge (tests) ----------
class SilentCodec : public AudioCodec {
public:
    SilentCodec(int in_rate, int out_rate) {
        duplex_ = true; input_reference_ = false; input_channels_ = 1;
        input_sample_rate_ = in_rate; output_sample_rate_ = out_rate;
        Settings q("qemu", false);
        port_ = q.GetInt("audio", 0);
        if (port_ > 0) {
            // 10 s of microphone, kept in PSRAM (a 320 KB stream buffer from the FreeRTOS heap would be internal RAM, and that allocation failed).
            const size_t n = in_rate * 2 * 10;
            static StaticStreamBuffer_t sb;
            auto* store = static_cast<uint8_t*>(heap_caps_malloc(n + 1, MALLOC_CAP_SPIRAM));
            if (store) mic_ = xStreamBufferCreateStatic(n, 2, store, &sb);
            if (mic_) {
                xTaskCreate(BridgeTask, "qemu_audio", 4096, this, 3, nullptr);
                ESP_LOGI(TAG, "audio bridge on host port %d", port_);
            } else {
                ESP_LOGE(TAG, "audio bridge: no memory");
            }
        }
    }
private:
    int port_ = 0;
    StreamBufferHandle_t mic_ = nullptr;
    std::atomic<int> sock_{-1};
    std::atomic<int64_t> last_rx_us_{0};

    static bool RecvAll(int s, void* p, size_t n) {
        auto* b = static_cast<uint8_t*>(p);
        while (n) { int r = recv(s, b, n, 0); if (r <= 0) return false; b += r; n -= r; }
        return true;
    }
    static void BridgeTask(void* arg) {
        auto* self = static_cast<SilentCodec*>(arg);
        static uint8_t buf[4096];
        while (!s_net_up) vTaskDelay(pdMS_TO_TICKS(500));
        for (;;) {
            int s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
            sockaddr_in a = {};
            a.sin_family = AF_INET; a.sin_port = htons(self->port_); a.sin_addr.s_addr = inet_addr("10.0.2.2");
            if (s >= 0 && connect(s, (sockaddr*)&a, sizeof a) == 0) {
                ESP_LOGI(TAG, "audio bridge connected");
                self->sock_ = s;
                uint8_t h[3];
                while (RecvAll(s, h, 3)) {
                    size_t n = h[1] | (h[2] << 8);
                    if (n > sizeof buf || !RecvAll(s, buf, n)) break;
                    // With the microphone off (asleep, no conversation) what the host sends is dropped, as on a real board. Keeping it
                    // would flood the AFE feed when the mic came on, and old words would reach the server.
                    if (h[0] == 1 && self->input_enabled()) { xStreamBufferSend(self->mic_, buf, n & ~1u, pdMS_TO_TICKS(500)); self->last_rx_us_ = esp_timer_get_time(); }
                    else if (h[0] == 2) Application::GetInstance().ToggleChatState();
                }
                self->sock_ = -1;
                ESP_LOGW(TAG, "audio bridge closed");
            }
            if (s >= 0) close(s);
            vTaskDelay(pdMS_TO_TICKS(2000));
        }
    }
    int Read(int16_t* dest, int samples) override {
        // Whole blocks only: the host sends 20 ms at a time and this reads 10 ms; a half-delivered block padded with zeros
        // put gaps of silence inside words and degraded speech recognition. While the host is sending, wait for the rest of
        // the block (its arrival sets the pace); with nothing coming, return silence at the real pace.
        const size_t want = samples * 2;
        size_t got = 0;
        // The host is talking (a frame arrived in the last 200 ms, or one is waiting): wait for it. Checking only for waiting
        // bytes inserted 10 ms of silence whenever this read fell between two 20 ms frames, stretching the words.
        if (mic_ && (xStreamBufferBytesAvailable(mic_) > 0 || esp_timer_get_time() - last_rx_us_ < 200000)) {
            const int64_t until = esp_timer_get_time() + 60000;
            while (got < want && esp_timer_get_time() < until)
                got += xStreamBufferReceive(mic_, reinterpret_cast<uint8_t*>(dest) + got, want - got, pdMS_TO_TICKS(10));
        }
        got &= ~1u;
        std::fill(dest + got / 2, dest + samples, 0);
        if (got < want) vTaskDelay(pdMS_TO_TICKS(std::max(1, samples * 1000 / input_sample_rate_)));
        return samples;
    }
    int Write(const int16_t* data, int samples) override {
        int s = sock_;
        if (s >= 0) {  // best effort: a frame that would block is dropped whole, never cut (the host reads frames)
            for (int off = 0; off < samples;) {
                int n = std::min(samples - off, 2000);
                uint8_t h[3] = {3, (uint8_t)(n * 2), (uint8_t)((n * 2) >> 8)};
                iovec v[2] = {{h, 3}, {(void*)(data + off), (size_t)n * 2}};
                msghdr m = {}; m.msg_iov = v; m.msg_iovlen = 2;
                int r = sendmsg(s, &m, MSG_DONTWAIT);
                if (r != 3 + n * 2) { if (r > 0) shutdown(s, SHUT_RDWR); break; }  // cut mid-frame: restart the connection
                off += n;
            }
        }
        vTaskDelay(pdMS_TO_TICKS(std::max(1, samples * 1000 / output_sample_rate_)));
        return samples;
    }
};

class NoBacklight : public Backlight {  // remembers the level like the board's PWM backlight, so the page's brightness keys work
public:
    void SetBrightnessImpl(uint8_t) override {}
};

class LumiQemuBoard : public Board {
    LcdDisplay* display_ = nullptr;
    NetworkEventCallback on_net_;
    bool connected_ = false;
    std::string ip_;

    void InitializeDisplay() {
        lumi_fb = static_cast<uint16_t*>(heap_caps_calloc(DISPLAY_WIDTH * DISPLAY_HEIGHT, 2, MALLOC_CAP_SPIRAM));
        s_io.base.rx_param = IoRx; s_io.base.tx_param = IoNop; s_io.base.tx_color = IoNop; s_io.base.del = IoDel;
        s_io.base.register_event_callbacks = IoRegister;
        s_panel.io = &s_io;
        s_panel.base.draw_bitmap = PanelDraw; s_panel.base.reset = PanelPass; s_panel.base.init = PanelPass; s_panel.base.del = PanelPass;
        s_panel.base.invert_color = PanelBool; s_panel.base.mirror = PanelBool2; s_panel.base.swap_xy = PanelBool; s_panel.base.set_gap = PanelGap;
        s_panel.base.disp_on_off = PanelBool;
        esp_timer_create_args_t t = {};
        t.callback = TransferDone; t.name = "spi_sim";
        ESP_ERROR_CHECK(esp_timer_create(&t, &s_panel.timer));
        display_ = new SpiLcdDisplay(&s_io.base, &s_panel.base, DISPLAY_WIDTH, DISPLAY_HEIGHT, 0, 0, false, false, false);
        if (lvgl_port_lock(0)) {
            lv_display_add_event_cb(lv_display_get_default(), CountFrame, LV_EVENT_REFR_READY, nullptr);
            lvgl_port_unlock();
        }
    }

    static void OnGotIp(void* arg, esp_event_base_t, int32_t, void* data) {
        auto* self = static_cast<LumiQemuBoard*>(arg);
        auto* e = static_cast<ip_event_got_ip_t*>(data);
        char buf[16]; esp_ip4addr_ntoa(&e->ip_info.ip, buf, sizeof(buf));
        self->ip_ = buf; self->connected_ = true; s_net_up = true;
        ESP_LOGI(TAG, "Ethernet up: %s", buf);
        if (self->on_net_) self->on_net_(NetworkEvent::Connected, "QEMU Ethernet");
    }

    static void PerfTask(void*) {
        TaskStatus_t st[40];
        uint32_t idle_prev[2] = {0, 0}, total_prev = 0, f_prev = 0, fl_prev = 0;
        int64_t bus_prev = 0, t_prev = esp_timer_get_time();
        for (;;) {
            vTaskDelay(pdMS_TO_TICKS(2000));
            uint32_t total = 0;
            UBaseType_t n = uxTaskGetSystemState(st, 40, &total);
            uint32_t idle[2] = {0, 0};
            for (UBaseType_t i = 0; i < n; i++) {
                if (!strcmp(st[i].pcTaskName, "IDLE0")) idle[0] = st[i].ulRunTimeCounter;
                else if (!strcmp(st[i].pcTaskName, "IDLE1")) idle[1] = st[i].ulRunTimeCounter;
            }
            int64_t t = esp_timer_get_time(), dt = t - t_prev;
            uint32_t span = total - total_prev;  // run-time counter: µs of esp_timer
            uint32_t f = s_frames, fl = s_flushes; int64_t bus = s_bus_us;
            printf("LUMIPERF t=%lld fps=%.1f flushes=%lu spi_busy=%.0f%% idle0=%.0f%% idle1=%.0f%% heap=%lu psram=%lu\n",
                   (long long)(t / 1000), (f - f_prev) * 1e6 / dt, (unsigned long)(fl - fl_prev), (bus - bus_prev) * 100.0 / dt,
                   span ? (idle[0] - idle_prev[0]) * 100.0 / span : -1.0, span ? (idle[1] - idle_prev[1]) * 100.0 / span : -1.0,
                   (unsigned long)heap_caps_get_free_size(MALLOC_CAP_INTERNAL), (unsigned long)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
            idle_prev[0] = idle[0]; idle_prev[1] = idle[1]; total_prev = total; f_prev = f; fl_prev = fl; bus_prev = bus; t_prev = t;
        }
    }

public:
    LumiQemuBoard() {
        esp_register_freertos_tick_hook_for_cpu(GuestClockTick, 0);  // every tick (100 Hz) on core 0
        InitializeDisplay();
        GetBacklight()->RestoreBrightness();
        xTaskCreate(PerfTask, "lumi_perf", 3072, nullptr, 1, nullptr);
    }
    std::string GetBoardType() override { return "lumi-qemu"; }
    AudioCodec* GetAudioCodec() override {
        static SilentCodec codec(AUDIO_INPUT_SAMPLE_RATE, AUDIO_OUTPUT_SAMPLE_RATE);
        return &codec;
    }
    Display* GetDisplay() override { return display_; }
    Backlight* GetBacklight() override { static NoBacklight b; return &b; }
    NetworkInterface* GetNetwork() override { static EspNetwork network; return &network; }
    void SetNetworkEventCallback(NetworkEventCallback cb) override { on_net_ = std::move(cb); }
    void StartNetwork() override {
        ESP_ERROR_CHECK(esp_netif_init());
        esp_err_t e = esp_event_loop_create_default();
        if (e != ESP_OK && e != ESP_ERR_INVALID_STATE) ESP_ERROR_CHECK(e);
        esp_netif_config_t ncfg = ESP_NETIF_DEFAULT_ETH();
        esp_netif_t* netif = esp_netif_new(&ncfg);
        eth_mac_config_t mac_cfg = ETH_MAC_DEFAULT_CONFIG();
        eth_phy_config_t phy_cfg = ETH_PHY_DEFAULT_CONFIG();
        phy_cfg.autonego_timeout_ms = 100;
        esp_eth_mac_t* mac = esp_eth_mac_new_openeth(&mac_cfg);
        esp_eth_phy_t* phy = esp_eth_phy_new_generic(&phy_cfg);
        esp_eth_config_t cfg = ETH_DEFAULT_CONFIG(mac, phy);
        esp_eth_handle_t eth = nullptr;
        ESP_ERROR_CHECK(esp_eth_driver_install(&cfg, &eth));
        ESP_ERROR_CHECK(esp_netif_attach(netif, esp_eth_new_netif_glue(eth)));
        ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_ETH_GOT_IP, OnGotIp, this));
        if (on_net_) on_net_(NetworkEvent::Connecting, "QEMU Ethernet");
        ESP_ERROR_CHECK(esp_eth_start(eth));
    }
    const char* GetNetworkStateIcon() override { return connected_ ? MATERIAL_SYMBOLS_WIFI : MATERIAL_SYMBOLS_WIFI_OFF; }
    void SetPowerSaveLevel(PowerSaveLevel) override {}
    std::string GetBoardJson() override {
        std::string json = R"({"type":")" + std::string(BOARD_TYPE) + R"(","name":")" + std::string(BOARD_NAME) + R"(",)";
        json += R"("manufacturer":")" + std::string(BOARD_MANUFACTURER) + R"(","ssid":"qemu","rssi":-40,"channel":1,"ip":")" + ip_ + R"(",)";
        json += R"("mac":")" + SystemInfo::GetMacAddress() + R"("})";
        return json;
    }
    std::string GetDeviceStatusJson() override {
        auto root = cJSON_CreateObject();
        auto speaker = cJSON_CreateObject();
        cJSON_AddNumberToObject(speaker, "volume", GetAudioCodec()->output_volume());
        cJSON_AddItemToObject(root, "audio_speaker", speaker);
        auto screen = cJSON_CreateObject();
        cJSON_AddNumberToObject(screen, "brightness", GetBacklight()->brightness());
        if (auto theme = display_ ? display_->GetTheme() : nullptr) cJSON_AddStringToObject(screen, "theme", theme->name().c_str());
        cJSON_AddItemToObject(root, "screen", screen);
        auto net = cJSON_CreateObject();
        cJSON_AddStringToObject(net, "type", "ethernet");
        cJSON_AddStringToObject(net, "ip", ip_.c_str());
        cJSON_AddItemToObject(root, "network", net);
        AddSystemStatus(root);
        auto s = cJSON_PrintUnformatted(root);
        std::string out(s);
        cJSON_free(s); cJSON_Delete(root);
        return out;
    }
};

DECLARE_BOARD(LumiQemuBoard);

// main/CMakeLists.txt links with --wrap=adc_calc_hw_calibration_code for this board: QEMU has no ADC to calibrate (it would wait forever).
extern "C" void __wrap_adc_calc_hw_calibration_code(int, int) {}
