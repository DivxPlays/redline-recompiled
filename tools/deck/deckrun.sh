#!/bin/bash
# deckrun.sh [proton] [seconds] [tag]: runs ~/redline-test/build/redline.exe (the Windows build) on the Deck's desktop
# under Proton, outside Steam, with its own prefix (~/redline-test/pfx); screenshots of the whole screen every 20 s
# (spectacle) to ~/redline-test/shots/<tag>_<s>.png, the game's output to ~/redline-test/<tag>.log. Stops it after
# the given seconds (SHOTS=0: no screenshots). proton: a folder in compatibilitytools.d (GE-Proton11-6-x86_64) or "valve" (Proton 11.0).
P=${1:-GE-Proton11-6-x86_64}; T=${2:-120}; TAG=${3:-run}
S=$HOME/.local/share/Steam
if [ "$P" = valve ]; then PROTON="$S/steamapps/common/Proton 11.0/proton"; else PROTON="$S/compatibilitytools.d/$P/proton"; fi
cd ~/redline-test || exit 1
mkdir -p pfx shots
export STEAM_COMPAT_DATA_PATH=$HOME/redline-test/pfx STEAM_COMPAT_CLIENT_INSTALL_PATH=$S
export XDG_RUNTIME_DIR=/run/user/$(id -u) DISPLAY=:0 WAYLAND_DISPLAY=wayland-1
export DBUS_SESSION_BUS_ADDRESS=unix:path=$XDG_RUNTIME_DIR/bus
export XAUTHORITY=$(ls -t $XDG_RUNTIME_DIR/xauth_* 2>/dev/null | head -1)
export FPSLOG=1 UILOG=1
rm -f shots/${TAG}_*.png
"$PROTON" run build/redline.exe game > $TAG.log 2>&1 &
for ((s = 20; s <= T; s += 20)); do
    sleep 20
    [ "${SHOTS:-1}" = 0 ] || spectacle -b -n -f -o shots/${TAG}_$s.png >/dev/null 2>&1
    pgrep -f 'redline.exe' >/dev/null || { echo "redline.exe gone at ${s}s"; break; }
done
pkill -f 'build/redline.exe' ; sleep 2; pkill -9 -f 'redline.exe' 2>/dev/null
"$PROTON" run wineboot -e >/dev/null 2>&1 # leaves the prefix's wineserver closed
echo "log lines: $(wc -l < $TAG.log)"
