#pragma once
#include <string>

// Why the board last restarted, said on its next update check (Lumi OS 0.0.3, 12-04). 0.0.2 restarted every 5 to 60 seconds on a
// real bread-compact-wifi-lcd once it was idle, and nothing of why reached the server: the serial log is on the owner's desk.
// Now each update check carries a "Lumi-Boot" header (the server's request log keeps headers): the reset reason and, for a crash,
// the task, the exception and its address, with the run's lowest free internal RAM and the audio task's unused stack before it.
namespace lumi {
// Read and clear what the last run left (RTC memory: kept across a crash or a restart, not a power cut). Call first in app_main.
void BootlogStart();
// After the audio engine is up: stamp the run's numbers once a second (uptime, state, lowest free RAM, the audio task's stack).
void BootlogWatch();
// "r=panic up=37 st=idle ram=10432/3120 afe=212 t=audio_afe x=fault pc=4201abcd ..." ("" before BootlogStart).
const std::string& BootReport();
// The last boots all crashed within minutes (3 in a row): this one starts without its name model (it still talks by its button
// and the phone), so a board that can't run it stays usable, and the report says safe=1. Back on after 10 calm minutes.
bool SafeBoot();
}  // namespace lumi
