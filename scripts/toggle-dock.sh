#!/usr/bin/env bash
set -euo pipefail

script_dir="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
active="${XDG_CONFIG_HOME:-$HOME/.config}/liquid-dock-backup/active-panels.json"
if systemctl --user is-active --quiet liquid-dock.service; then
    if [[ ! -f "$active" ]]; then
        echo "No managed Plasma panel backup. Leaving Liquid Dock running." >&2
        exit 1
    fi
    "$script_dir/hide-plasma-panel.sh" --restore
    systemctl --user disable --now liquid-dock.service
else
    backup="$(python3 "$script_dir/plasma_panel.py" prepare)"
    systemctl --user enable --now liquid-dock.service
    python3 "$script_dir/plasma_panel.py" replace "$backup"
fi
