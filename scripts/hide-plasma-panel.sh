#!/usr/bin/env bash
set -euo pipefail

# Safely sets existing Plasma bottom panels to auto-hide (or pass --remove to remove bottom panels).
if [[ "${1:-}" == "--remove" ]]; then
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
    echo "Set bottom Plasma panel(s) to auto-hide. Pass --remove to delete them permanently."
fi
