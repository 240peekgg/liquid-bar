#include "dock_app.h"

#include <csignal>
#include <cstring>
#include <iostream>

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
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--settings") == 0) {
            openDockSettings = true;
        }
    }

    liquiddock::DockApp app;
    g_app = &app;
    if (!app.init()) {
        std::cerr << "[liquid-dock] Initialization failed.\n";
        return 1;
    }
    if (openDockSettings) app.openDockSettings();
    int rc = app.run();
    g_app = nullptr;
    return rc;
}
