#!/usr/bin/env bash
set -euo pipefail

if command -v systemctl >/dev/null 2>&1; then
    systemctl --user disable --now liquid-dock.service 2>/dev/null || true
    systemctl --user disable --now liquid-notify.service 2>/dev/null || true
    rm -f "$HOME/.config/systemd/user/liquid-dock.service"
    rm -f "$HOME/.config/systemd/user/liquid-notify.service"
    systemctl --user daemon-reload
fi

pkill -x liquid-dock 2>/dev/null || true
pkill -x liquid-notify 2>/dev/null || true

rm -f "$HOME/.local/bin/liquid-dock"
rm -f "$HOME/.local/bin/liquid-notify"
rm -f "$HOME/.config/autostart/liquid-dock.desktop"

echo "Liquid Bar (liquid-dock + liquid-notify) uninstalled."
echo "Config preserved at: $HOME/.config/liquid-dock/config.ini"
