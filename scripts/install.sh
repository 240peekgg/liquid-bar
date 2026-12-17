#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD_DIR="$ROOT_DIR/build"
BIN_DIR="$HOME/.local/bin"
SYSTEMD_DIR="$HOME/.config/systemd/user"

if [[ ${1:-} == --prebuilt ]]; then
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
install -Dm755 "$dock" "$BIN_DIR/liquid-dock"
install -Dm755 "$notify" "$BIN_DIR/liquid-notify"
install -Dm644 "$ROOT_DIR/systemd/liquid-dock.service" "$SYSTEMD_DIR/liquid-dock.service"
install -Dm644 "$ROOT_DIR/systemd/liquid-notify.service" "$SYSTEMD_DIR/liquid-notify.service"

if command -v systemctl >/dev/null 2>&1; then
    # Remove any legacy XDG autostart duplicate so systemd --user is the sole owner
    rm -f "$HOME/.config/autostart/liquid-dock.desktop" "$HOME/.config/autostart/liquid-notify.desktop"
    systemctl --user stop 'app-liquid\x2ddock@autostart.service' 2>/dev/null || true
    systemctl --user daemon-reload
    systemctl --user enable liquid-dock.service liquid-notify.service
    systemctl --user restart liquid-dock.service liquid-notify.service
fi

echo ""
echo "Liquid Bar installed."
echo "  Dock binary:     $BIN_DIR/liquid-dock"
echo "  Notify binary:   $BIN_DIR/liquid-notify"
echo "  Config file:     $HOME/.config/liquid-dock/config.ini"
echo ""
echo "Optional: hide or remove the default KDE Plasma bottom panel:"
echo "  $ROOT_DIR/scripts/hide-plasma-panel.sh          # auto-hide"
echo "  $ROOT_DIR/scripts/hide-plasma-panel.sh --remove # remove"
