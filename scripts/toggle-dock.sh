#!/usr/bin/env bash
set -euo pipefail

BACKUP_ROOT="$HOME/.config/liquid-dock-backup"
PLASMA_APPLETS_RC="$HOME/.config/plasma-org.kde.plasma.desktop-appletsrc"
SERVICE="liquid-dock.service"

has_systemd_service() {
    command -v systemctl >/dev/null 2>&1 &&
        systemctl --user list-unit-files "$SERVICE" --no-legend 2>/dev/null | grep -q "$SERVICE"
}

is_dock_running() {
    if has_systemd_service && systemctl --user is-active --quiet "$SERVICE"; then
        return 0
    fi
    pgrep -x liquid-dock >/dev/null 2>&1
}

backup_plasma_config() {
    if [[ -f "$PLASMA_APPLETS_RC" ]]; then
        local stamp
        stamp="$(date +%Y%m%d-%H%M%S)"
        local dst="$BACKUP_ROOT/$stamp"
        mkdir -p "$dst"
        cp -a "$PLASMA_APPLETS_RC" "$dst/plasma-org.kde.plasma.desktop-appletsrc"
        echo "Backed up Plasma panel config to $dst"
    fi
}

restart_plasmashell() {
    if command -v systemctl >/dev/null 2>&1 &&
       systemctl --user list-unit-files plasma-plasmashell.service --no-legend 2>/dev/null | grep -q plasma-plasmashell.service; then
        systemctl --user restart plasma-plasmashell.service
    else
        if command -v kquitapp6 >/dev/null 2>&1; then
            kquitapp6 plasmashell >/dev/null 2>&1 || true
            sleep 0.5
        fi
        setsid -f plasmashell --no-respawn >/dev/null 2>&1
    fi
}

if is_dock_running; then
    # Stop Liquid Dock cleanly via systemd --user (avoids Restart=on-failure respawn loops)
    if has_systemd_service; then
        systemctl --user stop "$SERVICE" || true
    fi
    if pgrep -x liquid-dock >/dev/null 2>&1; then
        pkill -TERM -x liquid-dock 2>/dev/null || true
    fi

    # Restore original KDE Plasma panel from latest backup if available
    LATEST_BACKUP="$(ls -1dt "$BACKUP_ROOT"/* 2>/dev/null | head -n 1 || true)"
    if [[ -n "$LATEST_BACKUP" && -f "$LATEST_BACKUP/plasma-org.kde.plasma.desktop-appletsrc" ]]; then
        cp -a "$LATEST_BACKUP/plasma-org.kde.plasma.desktop-appletsrc" "$PLASMA_APPLETS_RC"
        restart_plasmashell
        echo "Liquid Dock stopped; restored Plasma panel from $LATEST_BACKUP."
    else
        qdbus6 org.kde.plasmashell /PlasmaShell org.kde.PlasmaShell.evaluateScript '
            for (var p of panels()) {
                if (p.location === "bottom") p.hiding = "none";
            }
        ' >/dev/null 2>&1 || true
        echo "Liquid Dock stopped; restored Plasma bottom panel visibility."
    fi
else
    # Back up Plasma panel config BEFORE modifying/removing it
    backup_plasma_config

    qdbus6 org.kde.plasmashell /PlasmaShell org.kde.PlasmaShell.evaluateScript '
        for (var p of panels()) {
            if (p.location === "bottom") p.remove();
        }
    ' >/dev/null 2>&1 || true

    # Start Liquid Dock via systemd --user when installed, fallback to direct launch
    if has_systemd_service; then
        systemctl --user start "$SERVICE"
    else
        setsid -f "$HOME/.local/bin/liquid-dock" >/tmp/liquid-dock.log 2>&1
    fi
    echo "Liquid Dock started."
fi
