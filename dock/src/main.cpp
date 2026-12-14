#include "dock_app.h"

#include <csignal>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <iostream>
#include <string>
#include <sys/file.h>
#include <unistd.h>

namespace {
liquiddock::DockApp *g_app = nullptr;

void handleSignal(int sig) {
    if (!g_app) return;
    if (sig == SIGUSR1) {
        g_app->signalMetaToggle();
    } else {
        g_app->stop();
    }
}
} // namespace

int main(int argc, char **argv) {
    struct sigaction sa{};
    sa.sa_handler = handleSignal;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0; // no SA_RESTART so poll() wakes immediately on SIGTERM/SIGINT/SIGUSR1
    sigaction(SIGINT, &sa, nullptr);
    sigaction(SIGTERM, &sa, nullptr);
    sigaction(SIGUSR1, &sa, nullptr);
    std::signal(SIGCHLD, SIG_IGN);

    bool openDockSettings = false;
    std::string outputOverride;
    if (const char *envOut = std::getenv("LIQUID_DOCK_OUTPUT"); envOut && envOut[0]) {
        outputOverride = envOut;
    }
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--settings") == 0) {
            openDockSettings = true;
        } else if (std::strcmp(argv[i], "--output") == 0 && i + 1 < argc) {
            outputOverride = argv[++i];
        } else if (std::strncmp(argv[i], "--output=", 9) == 0) {
            outputOverride = argv[i] + 9;
        }
    }

    // Single-instance lock per output so systemd + autostart can never spawn duplicate docks
    const char *runtimeDir = std::getenv("XDG_RUNTIME_DIR");
    std::string lockSuffix = outputOverride.empty() ? "default" : outputOverride;
    for (char &ch : lockSuffix) {
        if (ch == '/' || ch == ' ') ch = '_';
    }
    std::string lockPath = std::string(runtimeDir && runtimeDir[0] ? runtimeDir : "/tmp") +
                           "/liquid-dock-" + lockSuffix + ".lock";
    int lockFd = ::open(lockPath.c_str(), O_CREAT | O_RDWR | O_CLOEXEC, 0600);
    if (lockFd >= 0 && flock(lockFd, LOCK_EX | LOCK_NB) != 0) {
        std::cerr << "[liquid-dock] Another instance is already running for output '" << lockSuffix << "'. Exiting.\n";
        ::close(lockFd);
        return 0;
    }

    liquiddock::DockApp app;
    if (!outputOverride.empty()) app.setOutputOverride(outputOverride);
    g_app = &app;
    if (!app.init()) {
        std::cerr << "[liquid-dock] Initialization failed.\n";
        if (lockFd >= 0) ::close(lockFd);
        return 1;
    }
    if (openDockSettings) app.openDockSettings();
    int rc = app.run();
    g_app = nullptr;
    if (lockFd >= 0) ::close(lockFd);
    return rc;
}
