"""Replace Plasma task panels in the current user's graphical session."""

import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import time

CONFIG = Path(os.environ.get("XDG_CONFIG_HOME") or Path.home() / ".config")
BACKUPS = CONFIG / "liquid-dock-backup"
ACTIVE = BACKUPS / "active-panels.json"
TASKS = {"org.kde.plasma.icontasks", "org.kde.plasma.taskmanager"}
SHELL = ["org.kde.plasmashell", "/PlasmaShell", "org.kde.PlasmaShell"]
DBUS = ["org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus"]


def call(service, *args):
    data = subprocess.check_output(
        ["busctl", "--user", "--json=short", "call", *service, *args], timeout=15
    )
    return json.loads(data)["data"][0]


def evaluate(script):
    return json.loads(call(SHELL, "evaluateScript", "s", script))


def task_panels():
    panels = evaluate("""
        print(JSON.stringify(panels().map(function(p) {
            return {id: p.id, screen: p.screen, location: p.location,
                    widgets: p.widgets().map(function(w) { return w.type; }),
                    settings: {height: p.height, floating: p.floating, hiding: p.hiding,
                               alignment: p.alignment, opacity: p.opacity, lengthMode: p.lengthMode,
                               minimumLength: p.minimumLength, maximumLength: p.maximumLength}};
        })));
    """)
    return [p for p in panels if p["location"] == "bottom" and TASKS.intersection(p["widgets"])]


def prepare():
    targets = task_panels()
    if not targets:
        return

    # Read only the JSON object. Never execute the exported layout script.
    export = bytes(call(SHELL, "dumpCurrentLayoutJS")).decode()
    layout, _ = json.JSONDecoder().raw_decode(export[export.index("{"):])
    remaining = list(layout["panels"])
    for panel in targets:
        for entry in remaining:
            screen = entry.get("config", {}).get("/", {}).get("lastScreen", 0)
            if (entry["location"] == "bottom" and int(screen) == panel["screen"] and
                    TASKS.intersection(a["plugin"] for a in entry["applets"])):
                panel["layout"] = entry
                remaining.remove(entry)
                break
        else:
            raise RuntimeError("Plasma did not export the task panel. No panel removed.")

    BACKUPS.mkdir(mode=0o700, parents=True, exist_ok=True)
    backup = Path(tempfile.mkdtemp(prefix=time.strftime("%Y%m%d-%H%M%S-"), dir=BACKUPS))
    files = ["plasma-org.kde.plasma.desktop-appletsrc", "plasmashell-appletsrc",
             "plasmashellrc", "kglobalshortcutsrc", "kwinrc", "kdeglobals"]
    units = ["liquid-dock", "liquid-notify", "plasma-plasmashell"]
    for unit in units:
        files += [f"systemd/user/{unit}.service", f"autostart/{unit}.desktop"]
    for name in files:
        if (CONFIG / name).is_file():
            (backup / name).parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(CONFIG / name, backup / name)
    status = subprocess.check_output([
        "systemctl", "--user", "show", "--property=Id,ActiveState,UnitFileState",
        *(unit + ".service" for unit in units)
    ])
    (backup / "services.txt").write_bytes(status)
    (backup / "panels.json").write_text(json.dumps(targets))
    print(backup)


def wait_for_dock():
    # Type=simple can be active even if the new executable immediately fails.
    for _ in range(50):
        pid = subprocess.check_output(["systemctl", "--user", "show", "-p", "MainPID",
                                       "--value", "liquid-dock.service"], text=True).strip()
        if pid and pid != "0" and call(DBUS, "NameHasOwner", "s", "org.liquiddock.Dock"):
            if str(call(DBUS, "GetConnectionUnixProcessID", "s", "org.liquiddock.Dock")) == pid:
                return
        time.sleep(0.1)
    raise RuntimeError("Liquid Dock did not start. Plasma panels were left in place.")


def replace(backup):
    wait_for_dock()
    if not backup:
        print("No bottom Plasma task panel to replace.")
        return
    targets = json.loads((Path(backup) / "panels.json").read_text())
    if task_panels() != [{k: v for k, v in p.items() if k != "layout"} for p in targets]:
        raise RuntimeError("Panel layout changed during installation. Run the installer again.")

    # Keep the first snapshot across upgrades and only update the restore list
    # after the complete backup has been written.
    previous = json.loads(ACTIVE.read_text()) if ACTIVE.exists() else []
    screens = {p["screen"] for p in targets}
    saved = [p for p in previous if p["screen"] not in screens] + targets
    pending = Path(backup) / "pending.json"
    pending.write_text(json.dumps(saved))
    pending.replace(ACTIVE)

    ids = json.dumps([int(p["id"]) for p in targets])
    evaluate(f"""
        {ids}.forEach(function(id) {{
            var panel = panelById(id);
            if (panel && panel.location === "bottom") panel.remove();
        }});
        print("true");
    """)
    if task_panels():
        raise RuntimeError("Plasma still reports a task panel. Check desktop editing permissions.")
    print("Removed the bottom Plasma task panel. Backup:", backup)


def restore():
    if not ACTIVE.exists():
        return
    existing = {p["screen"] for p in task_panels()}
    for panel in json.loads(ACTIVE.read_text()):
        if panel["screen"] in existing:
            continue
        layout = {"serializationFormatVersion": "1", "desktops": [], "panels": [panel["layout"]]}
        settings = {k: v for k, v in panel["settings"].items()
                    if not k.endswith("Length") or v > 0}
        # Plasma serializes thickness in grid units. Restore exact pixel values
        # on the newly created panel without rolling back the whole desktop.
        created = evaluate(f"""
            var before = panels().map(function(p) {{return p.id;}});
            getApiVersion(1).loadSerializedLayout({json.dumps(layout)});
            var added = panels().filter(function(p) {{return before.indexOf(p.id) < 0;}});
            if (added.length === 1) {{
                var p = added[0], settings = {json.dumps(settings)};
                p.screen = {int(panel["screen"])};
                Object.keys(settings).forEach(function(k) {{p[k] = settings[k];}});
            }}
            print(JSON.stringify(added.length));
        """)
        if created != 1 or not any(p["screen"] == panel["screen"] for p in task_panels()):
            raise RuntimeError("Could not verify the restored panel. Backup retained.")
    ACTIVE.unlink()
    print("Plasma task panel restored.")


if __name__ == "__main__":
    os.umask(0o077)
    try:
        if sys.argv[1:] == ["prepare"]:
            prepare()
        elif sys.argv[1:2] == ["replace"] and len(sys.argv) == 3:
            replace(sys.argv[2])
        elif sys.argv[1:] == ["restore"]:
            restore()
        else:
            sys.exit("Expected prepare, replace BACKUP or restore")
    except (OSError, ValueError, KeyError, TypeError, RuntimeError, subprocess.SubprocessError) as error:
        sys.exit(f"Liquid Bar — Plasma: {error}")
