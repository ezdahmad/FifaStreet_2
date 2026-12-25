#!/bin/bash
R=$(cd "$(dirname "$0")" && pwd)
mkdir -p "$R/logs"
LOG=$R/logs/proton.log
fail() { echo "[Remade] ERROR: $*" | tee -a "$LOG" >&2; exit 1; }

WINE_MIN=7
wine_major() { "$1" --version 2>/dev/null | sed -n 's/^wine-\([0-9][0-9]*\).*/\1/p' | head -1; }
wine_candidates() {
    local w
    for w in "$HOME"/.local/share/Steam/compatibilitytools.d/*/files/bin/wine \
             "$HOME"/.steam/steam/compatibilitytools.d/*/files/bin/wine \
             "$HOME"/.var/app/com.valvesoftware.Steam/.local/share/Steam/compatibilitytools.d/*/files/bin/wine \
             /usr/share/steam/compatibilitytools.d/*/files/bin/wine; do
        [ -x "$w" ] && printf '1 %s\n' "$w"
    done
    for w in "$HOME"/.local/share/Steam/steamapps/common/Proton*/files/bin/wine \
             "$HOME"/.steam/steam/steamapps/common/Proton*/files/bin/wine \
             "$HOME"/.var/app/com.valvesoftware.Steam/.local/share/Steam/steamapps/common/Proton*/files/bin/wine; do
        [ -x "$w" ] && printf '2 %s\n' "$w"
    done
}
find_wine() {
    [ -n "${FS2_WINE:-}" ] && [ -x "$FS2_WINE" ] && { echo "$FS2_WINE"; return; }
    local g w m t best='' mg=9 mm=-1 mt=0 fallback=''
    while read -r g w; do
        [ -n "$w" ] || continue
        fallback=${fallback:-$w}
        m=$(wine_major "$w"); m=${m:-0}
        [ "$m" -ge "$WINE_MIN" ] || continue
        t=$(cut -d' ' -f1 "$(dirname "$(dirname "$(dirname "$w")")")/version" 2>/dev/null)
        case "$t" in ''|*[!0-9]*) t=$(stat -c %Y "$w" 2>/dev/null || echo 0) ;; esac
        [ "$g" = 1 ] && { m=0; t=$(stat -c %Y "$w" 2>/dev/null || echo 0); }
        if [ "$g" -lt "$mg" ] || { [ "$g" -eq "$mg" ] && { [ "$m" -gt "$mm" ] || { [ "$m" -eq "$mm" ] && [ "$t" -gt "$mt" ]; }; }; }; then
            best=$w; mg=$g; mm=$m; mt=$t
        fi
    done < <(wine_candidates)
    echo "${best:-$fallback}"
}
W=$(find_wine)
[ -n "$W" ] || fail "Proton was not found. Install Proton Experimental or set FS2_WINE."
if [ "$W" != "${FS2_WINE:-}" ]; then
    m=$(wine_major "$W")
    [ "${m:-0}" -ge "$WINE_MIN" ] || fail "Install Proton Experimental or Wine $WINE_MIN or newer."
fi
[ -f "$R/FIFAStreet2.exe" ] || fail "FIFAStreet2.exe is missing. Extract the entire archive into $R."
P=$(dirname "$(dirname "$(dirname "$W")")")/proton

export STEAM_COMPAT_DATA_PATH=${FS2_COMPAT:-$R/proton}
export STEAM_COMPAT_CLIENT_INSTALL_PATH=${STEAM_COMPAT_CLIENT_INSTALL_PATH:-$HOME/.local/share/Steam}
mkdir -p "$STEAM_COMPAT_DATA_PATH"
V=$(cat "$(dirname "$P")/version" 2>/dev/null)
if [ -x "$P" ] && { [ ! -d "$STEAM_COMPAT_DATA_PATH/pfx/drive_c" ] || [ "$(cat "$STEAM_COMPAT_DATA_PATH/remade_proton" 2>/dev/null)" != "$V" ]; }; then
    echo "[Remade] Preparing Proton prefix ($V)" >> "$LOG"
    "$P" run cmd.exe /c exit >> "$LOG" 2>&1 && printf '%s' "$V" > "$STEAM_COMPAT_DATA_PATH/remade_proton"
fi
if [ -d "$STEAM_COMPAT_DATA_PATH/pfx/drive_c" ]; then
    export WINEPREFIX=$STEAM_COMPAT_DATA_PATH/pfx
else
    [ -x "$P" ] && fail "Proton could not create its prefix. See $LOG."
    export WINEPREFIX=$R/proton/wineprefix
    mkdir -p "$WINEPREFIX"
fi
# Direct3D 12 and DXGI come from Proton's vkd3d-proton, not from Wine. Overrides already set by Steam or a plugin are kept,
# with ours last: the last one counts. With only theirs, Wine's own d3d12.dll left the game without Direct3D 12.
[ -n "${WINEDLLOVERRIDES:-}" ] && echo "[Remade] WINEDLLOVERRIDES already set: $WINEDLLOVERRIDES" >> "$LOG"
export WINEDEBUG=${WINEDEBUG:--all} WINEDLLOVERRIDES="${WINEDLLOVERRIDES:+$WINEDLLOVERRIDES;}d3d12,d3d12core,dxgi=n,b"
cd "$R" || exit 1
echo "[Remade] $(date '+%F %T') wine: $W" >> "$LOG"
exec "$W" FIFAStreet2.exe "$@" >> "$LOG" 2>&1
