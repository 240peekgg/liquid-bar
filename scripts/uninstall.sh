#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
CONFIG_DIR="${XDG_CONFIG_HOME:-$HOME/.config}"
if [[ -f "$CONFIG_DIR/liquid-dock-backup/active-panels.json" ]]; then
    python3 "$SCRIPT_DIR/plasma_panel.py" restore
fi

if command -v systemctl >/dev/null 2>&1; then
    systemctl --user disable --now liquid-dock.service 2>/dev/null || true
    systemctl --user disable --now liquid-notify.service 2>/dev/null || true
    rm -f "$CONFIG_DIR/systemd/user/liquid-dock.service"
    rm -f "$CONFIG_DIR/systemd/user/liquid-notify.service"
    systemctl --user daemon-reload
fi

pkill -x liquid-dock 2>/dev/null || true
pkill -x liquid-notify 2>/dev/null || true

rm -f "$HOME/.local/bin/liquid-dock"
rm -f "$HOME/.local/bin/liquid-notify"
rm -f "$CONFIG_DIR/autostart/liquid-dock.desktop"

echo "Liquid Bar (liquid-dock + liquid-notify) uninstalled."
echo "Config preserved at: $HOME/.config/liquid-dock/config.ini"
