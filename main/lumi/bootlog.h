#pragma once
#include <string>

// Records why the board last restarted and reports it on the next update check in a "Lumi-Boot" header: the reset
// reason and, for a crash, the task, exception and address, plus the run's lowest free internal RAM and the audio
// task's unused stack.
namespace lumi {
// Reads and clears what the previous run left in RTC memory (kept across a crash or restart, not a power cut). Call first in app_main.
void BootlogStart();
// Call after the audio engine is up. Stamps the run's numbers once a second (uptime, state, lowest free RAM, audio task stack).
void BootlogWatch();
// "r=panic up=37 st=idle ram=10432/3120 afe=212 t=audio_afe x=fault pc=4201abcd ..." ("" before BootlogStart).
const std::string& BootReport();
// True after 3 crashes in a row, each soon after boot. A safe boot skips the wake-word model so a board that cannot
// run it stays usable (button and phone still work); the report carries safe=1. Cleared after 10 calm minutes.
bool SafeBoot();
}  // namespace lumi
