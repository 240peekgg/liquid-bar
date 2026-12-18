#include "launcher_index.h"

#include <glib.h>
#include <fcntl.h>
#include <sqlite3.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <stdexcept>

namespace liquiddock {
namespace {

std::string fold(const std::string &text) {
    auto *lower = g_utf8_casefold(text.c_str(), -1);
    std::string result = lower ? lower : "";
    g_free(lower);
    return result;
}

struct Usage {
    int64_t added = 0, used = 0;
};

class History {
    std::unordered_map<std::string, Usage> entries;
    std::string path;
    bool initialized = false;

    void seedFromPlasma() {
        // Only application IDs and their last activation, never document URLs.
        auto dbPath = std::string(g_get_user_data_dir()) + "/kactivitymanagerd/resources/database";
        sqlite3 *db = nullptr;
        if (sqlite3_open_v2(dbPath.c_str(), &db, SQLITE_OPEN_READONLY, nullptr) == SQLITE_OK) {
            sqlite3_stmt *stmt = nullptr;
            const char *sql = "SELECT targettedResource, max(start) FROM ResourceEvent "
                              "WHERE targettedResource GLOB 'applications:*.desktop' GROUP BY targettedResource";
            if (sqlite3_prepare_v2(db, sql, -1, &stmt, nullptr) == SQLITE_OK) {
                while (sqlite3_step(stmt) == SQLITE_ROW) {
                    const char *resource = reinterpret_cast<const char *>(sqlite3_column_text(stmt, 0));
                    if (!resource) continue;
                    std::string id(resource);
                    if (!id.starts_with("applications:") || !id.ends_with(".desktop")) continue;
                    id.erase(0, sizeof("applications:") - 1);
                    id.resize(id.size() - 8);
                    auto it = entries.find(id);
                    if (it != entries.end()) it->second.used = sqlite3_column_int64(stmt, 1) * 1000000;
                }
            }
            sqlite3_finalize(stmt);
        }
        sqlite3_close(db);
    }

public:
    History() {
        path = std::string(g_get_user_state_dir()) + "/liquid-dock/launcher-history";
        std::ifstream file(path);
        std::string id;
        Usage usage;
        while (file >> std::quoted(id) >> usage.added >> usage.used) entries[id] = usage;
        initialized = !entries.empty();
    }

    bool sync(const std::vector<DesktopEntry> &apps) {
        bool changed = false;
        for (const auto &app : apps) {
            if (!app.visible || app.name.empty() || app.exec.empty()) continue;
            auto [it, inserted] = entries.try_emplace(app.id);
            if (!inserted) continue;
            changed = true;
            // Order a batch of new IDs by creation time even if package files
            // have old modification times. An upgrade keeps the original entry.
            if (initialized) {
                struct stat st{};
                it->second.added = stat(app.desktopPath.c_str(), &st) == 0
                    ? int64_t(st.st_ctim.tv_sec) * 1000000 + st.st_ctim.tv_nsec / 1000 : g_get_real_time();
            }
        }
        if (!initialized && changed) {
            seedFromPlasma();
            initialized = true;
        }
        return changed;
    }

    void mark(const std::string &id) { entries[id].used = g_get_real_time(); }

    void save() const {
        std::ostringstream data;
        for (const auto &[id, u] : entries) {
            data << std::quoted(id) << ' ' << u.added << ' ' << u.used << '\n';
        }
        auto dir = std::filesystem::path(path).parent_path();
        auto text = data.str();
        if (g_mkdir_with_parents(dir.c_str(), 0700) ||
            !g_file_set_contents_full(path.c_str(), text.data(), text.size(),
                                      G_FILE_SET_CONTENTS_CONSISTENT, 0600, nullptr)) {
            std::cerr << "[liquid-dock] Could not save launcher history\n";
        }
    }

    Usage get(const std::string &id) const {
        auto it = entries.find(id);
        return it == entries.end() ? Usage{} : it->second;
    }
};

struct IndexedApp {
    DesktopEntry app;
    std::string name, id, wmClass;
    int64_t installed;
};

struct Match {
    const IndexedApp *item;
    Usage usage;
    int score;

    bool operator<(const Match &other) const {
        if (score != other.score) return score > other.score;
        bool fresh = usage.added && !usage.used, otherFresh = other.usage.added && !other.usage.used;
        if (fresh != otherFresh) return fresh;
        if (fresh && usage.added != other.usage.added) return usage.added > other.usage.added;
        if (usage.used != other.usage.used) return usage.used > other.usage.used;
        if (item->installed != other.item->installed) return item->installed > other.item->installed;
        if (item->name != other.item->name) return item->name < other.item->name;
        return item->id < other.item->id;
    }
};

} // namespace

LauncherIndex::LauncherIndex() {
    if (socketpair(AF_UNIX, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0, m_socket))
        throw std::runtime_error("Cannot create launcher notification socket");
    m_thread = std::thread(&LauncherIndex::run, this);
}

LauncherIndex::~LauncherIndex() {
    {
        std::lock_guard lock(m_mutex);
        m_stop = true;
    }
    m_wake.notify_one();
    m_thread.join();
    close(m_socket[0]);
    close(m_socket[1]);
}

void LauncherIndex::notify() {
    // Empty datagrams wake the event loop. Nonempty ones carry a launched ID.
    while (send(receiptFd(), "", 0, MSG_NOSIGNAL) < 0 && errno == EINTR) {}
}

LauncherIndex::Update LauncherIndex::take() {
    char id[256];
    for (;;) {
        ssize_t size = recv(fd(), id, sizeof(id), 0);
        if (size < 0 && errno == EINTR) continue;
        if (size < 0) break;
        if (size > 0) recordUse(std::string(id, size));
    }
    std::lock_guard lock(m_mutex);
    Update result;
    std::swap(result, m_update);
    return result;
}

void LauncherIndex::refresh() {
    std::lock_guard lock(m_mutex);
    m_refresh = true;
    m_wake.notify_one();
}

void LauncherIndex::search(const std::string &query) {
    std::lock_guard lock(m_mutex);
    m_query = query;
    ++m_version;
    m_search = true;
    m_update.rows.reset();
    m_visible.clear();
    m_wake.notify_one();
}

void LauncherIndex::recordUse(const std::string &id) {
    if (id.empty()) return;
    std::lock_guard lock(m_mutex);
    m_uses.push_back(id);
    m_wake.notify_one();
}

void LauncherIndex::loadIcons(std::vector<LauncherRow> visible) {
    std::lock_guard lock(m_mutex);
    m_visible = std::move(visible);
    m_wake.notify_one();
}

void LauncherIndex::run() {
    History history;
    AppCatalog icons(false);
    std::vector<IndexedApp> apps;
    for (;;) {
        std::unique_lock lock(m_mutex);
        m_wake.wait(lock, [&] { return m_stop || m_refresh || m_search || !m_uses.empty() || !m_visible.empty(); });
        if (m_stop) {
            lock.unlock();
            for (const auto &id : m_uses) history.mark(id);
            if (!m_uses.empty()) history.save();
            return;
        }

        if (!m_search && !m_refresh && m_uses.empty()) {
            LauncherRow row = std::move(m_visible.back());
            m_visible.pop_back();
            lock.unlock();
            cairo_surface_t *surface = nullptr;
            try {
                surface = icons.getIconSurface(row.app.icon, row.app.name);
            } catch (const std::filesystem::filesystem_error &) {
                // Icon theme removed while scanning.
                surface = icons.getIconSurface({}, row.app.name);
            }
            if (surface) {
                Icon icon(cairo_surface_reference(surface), cairo_surface_destroy);
                lock.lock();
                m_update.icons[row.iconKey()] = std::move(icon);
                notify();
            }
            continue;
        }

        bool refresh = m_refresh;
        m_refresh = m_search = false;
        auto version = m_version;
        auto query = fold(m_query);
        std::vector<std::string> uses;
        uses.swap(m_uses);
        lock.unlock();

        bool dirty = !uses.empty();
        if (refresh) {
            auto catalog = std::make_unique<AppCatalog>(false);
            try {
                catalog->scan();
            } catch (const std::filesystem::filesystem_error &e) {
                std::cerr << "[liquid-dock] Launcher scan: " << e.what() << '\n';
                catalog.reset();
            }
            if (catalog) {
                dirty |= history.sync(catalog->entries());
                apps.clear();
                for (const auto &e : catalog->entries()) {
                    if (!e.visible || e.name.empty() || e.exec.empty()) continue;
                    struct statx info{};
                    int64_t installed = 0;
                    if (statx(AT_FDCWD, e.desktopPath.c_str(), 0, STATX_BTIME, &info) == 0)
                        installed = info.stx_btime.tv_sec * 1000000 + info.stx_btime.tv_nsec / 1000;
                    apps.push_back({e, fold(e.name), fold(e.id), fold(e.wm_class), installed});
                }
                std::lock_guard publish(m_mutex);
                m_update.catalog = std::move(catalog);
                notify();
            }
        }
        for (const auto &id : uses) history.mark(id);
        if (dirty) history.save();

        std::vector<Match> matches;
        for (const auto &item : apps) {
            int score = 0;
            if (!query.empty()) {
                if (item.name == query) score = 4;
                else if (item.name.starts_with(query)) score = 3;
                else if (item.name.find(query) != std::string::npos) score = 2;
                else if (item.id.find(query) != std::string::npos || item.wmClass.find(query) != std::string::npos) score = 1;
                else continue;
            }
            matches.push_back({&item, history.get(item.app.id), score});
        }
        auto publish = [&](size_t count) {
            std::vector<LauncherRow> rows;
            rows.reserve(count);
            for (size_t i = 0; i < count; ++i) {
                auto &m = matches[i];
                rows.push_back({m.item->app, m.usage.added, m.usage.used});
            }
            std::lock_guard guard(m_mutex);
            if (version != m_version || m_stop) return false;
            m_update.rows = std::move(rows);
            m_update.complete = count == matches.size();
            notify();
            return true;
        };
        // Rank two screens first. If the query changed, drop the rest of this job.
        constexpr size_t firstPage = 16;
        if (matches.size() > firstPage) {
            std::partial_sort(matches.begin(), matches.begin() + firstPage, matches.end());
            if (!publish(firstPage)) continue;
            std::sort(matches.begin() + firstPage, matches.end());
        } else {
            std::sort(matches.begin(), matches.end());
        }
        publish(matches.size());
    }
}

} // namespace liquiddock
