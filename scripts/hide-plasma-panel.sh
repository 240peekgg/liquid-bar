#!/usr/bin/env bash
set -euo pipefail

BACKUP_ROOT="$HOME/.config/liquid-dock-backup"
PLASMA_APPLETS_RC="$HOME/.config/plasma-org.kde.plasma.desktop-appletsrc"

# Safely sets existing Plasma bottom panels to auto-hide (or pass --remove to remove after backing up config).
if [[ "${1:-}" == "--remove" ]]; then
    if [[ -f "$PLASMA_APPLETS_RC" ]]; then
        STAMP="$(date +%Y%m%d-%H%M%S)"
        mkdir -p "$BACKUP_ROOT/$STAMP"
        cp -a "$PLASMA_APPLETS_RC" "$BACKUP_ROOT/$STAMP/plasma-org.kde.plasma.desktop-appletsrc"
        echo "Backed up Plasma panel config to $BACKUP_ROOT/$STAMP"
    fi
    qdbus6 org.kde.plasmashell /PlasmaShell org.kde.PlasmaShell.evaluateScript '
        for (var p of panels()) {
            if (p.location === "bottom") p.remove();
        }
    '
    echo "Removed bottom Plasma panel(s)."
else
    qdbus6 org.kde.plasmashell /PlasmaShell org.kde.PlasmaShell.evaluateScript '
        for (var p of panels()) {
            if (p.location === "bottom") p.hiding = "autohide";
        }
    '
    echo "Set bottom Plasma panel(s) to auto-hide. Pass --remove to delete them (with automatic backup)."
fi
