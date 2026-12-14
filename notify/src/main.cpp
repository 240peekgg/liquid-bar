#include "core/notify_app.h"

#include <csignal>
#include <cstdlib>
#include <cstring>
#include <string>

namespace {

liquidnotify::LiquidNotifyApp *g_app = nullptr;

void onSig(int) {
    if (g_app) g_app->stop();
}

} // namespace

int main(int argc, char **argv) {
    struct sigaction sa{};
    sa.sa_handler = onSig;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGINT, &sa, nullptr);
    sigaction(SIGTERM, &sa, nullptr);

    std::string outputOverride;
    if (const char *envOut = std::getenv("LIQUID_NOTIFY_OUTPUT"); envOut && envOut[0]) {
        outputOverride = envOut;
    } else if (const char *envDock = std::getenv("LIQUID_DOCK_OUTPUT"); envDock && envDock[0]) {
        outputOverride = envDock;
    }
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--output") == 0 && i + 1 < argc) {
            outputOverride = argv[++i];
        } else if (std::strncmp(argv[i], "--output=", 9) == 0) {
            outputOverride = argv[i] + 9;
        }
    }

    liquidnotify::LiquidNotifyApp app;
    if (!outputOverride.empty()) app.setOutputOverride(outputOverride);
    g_app = &app;
    if (!app.init()) return 1;
    int rc = app.run();
    g_app = nullptr;
    return rc;
}
