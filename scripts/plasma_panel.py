"""Replace Plasma task panels in the current user's graphical session."""

from collections import Counter
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import time

CONFIG = Path(os.environ.get("XDG_CONFIG_HOME") or Path.home() / ".config")
BACKUPS = CONFIG / "liquid-dock-backup"
ACTIVE = BACKUPS / "active-panels.json"
DOCK_WIDGETS = {
    "org.kde.plasma.icontasks", "org.kde.plasma.taskmanager",
    "org.kde.plasma.kickoff", "org.kde.plasma.kicker", "org.kde.plasma.kickerdash",
    "org.kde.plasma.quicklaunch", "org.kde.plasma.icon",
}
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
        if (!desktops().length) throw new Error("Plasma desktop is not ready");
        print(JSON.stringify(panels().map(function(p) {
            return {id: p.id, screen: p.screen, location: p.location,
                    widgets: p.widgets().map(function(w) { return w.type; }),
                    settings: {height: p.height, floating: p.floating, hiding: p.hiding,
                               alignment: p.alignment, opacity: p.opacity, lengthMode: p.lengthMode,
                               minimumLength: p.minimumLength, maximumLength: p.maximumLength}};
        })));
    """)
    # A launcher-only or auto-hiding strip still owns a KWin edge trigger.
    return [p for p in panels if p["location"] == "bottom" and (
        DOCK_WIDGETS.intersection(p["widgets"]) or
        p["settings"].get("hiding") in {"autohide", "windowscover", "dodgewindows", "dodge"}
    )]


def signature(panel):
    return panel["screen"], tuple(sorted(panel["widgets"]))


def saved_panel_ids():
    # Plasma writes its containment changes asynchronously. Never edit this
    # file behind the running shell, which can overwrite direct edits.
    path = CONFIG / "plasma-org.kde.plasma.desktop-appletsrc"
    if not path.exists():
        return set()
    return {int(i) for i in re.findall(r"^\[Containments\]\[(\d+)\]$", path.read_text(), re.M)}


def verify_removed(ids):
    deadline = time.monotonic() + 12
    while ids & saved_panel_ids():
        if time.monotonic() >= deadline:
            raise RuntimeError("Plasma did not persist panel removal. Backup retained. Check desktop editing permissions.")
        time.sleep(0.25)
    if task_panels():
        raise RuntimeError("Plasma still reports a bottom dock. Backup retained. Check desktop editing permissions.")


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
                    Counter(a["plugin"] for a in entry["applets"]) == Counter(panel["widgets"])):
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
        if task_panels():
            raise RuntimeError("Plasma created a dock during startup. Run the installer again to back it up.")
        print("No bottom Plasma dock to replace.")
        return
    targets = json.loads((Path(backup) / "panels.json").read_text())
    live = {p["id"]: p for p in task_panels()}
    if live != {p["id"]: {k: v for k, v in p.items() if k != "layout"} for p in targets}:
        raise RuntimeError("Panel layout changed during installation. Run the installer again.")

    # Keep the first snapshot across upgrades and only update the restore list
    # after the complete backup has been written.
    previous = json.loads(ACTIVE.read_text()) if ACTIVE.exists() else []
    # An older installer may already have removed the task manager on the
    # same monitor. Keep its original snapshot alongside any missed launchers.
    saved = previous.copy()
    known = Counter(map(signature, previous))
    for panel in targets:
        key = signature(panel)
        if known[key]:
            known[key] -= 1
        else:
            saved.append(panel)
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
    verify_removed({int(p["id"]) for p in targets})
    print(f"Removed {len(targets)} bottom Plasma panel(s). Backup:", backup)


def restore():
    if not ACTIVE.exists():
        return
    existing = Counter(map(signature, task_panels()))
    for panel in json.loads(ACTIVE.read_text()):
        key = signature(panel)
        if existing[key]:
            existing[key] -= 1
            continue
        layout = {"serializationFormatVersion": "1", "desktops": [], "panels": [panel["layout"]]}
        settings = {k: v for k, v in panel["settings"].items()
                    if not k.endswith("Length") or v > 0}
        # Plasma serializes thickness in grid units. Restore exact pixel values
        # on the newly created panel without rolling back the whole desktop.
        before_count = Counter(map(signature, task_panels()))[key]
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
        if created != 1 or Counter(map(signature, task_panels()))[key] != before_count + 1:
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
