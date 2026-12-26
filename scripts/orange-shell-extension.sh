#!/usr/bin/env bash
# Installs, removes or reports on the ORANGE top-bar extension, for this user only. Never needs sudo.
set -euo pipefail

here="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
source_dir="$here/gnome-shell-extension"
uuid="orange-notifications@orange.local"
target="${XDG_DATA_HOME:-$HOME/.local/share}/gnome-shell/extensions/$uuid"

usage() {
    cat <<USAGE
Usage: ${0##*/} install [path/to/tether-gtk] | uninstall | status

install    Copies the extension to $target and enables it. Without a path, a
           tether-gtk built in this tree is used, else the one on the PATH.
uninstall  Disables the extension and removes that directory.
status     Says whether it is installed, enabled and running.
USAGE
}

# Turned on in the settings themselves: "gnome-extensions enable" refuses an extension the running shell has not
# loaded yet, which on X11 is every new one until the shell restarts.
set_enabled() {
    command -v gsettings > /dev/null && command -v python3 > /dev/null || return 1
    local now next
    now="$(gsettings get org.gnome.shell enabled-extensions)" || return 1
    next="$(python3 -I - "$1" "$uuid" "$now" <<'PY'
import ast, sys
want, uuid, now = sys.argv[1:]
names = ast.literal_eval(now.removeprefix("@as "))
names = [name for name in names if name != uuid] + ([uuid] if want == "on" else [])
print(names)
PY
)" || return 1
    [[ "$next" == "$now" ]] || gsettings set org.gnome.shell enabled-extensions "$next"
}

# Whether what is there was put there by this script, so nothing else is ever deleted.
ours() {
    [[ ! -L "$target" && -f "$target/metadata.json" ]] && grep -q "\"$uuid\"" "$target/metadata.json"
}

install_extension() {
    local gtk="${1:-}"
    if [[ -z "$gtk" ]]; then
        for build in "$here"/build/{release,debug}/tether-gtk; do
            [[ -x "$build" ]] && gtk="$build" && break
        done
    fi
    if [[ -n "$gtk" ]]; then
        gtk="$(realpath -e -- "$gtk")"
        [[ -f "$gtk" && -x "$gtk" ]] || { echo "Not a program: $gtk" >&2; exit 1; }
    fi

    local existed=false
    if [[ -e "$target" || -L "$target" ]]; then
        ours || { echo "$target is not this extension; not touching it." >&2; exit 1; }
        existed=true
        rm -rf -- "$target"
    fi
    mkdir -p "$target/icons"
    install -m 644 "$source_dir"/{metadata.json,extension.js,client.js,model.js,stylesheet.css} "$target/"
    install -m 644 "$source_dir/icons/orange-symbolic.svg" "$target/icons/"
    if [[ -n "$gtk" ]]; then
        python3 -I -c 'import json, sys; print(json.dumps({"tether_gtk": sys.argv[1]}))' "$gtk" > "$target/launcher.json"
    fi

    echo "Installed $target"
    set_enabled on || echo "Enable it with: gnome-extensions enable $uuid"
    if "$existed"; then
        echo "GNOME Shell keeps running the old copy until it restarts."
    fi
    echo "To load it, log out and back in. On X11, Alt+F2, r, Enter does it without logging out."
}

uninstall_extension() {
    # Tells a running shell first, so the icon goes at once.
    set_enabled off || gnome-extensions disable "$uuid" 2> /dev/null || true
    if [[ ! -e "$target" && ! -L "$target" ]]; then
        echo "Not installed."
        return
    fi
    ours || { echo "$target is not this extension; not touching it." >&2; exit 1; }
    rm -rf -- "$target"
    echo "Removed $target"
}

status_extension() {
    if ours; then
        echo "Installed: $target"
    else
        echo "Installed: no"
    fi
    gnome-extensions info "$uuid" 2> /dev/null | grep -E '^ *(Enabled|State):' || echo "  GNOME Shell has not loaded it."
}

case "${1:-}" in
install) install_extension "${2:-}" ;;
uninstall) uninstall_extension ;;
status) status_extension ;;
*)
    usage
    [[ "${1:-}" == "--help" || "${1:-}" == "-h" ]] || exit 2
    ;;
esac
