#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD_DIR="$ROOT_DIR/build"
BIN_DIR="$HOME/.local/bin"
CONFIG_DIR="${XDG_CONFIG_HOME:-$HOME/.config}"
SYSTEMD_DIR="$CONFIG_DIR/systemd/user"
PANEL_TOOL="$ROOT_DIR/scripts/plasma_panel.py"

prebuilt=false
replace_panel=true
for arg in "$@"; do
    case "$arg" in
        --prebuilt) prebuilt=true ;;
        --keep-plasma) replace_panel=false ;;
        -h|--help)
            echo "Usage: $0 [--prebuilt] [--keep-plasma]"
            echo "By default, back up and remove bottom Plasma task, launcher and auto-hide panels after Liquid Dock starts."
            exit 0 ;;
        *) echo "Unknown installer option: $arg" >&2; exit 2 ;;
    esac
done

if "$prebuilt"; then
    dock="$ROOT_DIR/bin/liquid-dock"
    notify="$ROOT_DIR/bin/liquid-notify"
else
    generator=()
    if command -v ninja >/dev/null 2>&1; then
        generator=(-G Ninja)
    fi
    cmake -S "$ROOT_DIR" -B "$BUILD_DIR" "${generator[@]}" -DCMAKE_BUILD_TYPE=Release
    cmake --build "$BUILD_DIR" --parallel
    ctest --test-dir "$BUILD_DIR" --output-on-failure
    dock="$BUILD_DIR/dock/liquid-dock"
    notify="$BUILD_DIR/notify/liquid-notify"
fi

for binary in "$dock" "$notify"; do
    if [[ ! -f "$binary" ]]; then
        echo "Missing binary: $binary" >&2
        exit 1
    fi
done
if "$replace_panel"; then
    for cmd in python3 busctl systemctl; do
        if ! command -v "$cmd" >/dev/null; then
            echo "Missing $cmd. Install it or use --keep-plasma to skip panel replacement." >&2
            exit 1
        fi
    done
    backup="$(python3 "$PANEL_TOOL" prepare)"
    if [[ -n "$backup" ]]; then
        echo "Plasma and service settings backed up in $backup"
    fi
fi

install -Dm755 "$dock" "$BIN_DIR/liquid-dock"
install -Dm755 "$notify" "$BIN_DIR/liquid-notify"
install -Dm644 "$ROOT_DIR/systemd/liquid-dock.service" "$SYSTEMD_DIR/liquid-dock.service"
install -Dm644 "$ROOT_DIR/systemd/liquid-notify.service" "$SYSTEMD_DIR/liquid-notify.service"

if command -v systemctl >/dev/null 2>&1; then
    # Remove any legacy XDG autostart duplicate so systemd --user is the sole owner
    rm -f "$CONFIG_DIR/autostart/liquid-dock.desktop" "$CONFIG_DIR/autostart/liquid-notify.desktop"
    systemctl --user stop 'app-liquid\x2ddock@autostart.service' 2>/dev/null || true
    systemctl --user daemon-reload
    systemctl --user enable liquid-dock.service liquid-notify.service
    systemctl --user restart liquid-dock.service
    if "$replace_panel"; then
        python3 "$PANEL_TOOL" replace "$backup"
    fi
    systemctl --user restart liquid-notify.service
fi

echo ""
echo "Liquid Bar installed."
echo "  Dock binary:     $BIN_DIR/liquid-dock"
echo "  Notify binary:   $BIN_DIR/liquid-notify"
echo "  Config file:     $CONFIG_DIR/liquid-dock/config.ini"
echo ""
if [[ -n "${backup:-}" ]]; then
    echo "Restore the Plasma panel with $ROOT_DIR/scripts/uninstall.sh"
fi
