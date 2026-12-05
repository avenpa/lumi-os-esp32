#include "bootlog.h"

#include <cstdio>
#include <cstring>
#include <esp_attr.h>
#include <esp_heap_caps.h>
#include <esp_log.h>
#include <esp_system.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <esp_private/panic_internal.h>
#if __XTENSA__
#include <xtensa_context.h>
#endif

#include "application.h"
#include "settings.h"

#define TAG "LumiBoot"

namespace {
constexpr uint32_t kMagic = 0x4c554d33;  // "LUM3"
constexpr int kSafeAfter = 3;             // crashes in a row, each within kEarlyS of its start
constexpr uint32_t kEarlyS = 300;
constexpr uint32_t kCalmS = 600;          // this long up without a crash: the count starts over

// The run before this one, as it was a second before it ended (stamped once a second), and its crash (written by the panic handler).
struct Rec {
    uint32_t magic;
    uint32_t up_s;        // uptime at the last stamp
    uint32_t ram_free;    // free internal RAM then
    uint32_t ram_min;     // the lowest free internal RAM of the run
    uint32_t afe_stack;   // the audio task's stack never used (bytes); 0 = not known
    uint32_t psram_free;
    uint8_t state;        // DeviceState
    uint8_t crashed;      // 1: the fields below are this run's crash
    uint8_t exc;          // panic_exception_t
    uint8_t core;
    uint32_t pc, cause, vaddr, ra;
    char task[16];
    char why[72];
};
RTC_NOINIT_ATTR Rec s_rec;

std::string s_report;
bool s_safe = false;
int s_crashes = 0;
esp_timer_handle_t s_timer = nullptr;
TaskHandle_t s_afe = nullptr;

const char* ResetName(esp_reset_reason_t r) {
    switch (r) {
        case ESP_RST_POWERON: return "power";
        case ESP_RST_EXT: return "ext";
        case ESP_RST_SW: return "sw";
        case ESP_RST_PANIC: return "panic";
        case ESP_RST_INT_WDT: return "int_wdt";
        case ESP_RST_TASK_WDT: return "task_wdt";
        case ESP_RST_WDT: return "wdt";
        case ESP_RST_DEEPSLEEP: return "sleep";
        case ESP_RST_BROWNOUT: return "brownout";
        case ESP_RST_USB: return "usb";
        case ESP_RST_JTAG: return "jtag";
        case ESP_RST_PWR_GLITCH: return "glitch";
        case ESP_RST_CPU_LOCKUP: return "lockup";
        default: return "other";
    }
}

const char* ExcName(uint8_t e) {
    switch (e) {
        case PANIC_EXCEPTION_DEBUG: return "debug";
        case PANIC_EXCEPTION_IWDT: return "iwdt";
        case PANIC_EXCEPTION_TWDT: return "twdt";
        case PANIC_EXCEPTION_ABORT: return "abort";
        default: return "fault";
    }
}

const char* StateName(uint8_t s) {
    switch (s) {
        case kDeviceStateStarting: return "start";
        case kDeviceStateWifiConfiguring: return "wifi";
        case kDeviceStateIdle: return "idle";
        case kDeviceStateConnecting: return "conn";
        case kDeviceStateListening: return "listen";
        case kDeviceStateSpeaking: return "speak";
        case kDeviceStateNotifying: return "notify";
        case kDeviceStateUpgrading: return "upgrade";
        case kDeviceStateActivating: return "activate";
        case kDeviceStateAudioTesting: return "test";
        case kDeviceStateFatalError: return "fatal";
        default: return "unknown";
    }
}

// A header value: printable ASCII, no quotes or semicolons that would read as structure.
void Clean(char* s, size_t n) {
    for (size_t i = 0; i < n && s[i]; i++) {
        const unsigned char c = s[i];
        if (c < 0x20 || c > 0x7e || c == '"' || c == ';') s[i] = ' ';
        if (c == ' ') s[i] = '_';
    }
}

void Stamp(void*) {
    s_rec.magic = kMagic;
    s_rec.up_s = (uint32_t)(esp_timer_get_time() / 1000000);
    s_rec.ram_free = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    s_rec.ram_min = heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL);
    s_rec.psram_free = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    if (s_afe == nullptr) s_afe = xTaskGetHandle("audio_afe");
    if (s_afe != nullptr) s_rec.afe_stack = uxTaskGetStackHighWaterMark(s_afe);  // bytes on ESP-IDF (StackType_t is a byte)
    s_rec.state = (uint8_t)Application::GetInstance().GetDeviceState();
    if (s_rec.up_s % 60 == 5) {
        ESP_LOGI(TAG, "up %u s, %s: internal RAM %u free (lowest %u), audio stack %u unused, PSRAM %u KB free", (unsigned)s_rec.up_s,
                 StateName(s_rec.state), (unsigned)s_rec.ram_free, (unsigned)s_rec.ram_min, (unsigned)s_rec.afe_stack,
                 (unsigned)(s_rec.psram_free / 1024));
    }
    if (s_crashes > 0 && s_rec.up_s >= kCalmS) {  // calm for 10 minutes: the crashes before don't count any more
        s_crashes = 0;
        Settings("lumi", true).SetInt("crash_n", 0);
        ESP_LOGI(TAG, "up %u s without a crash: the count starts over", (unsigned)s_rec.up_s);
    }
}
}  // namespace

// Every panic (a fault, abort() and failed asserts, a stack overflow, the interrupt watchdog) goes through esp_panic_handler,
// which prints it to the serial port and restarts. Before that: what it was, into RTC memory, for the next boot to say.
extern "C" void __real_esp_panic_handler(panic_info_t* info);
extern "C" void IRAM_ATTR __wrap_esp_panic_handler(panic_info_t* info) {
    s_rec.crashed = 1;
    s_rec.exc = (uint8_t)info->exception;
    s_rec.core = (uint8_t)info->core;
    s_rec.pc = (uint32_t)info->addr;
    s_rec.cause = s_rec.vaddr = s_rec.ra = 0;
    s_rec.task[0] = s_rec.why[0] = 0;
#if __XTENSA__
    if (info->frame != nullptr) {
        const XtExcFrame* f = static_cast<const XtExcFrame*>(info->frame);
        s_rec.pc = f->pc;
        s_rec.cause = f->exccause;
        s_rec.vaddr = f->excvaddr;
        s_rec.ra = f->a0;
    }
#endif
    // The words may be in flash: panicHandler turned its cache back on before this (panic_enable_cache). Last, after the numbers above.
    TaskHandle_t t = xTaskGetCurrentTaskHandleForCore(info->core);
    const char* n = t ? pcTaskGetName(t) : nullptr;
    if (n) strlcpy(s_rec.task, n, sizeof(s_rec.task));
    const char* w = (g_panic_abort && g_panic_abort_details) ? g_panic_abort_details : info->reason;
    if (w) strlcpy(s_rec.why, w, sizeof(s_rec.why));
    __real_esp_panic_handler(info);
}

namespace lumi {

void BootlogStart() {
    const esp_reset_reason_t r = esp_reset_reason();
    // RTC memory keeps the record over a crash, a watchdog and a restart; after a power cut it is noise (the magic says which)
    const bool kept = s_rec.magic == kMagic && r != ESP_RST_POWERON;
    const bool crash = r == ESP_RST_PANIC || r == ESP_RST_INT_WDT || r == ESP_RST_TASK_WDT || r == ESP_RST_WDT ||
                       r == ESP_RST_BROWNOUT || r == ESP_RST_CPU_LOCKUP;
    const bool early = !kept || s_rec.up_s < kEarlyS;

    {
        Settings s("lumi", true);
        const int was = s.GetInt("crash_n", 0);
        // a crash soon after its start counts; a restart of its own (an update, new models) leaves the count; anything else ends it
        s_crashes = crash && early ? was + 1 : (r == ESP_RST_SW ? was : 0);
        if (s_crashes != was) s.SetInt("crash_n", s_crashes);
    }
    s_safe = s_crashes >= kSafeAfter;

    char buf[320];
    int n = snprintf(buf, sizeof(buf), "r=%s n=%d safe=%d", ResetName(r), s_crashes, s_safe ? 1 : 0);
    if (kept && n > 0 && n < (int)sizeof(buf)) {
        n += snprintf(buf + n, sizeof(buf) - n, " up=%u st=%s ram=%u/%u afe=%u ps=%u", (unsigned)s_rec.up_s, StateName(s_rec.state),
                      (unsigned)s_rec.ram_free, (unsigned)s_rec.ram_min, (unsigned)s_rec.afe_stack, (unsigned)(s_rec.psram_free / 1024));
        if (s_rec.crashed && n > 0 && n < (int)sizeof(buf)) {
            s_rec.task[sizeof(s_rec.task) - 1] = 0;
            s_rec.why[sizeof(s_rec.why) - 1] = 0;
            Clean(s_rec.task, sizeof(s_rec.task));
            Clean(s_rec.why, sizeof(s_rec.why));
            snprintf(buf + n, sizeof(buf) - n, " t=%s c%u x=%s pc=%08x ec=%u va=%08x ra=%08x why=%s", s_rec.task[0] ? s_rec.task : "-",
                     (unsigned)s_rec.core, ExcName(s_rec.exc), (unsigned)s_rec.pc, (unsigned)s_rec.cause, (unsigned)s_rec.vaddr,
                     (unsigned)s_rec.ra, s_rec.why[0] ? s_rec.why : "-");
        }
    }
    s_report = buf;
    if (crash) ESP_LOGW(TAG, "last run: %s", s_report.c_str());
    else ESP_LOGI(TAG, "last run: %s", s_report.c_str());
    if (s_safe) ESP_LOGW(TAG, "%d crashes in a row soon after starting: this boot runs without its name model", s_crashes);

    memset(&s_rec, 0, sizeof(s_rec));
    s_rec.magic = kMagic;
}

void BootlogWatch() {
    if (s_timer != nullptr) return;
    const esp_timer_create_args_t a = {
        .callback = Stamp,
        .arg = nullptr,
        .dispatch_method = ESP_TIMER_TASK,
        .name = "lumi_boot",
        .skip_unhandled_events = true,
    };
    if (esp_timer_create(&a, &s_timer) != ESP_OK || esp_timer_start_periodic(s_timer, 1000 * 1000) != ESP_OK) {
        ESP_LOGW(TAG, "no stamp timer: a crash will be told without its numbers");
        return;
    }
    Stamp(nullptr);
}

const std::string& BootReport() { return s_report; }

bool SafeBoot() { return s_safe; }

}  // namespace lumi
