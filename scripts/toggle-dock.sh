#!/usr/bin/env bash
set -euo pipefail

BACKUP_ROOT="$HOME/.config/liquid-dock-backup"
LATEST_BACKUP="$(ls -1dt "$BACKUP_ROOT"/* 2>/dev/null | head -n 1 || true)"

if pgrep -x liquid-dock >/dev/null 2>&1; then
    # Restore original KDE Plasma panel
    pkill -TERM -x liquid-dock 2>/dev/null || true
    sleep 0.3
    pkill -9 -x liquid-dock 2>/dev/null || true

    if [[ -n "$LATEST_BACKUP" && -f "$LATEST_BACKUP/plasma-org.kde.plasma.desktop-appletsrc" ]]; then
        cp -a "$LATEST_BACKUP/plasma-org.kde.plasma.desktop-appletsrc" "$HOME/.config/plasma-org.kde.plasma.desktop-appletsrc"
        if command -v kquitapp6 >/dev/null 2>&1; then
            kquitapp6 plasmashell >/dev/null 2>&1 || true
            sleep 0.5
        fi
        setsid -f plasmashell --no-respawn >/dev/null 2>&1
    else
        qdbus6 org.kde.plasmashell /PlasmaShell org.kde.PlasmaShell.evaluateScript '
            for (var p of panels()) {
                if (p.location === "bottom") p.hiding = "none";
            }
        ' >/dev/null 2>&1 || true
    fi
else
    # Replace Plasma bottom panel with Liquid Dock
    qdbus6 org.kde.plasmashell /PlasmaShell org.kde.PlasmaShell.evaluateScript '
        for (var p of panels()) {
            if (p.location === "bottom") p.remove();
        }
    ' >/dev/null 2>&1 || true
    setsid -f "$HOME/.local/bin/liquid-dock" >/tmp/liquid-dock.log 2>&1
fi
