#pragma once

#include <cairo.h>
#include <string>
#include <unordered_map>
#include <vector>

namespace liquiddock {

struct DesktopEntry {
    std::string id;          // e.g. "org.kde.dolphin" or "org.telegram.desktop"
    std::string name;        // display name
    std::string icon;        // icon name or absolute path
    std::string exec;        // command line
    std::string wm_class;    // StartupWMClass (lowercased)
    bool visible = true;
    bool operator==(const DesktopEntry &) const = default;
    std::string desktopPath; // full path to .desktop file
};

class AppCatalog {
public:
    explicit AppCatalog(bool scanImmediately = true);
    AppCatalog(const AppCatalog &) = delete;
    AppCatalog &operator=(const AppCatalog &) = delete;
    static std::vector<std::string> applicationDirs();
    void swapIndex(AppCatalog &other);
    ~AppCatalog();

    void scan();
    void rescanIfChanged();
    const std::vector<DesktopEntry> &entries() const { return m_entries; }
    const DesktopEntry *findByAppId(const std::string &appId) const;
    const DesktopEntry *findByWindow(const std::string &appId,
                                     const std::string &resourceName,
                                     const std::string &title) const;
    bool matchesPinned(const std::string &pinId,
                       const std::string &appId,
                       const std::string &resourceName,
                       const std::string &title) const;

    void launch(const DesktopEntry &entry, int receiptFd) const;
    void launchById(const std::string &appId, int receiptFd) const;

    cairo_surface_t *getIconSurface(const std::string &iconName, const std::string &fallbackLabel = "?");
    void clearIconCache();

private:
    std::string detectIconTheme() const;
    std::string resolveIconPath(const std::string &iconName) const;
    std::string resolveSingleName(const std::string &name) const;
    cairo_surface_t *loadIconFile(const std::string &path, int targetSize) const;
    cairo_surface_t *makeFallbackIcon(const std::string &label, int targetSize) const;

    std::string m_iconTheme;
    std::unordered_map<std::string, long long> m_dirMtimes;
    std::vector<DesktopEntry> m_entries;
    std::unordered_map<std::string, size_t> m_byId;
    std::unordered_map<std::string, size_t> m_byWmClass;
    std::unordered_map<std::string, cairo_surface_t *> m_iconCache;
};

} // namespace liquiddock
