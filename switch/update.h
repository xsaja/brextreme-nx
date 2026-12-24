#pragma once
// New versions from the console itself: GitHub's latest release of this project against the one running, and, when the
// player asks for it in the menu, its NRO downloaded, checked and put in place. The way of NFSMW-NX's updater
// (StevensND, GPL-3.0): nothing downloads by itself, and the installed program is not touched until the new one is on
// the SD card and its SHA-256 is the one GitHub publishes.
#include <cstdint>
#include <string>

namespace update {

enum class Stage { Idle, Checking, UpToDate, CheckFailed, Available, Downloading, Ready, DownloadFailed };

struct Status {
    Stage stage = Stage::Idle;
    std::string version;  // the published one, once known
    uint64_t bytes = 0, done = 0;
};

const char* Version();  // the one running
// its own thread; nro is the program's path, ask looks for a new version a little after the start.
// force offers the published version whatever its number (update_test in the settings, for trying the updater)
void Start(const std::string& nro, bool ask, bool force);
Stage Now();
Status Get();
void Check();
void Download();
void Cancel();

}  // namespace update
