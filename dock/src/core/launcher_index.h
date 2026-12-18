#pragma once

#include "desktop_apps.h"

#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>

namespace liquiddock {

struct LauncherRow {
    DesktopEntry app;
    int64_t added = 0;
    int64_t used = 0;

    bool fresh() const { return added > 0 && !used; }
    std::string iconKey() const { return app.icon.empty() ? "__fb_" + app.name : app.icon; }
};

class LauncherIndex {
public:
    using Icon = std::shared_ptr<cairo_surface_t>;
    struct Update {
        std::unique_ptr<AppCatalog> catalog;
        std::optional<std::vector<LauncherRow>> rows;
        std::unordered_map<std::string, Icon> icons;
        bool complete = true;
    };

    LauncherIndex();
    ~LauncherIndex();
    int fd() const { return m_socket[0]; }
    int receiptFd() const { return m_socket[1]; }
    void refresh();
    void search(const std::string &query);
    void recordUse(const std::string &id);
    void loadIcons(std::vector<LauncherRow> visible);
    Update take();

private:
    void run();
    void notify();
    int m_socket[2]{};
    std::mutex m_mutex;
    std::condition_variable m_wake;
    bool m_stop = false, m_refresh = true, m_search = true;
    uint64_t m_version = 0;
    std::string m_query;
    std::vector<std::string> m_uses;
    std::vector<LauncherRow> m_visible;
    Update m_update;
    std::thread m_thread;
};

} // namespace liquiddock
