#!/usr/bin/env python3
"""deckdrive.py TAG [--track N] [--seconds S] [--prof S] [--proton NAME] [--gamescope] [ENV=VALUE ...]: on the Steam Deck, start
~/redline-test/build/redline.exe under Proton (as deckrun.sh does), drive it through its test-key file (TESTKEYS) to a
Free Run hot lap like build/hotlap.ps1 on Windows, hold the throttle for S seconds, then stop it. --prof S: create
build/prof.now S seconds into the lap (the game's 5 s sampling profiler). The game's log is build/redline.log; a copy
goes to ~/redline-test/<TAG>.game.log. Prints the screens it passes and 'done' or 'stuck ...'."""
import os, re, shutil, signal, subprocess, sys, time

HOME = os.path.expanduser("~")
ROOT = os.path.join(HOME, "redline-test")
STEAM = os.path.join(HOME, ".local/share/Steam")
LOG = os.path.join(ROOT, "build", "redline.log")
KEYS = os.path.join(ROOT, "build", "testkeys.txt")

args = sys.argv[1:]
tag = args.pop(0)
opt = {"--track": "0", "--seconds": "30", "--prof": "0", "--proton": "GE-Proton11-6-x86_64", "--gamescope": ""}
env_extra = {}
while args:
    a = args.pop(0)
    if a == "--gamescope": opt[a] = "1"
    elif a in opt: opt[a] = args.pop(0)
    elif "=" in a: k, v = a.split("=", 1); env_extra[k] = v
track, seconds, prof = int(opt["--track"]), float(opt["--seconds"]), float(opt["--prof"])
proton = os.path.join(STEAM, "compatibilitytools.d", opt["--proton"], "proton")

run = os.environ.copy()
uid = os.getuid()
xdg = f"/run/user/{uid}"
xauth = sorted((os.path.join(xdg, f) for f in os.listdir(xdg) if f.startswith("xauth_")), key=os.path.getmtime)
run.update(STEAM_COMPAT_DATA_PATH=os.path.join(ROOT, "pfx"), STEAM_COMPAT_CLIENT_INSTALL_PATH=STEAM,
           XDG_RUNTIME_DIR=xdg, DISPLAY=":0", WAYLAND_DISPLAY="wayland-1",
           DBUS_SESSION_BUS_ADDRESS=f"unix:path={xdg}/bus", FPSLOG="1", UILOG="1", BINKLOG="1",
           TESTKEYS="Z:" + KEYS.replace("/", "\\"))
if xauth: run["XAUTHORITY"] = xauth[-1]
run.update(env_extra)

def held(vks):  # the keys held from now on, replaced whole
    with open(KEYS + ".tmp", "w") as f: f.write("\n".join(str(v) for v in vks))
    os.replace(KEYS + ".tmp", KEYS)
def tap(vk, ms=150):
    held([vk]); time.sleep(ms / 1000); held([]); time.sleep(0.25)

seen = 0
def ui_lines():
    try: text = open(LOG, encoding="utf-8", errors="replace").read()
    except FileNotFoundError: return []
    return re.findall(r"^\[ui\] top screen \S+ (\S*)", text, re.M)
def screen():
    l = ui_lines()
    return l[-1] if l else ""
def logged(pattern):
    try: return re.search(pattern, open(LOG, encoding="utf-8", errors="replace").read()) is not None
    except FileNotFoundError: return False
def wait_ui(pattern=".", secs=60):
    global seen
    t0 = time.time()
    while time.time() - t0 < secs:
        l = ui_lines()
        while seen < len(l):
            seen += 1
            if re.search(pattern, l[seen - 1]): return l[seen - 1]
        if game.poll() is not None: return None
        time.sleep(0.25)
    return None
def stuck(what):
    print(f"stuck {what} (top: {screen()})", flush=True)
    stop(); sys.exit(1)
def step(want, secs=90):
    if not wait_ui(want, secs): stuck(f"waiting for {want}")
def press(vk, want, secs=15):
    frm = screen()
    for _ in range(4):
        time.sleep(2); tap(vk, 300)
        if wait_ui(want, secs): return
        if screen() != frm: stuck(f"after {frm}, waiting for {want}")
    stuck(f"pressing on {frm} for {want}")
def stop():
    subprocess.run(["pkill", "-f", "[b]uild/redline.exe"])
    time.sleep(2)
    subprocess.run(["pkill", "-9", "-f", "[r]edline.exe"])
    subprocess.run(["pkill", "-f", "[g]amescope -W 1280"])
    subprocess.run([proton, "run", "wineboot", "-e"], env=run, cwd=ROOT, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    try: shutil.copy(LOG, os.path.join(ROOT, f"{tag}.game.log"))
    except OSError: pass

held([])
if os.path.exists(LOG): os.remove(LOG)
out = open(os.path.join(ROOT, f"{tag}.log"), "w")
# --gamescope: nested in gamescope at the Deck's 1280x800 and 90 Hz, its Vulkan presentation as in Game Mode
scope = ["gamescope", "-W", "1280", "-H", "800", "-w", "1280", "-h", "800", "-r", "90", "--"] if opt["--gamescope"] else []
game = subprocess.Popen(scope + [proton, "run", "build/redline.exe", "game"], env=run, cwd=ROOT, stdout=out, stderr=out)
t0 = time.time()
while time.time() - t0 < 90 and not logged("IntroVideo"): time.sleep(1)
time.sleep(3); tap(13, 400)  # skip the intro
while time.time() - t0 < 210 and not logged("CTitleWindow"): time.sleep(1)
if not logged("CTitleWindow"): stuck("before the title")
time.sleep(3); tap(32, 1000)
step("CUIPlayerProfile"); press(32, "CUIMainMenu", 90)
s = None
for _ in range(3):  # Free Run is five up from the bottom; the menu does not wrap
    time.sleep(2)
    for _ in range(14): tap(40, 80); time.sleep(0.05)
    for _ in range(5): tap(38, 80); time.sleep(0.15)
    tap(32, 300)
    s = wait_ui(".", 60)
    if s and "FreeRunGameType" in s: break
    tap(27, 200); step("CUIMainMenu")
if not s or "FreeRunGameType" not in s: stuck("before Free Run")
press(32, "FreeRunTrackSelect")
time.sleep(2)
for _ in range(25): tap(37, 80); time.sleep(0.15)
time.sleep(2)
for _ in range(track): tap(39, 80); time.sleep(1.25)
time.sleep(2)
press(32, "CarClassSelect"); press(32, "SelectCarView"); press(32, "AssistsMenu")
press(32, "SelectCarView"); press(32, "LoadGame|GameWindow")
step("PreEventOverlay", 240); press(32, "CountDown|GameWindow")
print("racing", flush=True)
t_race = time.time()
held([87])
while time.time() - t_race < seconds:
    if prof and time.time() - t_race >= prof:
        open(os.path.join(ROOT, "build", "prof.now"), "w").close(); prof = 0
    time.sleep(0.5)
held([])
stop()
print("done", flush=True)
