#include <esp_log.h>
#include <esp_err.h>
#include <nvs.h>
#include <nvs_flash.h>
#include <driver/gpio.h>
#include <esp_event.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include "application.h"
#include "settings.h"
#include "assets/lang_config.h"
#include "lumi/bootlog.h"

#define TAG "main"

extern "C" void app_main(void)
{
    // Initialize NVS flash for WiFi configuration
    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_LOGW(TAG, "Erasing NVS flash to fix corruption");
        ESP_ERROR_CHECK(nvs_flash_erase());
        ret = nvs_flash_init();
    }
    ESP_ERROR_CHECK(ret);
    lumi::BootlogStart();  // record why the last run ended (reported on the next update check); first, before anything else can crash

#ifdef LANG_MULTI
    {   // the language picked last (sent by the server, see lumi/link.cc), before anything is shown or said
        Settings lumi("lumi", false);
        std::string lang = lumi.GetString("lang");
        if (!lang.empty() && !Lang::Use(lang.c_str())) ESP_LOGW(TAG, "language %s is not in this build", lang.c_str());
        ESP_LOGI(TAG, "language %s", Lang::CODE);
    }
#endif

    // Initialize and run the application
    auto& app = Application::GetInstance();
    app.Initialize();
    lumi::BootlogWatch();
    app.Run();  // This function runs the main event loop and never returns
}
