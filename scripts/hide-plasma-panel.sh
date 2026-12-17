#!/usr/bin/env bash
set -euo pipefail

tool="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)/plasma_panel.py"
case "${1:---remove}" in
    --remove)
        backup="$(python3 "$tool" prepare)"
        python3 "$tool" replace "$backup" ;;
    --restore) python3 "$tool" restore ;;
    *) echo "Usage: $0 [--remove|--restore]" >&2; exit 2 ;;
esac
