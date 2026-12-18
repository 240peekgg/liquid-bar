#include "launcher_index.h"

#include <sqlite3.h>
#include <poll.h>
#include <cassert>
#include <filesystem>
#include <fstream>
#include <iostream>

using namespace liquiddock;
namespace fs = std::filesystem;

static std::vector<LauncherRow> results(LauncherIndex &index) {
    for (;;) {
        pollfd fd{index.fd(), POLLIN, 0};
        assert(poll(&fd, 1, 5000) == 1);
        auto update = index.take();
        if (update.rows && update.complete) return std::move(*update.rows);
    }
}

int main() {
    char dir[] = "/tmp/liquid-launcher-XXXXXX";
    assert(mkdtemp(dir));
    fs::path base(dir);
    auto apps = base / "applications";
    fs::create_directories(apps);
    setenv("XDG_DATA_HOME", dir, 1);
    setenv("XDG_DATA_DIRS", dir, 1);
    setenv("XDG_STATE_HOME", dir, 1);
    auto install = [&](std::string id, std::string label, std::string extra = "") {
        std::ofstream(apps / (id + ".desktop"))
            << "[Desktop Entry]\nName=" << label << "\nType=Application\nExec=/bin/true\n" << extra;
    };
    install("alpha", "Alpha");
    install("zen", "Zen Browser");
    install("invisible", "Secret", "NoDisplay=true\nStartupWMClass=secret\n");
    for (int i = 0; i < 100; ++i) install("fixture" + std::to_string(i), "Fixture " + std::to_string(i));

    auto resources = base / "kactivitymanagerd/resources";
    fs::create_directories(resources);
    sqlite3 *db = nullptr;
    assert(sqlite3_open((resources / "database").c_str(), &db) == SQLITE_OK);
    assert(sqlite3_exec(db, "CREATE TABLE ResourceEvent(targettedResource TEXT, start INTEGER);"
                            "INSERT INTO ResourceEvent VALUES('applications:zen.desktop',10),"
                            "('applications:alpha.desktop',5),('file:///unrelated',20);",
                        nullptr, nullptr, nullptr) == SQLITE_OK);
    sqlite3_close(db);

    {
        LauncherIndex index;
        auto initial = results(index);
        assert(initial.size() >= 102);
        assert(initial[0].app.id == "zen" && initial[1].app.id == "alpha");
        for (const auto &row : initial) assert(!row.fresh() && row.app.id != "invisible");

        install("zen", "Zen Updated");
        install("new", "Маяк");
        index.refresh();
        auto changed = results(index);
        assert(changed[0].app.id == "new" && changed[0].fresh());
        assert(changed[1].app.id == "zen" && !changed[1].fresh());

        install("second", "Another App");
        index.refresh();
        auto two = results(index);
        assert(two[0].fresh() && two[1].fresh());
        index.recordUse("new");
        auto used = results(index);
        assert(used[0].app.id == "second" && used[0].fresh());
        assert(used[1].app.id == "new" && !used[1].fresh());
        assert(used[2].app.id == "zen");
        index.recordUse("alpha");
        assert(results(index)[1].app.id == "alpha");

        for (int i = 0; i < 100; ++i) index.search("fixture " + std::to_string(i));
        index.search("МАЯ");
        auto match = results(index);
        assert(match.size() == 1 && match[0].app.id == "new");
        index.loadIcons(match);
        pollfd fd{index.fd(), POLLIN, 0};
        assert(poll(&fd, 1, 5000) == 1);
        auto update = index.take();
        assert(update.icons.contains(match[0].iconKey()));
    }
    {
        LauncherIndex index;
        auto persisted = results(index);
        assert(persisted[0].app.id == "second" && persisted[0].fresh());
        assert(persisted[1].app.id == "alpha" && persisted[2].app.id == "new");
        fs::remove(apps / "second.desktop");
        index.refresh();
        assert(results(index)[0].app.id == "alpha");
    }
    fs::remove_all(base);
    std::cout << "Launcher indexing, history and search passed\n";
}
