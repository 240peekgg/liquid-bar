#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD_DIR="$ROOT_DIR/build"
BIN_DIR="$HOME/.local/bin"
SYSTEMD_DIR="$HOME/.config/systemd/user"

GENERATOR=()
if command -v ninja >/dev/null 2>&1; then
    GENERATOR=(-G Ninja)
fi

echo "==> [1/4] Configuring Liquid Bar (liquid-dock + liquid-notify)..."
cmake -S "$ROOT_DIR" -B "$BUILD_DIR" "${GENERATOR[@]}" -DCMAKE_BUILD_TYPE=Release

echo "==> [2/4] Building binaries & tests..."
cmake --build "$BUILD_DIR" --parallel
ctest --test-dir "$BUILD_DIR" --output-on-failure

echo "==> [3/4] Installing binaries to $BIN_DIR..."
install -Dm755 "$BUILD_DIR/dock/liquid-dock" "$BIN_DIR/liquid-dock"
install -Dm755 "$BUILD_DIR/notify/liquid-notify" "$BIN_DIR/liquid-notify"

echo "==> [4/4] Installing and starting systemd --user services..."
install -Dm644 "$ROOT_DIR/systemd/liquid-dock.service" "$SYSTEMD_DIR/liquid-dock.service"
install -Dm644 "$ROOT_DIR/systemd/liquid-notify.service" "$SYSTEMD_DIR/liquid-notify.service"

if command -v systemctl >/dev/null 2>&1; then
    # Remove any legacy XDG autostart duplicate so systemd --user is the sole owner
    rm -f "$HOME/.config/autostart/liquid-dock.desktop" "$HOME/.config/autostart/liquid-notify.desktop"
    systemctl --user stop 'app-liquid\x2ddock@autostart.service' 2>/dev/null || true
    systemctl --user daemon-reload
    systemctl --user enable --now liquid-dock.service
    systemctl --user enable --now liquid-notify.service
    systemctl --user restart liquid-dock.service liquid-notify.service
fi

echo ""
echo "Liquid Bar installed and running!"
echo "  Dock binary:     $BIN_DIR/liquid-dock"
echo "  Notify binary:   $BIN_DIR/liquid-notify"
echo "  Config file:     $HOME/.config/liquid-dock/config.ini"
echo ""
echo "Optional: hide or remove the default KDE Plasma bottom panel:"
echo "  $ROOT_DIR/scripts/hide-plasma-panel.sh          # auto-hide"
echo "  $ROOT_DIR/scripts/hide-plasma-panel.sh --remove # remove"
