<p align="center"><img src="launcher/emblem.png" width="128" alt="Redline Recompiled emblem"></p>

<h1 align="center">Redline Recompiled 0.4.0 alpha</h1>

<p align="center">A PC port of <b>Forza Motorsport</b> (Xbox, 2005), made by static recompilation.</p>

<table align="center">
<tr><td><img src="docs/images/look-stat-0.svg" width="260" alt="144 frames a second"></td><td><img src="docs/images/look-stat-1.svg" width="260" alt="4x textures"></td><td><img src="docs/images/look-stat-2.svg" width="260" alt="32:9 ultrawide"></td></tr>
<tr><td><img src="docs/images/look-stat-3.svg" width="260" alt="32 achievements"></td><td><img src="docs/images/look-stat-4.svg" width="260" alt="8 languages"></td><td><img src="docs/images/look-stat-5.svg" width="260" alt="0 files of the game"></td></tr>
</table>

> [!WARNING]
> **Alpha, version 0.4.0.** It plays from start to finish, but performance may be unstable, and expect bugs and crashes.

> [!NOTE]
> **MADE WITH THE HELP OF AI.** This port was made with the help of AI: Anthropic's Claude (in Claude Code) wrote
> and tested much of the code, the tools and these documents, working step by step with the project's author, who
> played and checked the results.

<!-- contents -->
<p align="center"><a href="#screenshots"><img src="docs/images/look-nav-screenshots.svg" height="40" alt="Screenshots"></a> <a href="#what-you-need"><img src="docs/images/look-nav-what-you-need.svg" height="40" alt="Requirements"></a> <a href="#install-and-play"><img src="docs/images/look-nav-install-and-play.svg" height="40" alt="Install"></a> <a href="#controls"><img src="docs/images/look-nav-controls.svg" height="40" alt="Controls"></a> <a href="#settings"><img src="docs/images/look-nav-settings.svg" height="40" alt="Settings"></a> <a href="#photo-mode-and-screenshots"><img src="docs/images/look-nav-photo-mode-and-screenshots.svg" height="40" alt="Photo Mode"></a> <a href="#your-own-music"><img src="docs/images/look-nav-your-own-music.svg" height="40" alt="Your music"></a> <a href="#steering-wheels"><img src="docs/images/look-nav-steering-wheels.svg" height="40" alt="Steering wheels"></a> <a href="#hdr"><img src="docs/images/look-nav-hdr.svg" height="40" alt="HDR"></a> <a href="#achievements"><img src="docs/images/look-nav-achievements.svg" height="40" alt="Achievements"></a> <a href="#mods"><img src="docs/images/look-nav-mods.svg" height="40" alt="Mods"></a> <a href="#optional-4x-textures-and-videos"><img src="docs/images/look-nav-optional-4x-textures-and-videos.svg" height="40" alt="4x textures"></a> <a href="#faq"><img src="docs/images/look-nav-faq.svg" height="40" alt="FAQ"></a> <a href="#what-does-not-work"><img src="docs/images/look-nav-what-does-not-work.svg" height="40" alt="Known issues"></a> <a href="#licence-and-credits"><img src="docs/images/look-nav-licence-and-credits.svg" height="40" alt="Credits"></a></p>
<!-- /contents -->

<p align="center"><a href="https://github.com/DivxPlays/redline-recompiled/releases/download/v0.4.0-alpha/trailer.mp4"><img src="docs/images/trailer.gif" width="480" alt="Eleven seconds of the trailer: racing cut to the beat"></a><br>
<a href="https://github.com/DivxPlays/redline-recompiled/releases/download/v0.4.0-alpha/trailer.mp4"><b>Watch the trailer</b></a> (41 seconds)</p>

The game's own code, translated from Xbox x86 to 64-bit Windows code, runs natively with a new graphics, sound and
input layer. It plays at your screen's refresh rate (up to 144 frames a second), at up to 4x resolution, in widescreen
and ultrawide, with a keyboard, any controller or a steering wheel (beta). It also has what the original never had:
Photo Mode in replays, your own music, HDR (experimental) and achievements.

**Not affiliated with Microsoft or Turn 10 Studios.** Nothing of the game comes with this download: the launcher
builds the port from **your own copy** of the disc, on your PC.

## Screenshots

| With the 4x textures | With the original Xbox textures |
|---|---|
| ![A race at 16:9 with the 4x textures](docs/images/race.jpg) | ![The same corner with the original textures](docs/images/race-original.jpg) |
| ![The car showroom](docs/images/showroom.jpg) | ![The grandstand straight with the original textures](docs/images/race-original-2.jpg) |

| The launcher | Its settings |
|---|---|
| ![The launcher](docs/images/launcher.png) | ![The launcher's settings](docs/images/launcher-settings.png) |

## What you need

| | Minimum | Recommended |
|---|---|---|
| **Windows** | 10, 64-bit (N editions also need Microsoft's free Media Feature Pack, from Windows' Optional features) | 11 |
| **Processor** | 2 cores (a race can hitch for a moment when the camera view changes) | 4 cores or more |
| **Memory** | 8 GB | 16 GB (the first build compiles faster with more) |
| **Graphics** | DirectX 11 at feature level 11_0 (the cards below) | A dedicated card with 4 GB, for the 4x textures |
| **Disk space** | About 6 GB, beside your disc image | About 18 GB, with the 4x textures |
| **Internet** | For the first build (about 95 MB of tools) | |

**Graphics cards with feature level 11_0:** a GeForce GTX 400 series, Radeon HD 5000 series, Intel HD Graphics 4000
(3rd-gen Core) or newer. Not enough: GeForce 300 series and older, Radeon HD 4000 series and older, and Intel HD
2000/3000. To check yours, run `dxdiag`: on the tab of the card the game uses, **Feature Levels** must list 11_0. On a
laptop or PC with two graphics chips, the game uses the faster one, which can be on the **Render** tab rather than
**Display**. The oldest of these cards have drivers for Windows 10 only, so Windows 11 may need one installed by hand.
Small integrated graphics play it too: the built-in Radeon of a Ryzen 7000 or 9000 desktop processor (2 compute
units) held 60 frames a second in a race at 480p and render scale 2.

**For the extras:**
- DLSS: a GeForce RTX card (RTX 20 series or newer; not the GTX 16 series).
- FSR 3: DirectX 12 with Shader Model 6.2: a GeForce GTX 10 series, Radeon RX 500 series, Intel Arc or Iris Xe, or
  newer.
- Make 4x textures: a dedicated card with Vulkan (a GeForce GTX 650, Radeon HD 7700 or newer), and 12 GB of free
  space. It needs at least 0.6 GB of free graphics memory (2.3 GB for full speed). The Radeon graphics built into AMD
  processors can't do it.

And:

- **Your disc image of Forza Motorsport (USA) (Rev 1)**: an `.iso` file (an XISO or a full-disc dump), or a folder
  with the disc's files (`Forza.xbe` and `media`). The launcher checks that it is this version; others are not
  supported.
- **Nothing to install.** The first build downloads its own tools (Python, the Capstone disassembler and the zig C
  compiler, about 95 MB, from their makers' sites) and NVIDIA's DLSS and AMD's FSR files, each checked against a known
  checksum. So it needs an internet connection the first time.

## Install and play

1. Download **RedlineRecompiled-0.4.0.zip** from the [Releases](../../releases) page and unzip it to a folder whose
   path is short, at most 120 characters (for example `C:\Games\RedlineRecompiled`).
2. Run **RedlineLauncher.exe**.
3. Drop your disc image (or the game folder) on the launcher, or choose it, then press **Build**. The first build
   takes about 5 to 10 minutes, and the launcher shows each step. If it stops, the launcher shows why, and **Report
   this problem** there opens a GitHub issue with the details filled in.
4. Press **Play**.

Your saves are in `hdd\Partition1\UDATA` (the launcher's **Saves** link) and the game's log in `build\redline.log`
(**Logs**).

**Updating:** the launcher says when a newer version is out. Close the launcher, unzip the new version over this folder,
start the launcher and press **Update**. It builds the game again, as each version changes it, and your saves and
settings stay.

## Controls

**Controllers**: Xbox, PlayStation, Switch and most others, plugged in at any time. Buttons go by position (the
bottom face button is A); RB and LB are the Xbox's Black and White buttons, or the gears with **Shift on Shoulders**.
A controller's racing buttons can be changed in **Recomp Settings > Controller Buttons**: choose an action, press the
button. They hold in every layout of the game's own Controller Options.

<p align="center"><img src="docs/images/controller-buttons.jpg" width="560" alt="Recomp Settings, Controller Buttons"></p>

**Keyboard**, two sets that change by themselves between a race and the menus:

| Racing | | Menus | |
|---|---|---|---|
| W / Up | accelerate | Arrows or WASD | move |
| S / Down | brake | Enter or Space | select |
| A D / Left Right | steer | Esc | back |
| Space | handbrake | Tab / Backspace | Start / Back buttons |
| E / Q | gear up / down | X, Y | X, Y buttons |
| C | look back | E / Q | Black / White |
| Z / X | look left / right | Page Up / Down | triggers |
| V | camera | | |
| H | HUD | F9 | take a picture (anywhere) |
| Esc | pause | P | Photo Mode (in a replay) |

The racing keys follow the layout chosen in the game's Options > Controller Options. Both sets can be changed in
**Recomp Settings > Driving keys / Menu keys**. The launcher works with a controller too: the d-pad moves, A chooses,
B goes back.

**Mouse look** (off to start with) turns the view with the mouse while you race, from every camera. Turn it on in Recomp
Settings, or in the launcher's Settings under Game & sound: **Swings back** returns to the front by itself, **Stays**
keeps the view where you leave it, and the middle button looks ahead again. **Mouse speed** and **Invert mouse** are
beside it. Pausing or Alt+Tab lets the mouse leave the window.

## Settings

In the launcher (**Settings**, in three tabs: Display, Graphics, and Game & sound; LB / RB or Tab) or in the game's main
menu (**Recomp Settings**); they are the same settings.

- **Language**: the game's eight (English, German, French, Spanish, Italian, Japanese, Korean, Chinese).
- **Video mode** (480p, 720p, 1080i), **Render scale** 1x-4x, **Upscaling** (FSR 1, NVIDIA DLSS, AMD FSR 3 or bilinear)
  and **Texture filter**.
- **Frame rate**: **Auto** by default, your screen's refresh rate, so frames come evenly; or 60, 120, 144 or 30.
- **Field of view**: see 10, 20, 30 or 40% more while driving, from every camera.
- **Car detail**: High keeps the other cars' badges, mirrors and exhausts when they are further away.
- **Shadow quality**: High gives your car's shadow a smooth edge (Render scale 2x or more).
- **Borderless fullscreen** (Alt+Enter too) and **Widescreen** (Off, for 4:3, needs Video mode 480p).
- **Ultrawide**: a wider view on a 21:9 or 32:9 screen, the HUD at its edges, and **Menu sides** filled from each
  menu's own picture (or black).
- **HDR**, **HDR brightness** and **HDR peak**: see [HDR](#hdr).
- **Button prompts** (**Prompts** in the game): Auto, Keyboard, Xbox, PlayStation, Steam Deck or Original.
- **Mouse look**, **Shift on Shoulders**, **Rumble strength**, **Enhanced audio**, **Speakers** (5.1 and 7.1) and
  **Achievement sound**.
- **Quit Game** is at the bottom of the main menu.

A new install picks its start by your graphics card. With about 4 GB of its own memory or more, that is 1080i with the
16x texture filter (Render scale 2x from about 6 GB, 1x below); otherwise 480p, Render scale 2x and the 8x filter. An
update never changes your settings.

| Field of view: Original | 40% wider |
|---|---|
| ![A race with the original view](docs/images/view-original.jpg) | ![The same place with the 40% wider view](docs/images/view-wide.jpg) |

<p align="center"><img src="docs/images/menu-ultrawide.jpg" width="720" alt="The main menu at 32:9 with its sides filled"></p>

## Photo Mode and screenshots

**F9** takes a picture anywhere in the game.

**Photo Mode** works in a replay: **View Replay** after a race, or **Options > Replay Theatre**. Press **P**, or click a
controller's right stick. The replay stops, everything drawn over it goes away, and you fly the camera anywhere within
100 metres of the car. Leave it, and the replay goes on where it was.

<p align="center"><img src="docs/images/photo-mode.jpg" width="720" alt="A picture taken in Photo Mode"></p>

| Photo Mode | Keyboard | Controller |
|---|---|---|
| Fly | W A S D (Shift: faster) | left stick |
| Down / up | Q / E | LT / RT |
| Look around | arrows | right stick |
| Zoom in / out | R / F | RB / LB |
| Tilt | Z / X | d-pad left / right |
| Level | C | X |
| Take the picture | Space or Enter | A |
| Hide the list of keys | H | Y |
| Leave | P or Esc | B |

Pictures are PNG files in `Pictures\Redline Recompiled` (**Photos** in the launcher opens it), without the version
number in the corner. For the biggest, 3840x2160, set Video mode to 1080i and Render scale to 4x. Both keys can be
changed in **Recomp Settings > Driving keys**.

## Your own music

Put songs in the `music` folder (**Music** in the launcher opens it). Each folder in it is a soundtrack, and songs
outside a folder become "My music": up to 100 soundtracks of 1,000 songs each. MP3, M4A, AAC, FLAC, WAV and WMA files
play; OGG and OPUS don't. The game looks for new songs when it starts.

Choose a soundtrack in **Options > Soundtracks**, or in a race's pause menu under **Soundtracks**. **Menu Music:
Soundtrack** plays it in the menus too. With **D-pad = Music** in the game's Controller Options, the d-pad's left and
right change songs in a race.

## Steering wheels

**Beta:** wheels work with pedals, buttons and, if you turn it on, force feedback, but nobody has tried this version on
a real one yet. Good or bad, please tell us how yours does: **Tell us how it works**, the last row of the Steering wheel
page, fills in a GitHub issue for you.

1. Install the maker's driver and set the wheel to its PC mode, not its Xbox or PlayStation mode. If you start the game
   from Steam, turn Steam Input off for it.
2. In the game, open **Recomp Settings > Steering wheel**. Choose **Accelerator**, press the pedal all the way down and
   let it go; then do the same for **Brake**. Separate pedals work too.
3. If the car steers the wrong way, choose **Steering** and turn the wheel to the left.
4. **Wheel buttons** sets what each button does.

<p align="center"><img src="docs/images/steering-wheel.jpg" width="560" alt="Recomp Settings, Steering wheel"></p>

- **Steering range:** on Auto, a wheel set to 900 degrees in its driver reaches full lock at 270. If yours is set to
  less there, raise it.
- **Force feedback** is experimental and off to start with. Begin at 10%, with both hands on the wheel. If it pulls
  into the corner instead of against you, turn on **Reverse forces**.
- There is no clutch or H-shifter, and split screen needs two controllers beside the wheel.
- If a wheel or its driver makes trouble, put `wheel=0` in `build\recomp.ini` to turn all of this off.

## HDR

**Experimental**, and off to start with. On a screen with HDR turned on in Windows (**Settings > System > Display**),
the sun on the cars' paint, brake lights and the edges of bright clouds shine brighter than white. On other screens
nothing changes.

**HDR brightness** sets how bright white text and the picture are, and **HDR peak** the brightest your screen can show;
both start on Auto. If the glints don't stand out, lower HDR brightness.

Pictures from F9 and Photo Mode stay ordinary ones. Windows' own screenshots of the game can come out too bright, and OBS
records HDR as HDR, so turn it off for ordinary videos.

## Achievements

32 achievements that the original game never had: racing, career, garage, modes and tracks. Each one pops up the
way the Xbox 360 showed them, in Redline's colours, with the opening of the game's own fanfare. **Achievements** on
the main menu lists them all. See [docs/achievements.md](docs/achievements.md).

<p align="center"><img src="docs/images/achievement.jpg" width="560" alt="An achievement popping up over the main menu"></p>

## Mods

Put each mod in its own folder in `mods` (the launcher's **Mods** link opens it), with its files at the same paths as
in the game folder: to change a file, copy it from `game` to `mods\<your mod>` at the same path and change the copy.
Turn each one on or off in **Mods** on the game's main menu; it takes effect at the next start, and when two mods have
the same file, the first by name wins. Whole files only: the menus' pictures are inside the archives in `media\cabs`.
Any file can be changed but the 37 the game checks itself: each track's `QuickPreview1.xb2`, and `mega.ca2`,
`megaxpr.ca2`, `ui_ntsc.ca2` and `cars.ca2` in `media\cabs`. For those, the disc's file is used.
Share only what you made, never the game's own files.

## Optional: 4x textures and videos

**Make 4x textures** on the launcher's Ready page makes every texture on your disc four times as detailed with
Real-ESRGAN on your graphics card. It takes about an hour and a half on a fast card (longer on others), needs about
12 GB and a dedicated graphics card with Vulkan, and downloads its tools the first time (about 67 MB). Cancel stops it; the
next time it picks up where it stopped. **Texture pack** in Settings turns them on and off. A pack made with an earlier
version needs a few minutes' work: press **Update 4x textures**, which the same button then reads.

The upscaled videos are still made on the command line: `python tools/vidpack.py`, which needs ffmpeg and an NVIDIA
card for its video encoder.

## FAQ

<details><summary><b>Does this download include the game?</b></summary>

No. Nothing of the game comes with it: the launcher builds the PC version on your PC from your own copy of the disc.
</details>
<details><summary><b>Can someone send me a built copy?</b></summary>

No. The built game is made from the disc's own code, so it cannot be shared. Build it from your copy; if the build
stops, press **Report this problem** on the page that says so.
</details>
<details><summary><b>Which version of the game does it need?</b></summary>

Forza Motorsport (USA) (Rev 1) or World, as an `.iso` (an XISO or a full-disc dump) or a folder with `Forza.xbe` and
`media`.
The launcher checks your copy as soon as you choose it, and says what it is if it is another one.
</details>
<details><summary><b>Why does the first Build download things?</b></summary>

So that nothing needs installing: Python, Capstone and the zig compiler (about 95 MB) and the DLSS and FSR files come
from their makers, each checked against a fixed checksum, into the port's `build\tools` folder.
</details>
<details><summary><b>The build stopped. What now?</b></summary>

The launcher says why, and **Show details** shows its log. The usual causes: a folder path longer than 120 characters
(move the port to something like `C:\Games\RedlineRecompiled`), a download your PC blocks (download the file it names
in your browser and leave it in Downloads), or another release of the game. Otherwise, press **Report this problem**:
it opens a GitHub issue with your version, Windows, graphics card, memory and the end of the log filled in, and your
name and folders taken out. Nothing is sent until you submit it there, which takes a free GitHub account. The whole log
is in `build\build.log`.
</details>
<details><summary><b>It stutters. What can I try?</b></summary>

Keep **Frame rate** on Auto, lower **Render scale**, set **Video mode** to 720p or 480p, or try DLSS (NVIDIA RTX) or
FSR 3. PCs with two CPU cores can still hitch when the camera view changes.
</details>
<details><summary><b>Can I start the game from a shortcut or Steam?</b></summary>

Yes. Once the launcher has built it, start `build\redline.exe` directly.
</details>
<details><summary><b>Does it run on Steam Deck or Linux?</b></summary>

Not yet: Windows 10 and 11 only for now. The built game runs under Proton, but the launcher can't build it there.
</details>
<details><summary><b>Does my steering wheel work?</b></summary>

Yes, as a beta: see [Steering wheels](#steering-wheels). It has not been tried on a real wheel yet, so please say how
yours does ([#27](../../issues/27)).
</details>
<details><summary><b>Will my saves survive an update?</b></summary>

Yes. Close the launcher, unzip the new version over the old folder and press **Update**; your saves and settings stay.
</details>

## What does not work

Xbox Live (shut down long ago), System Link and anything else online. If the game stops with an error, it says so in
a box, names the log and offers to report it: a new GitHub issue opens in your browser, filled in with the version,
Windows, your graphics card, memory and settings, and the end of the log (your user name and folders taken out). For
anything else that goes wrong, **Recomp Settings > Report a problem** opens the same form. Nothing is sent unless you
submit it, which takes a free GitHub account.

## Licence and credits

Redline Recompiled's own code is under the [MIT licence](LICENSE); the files under `third_party/` keep their own.

It uses [SDL3](https://www.libsdl.org/) for controllers (zlib licence), function signatures from
[XbSymbolDatabase](https://github.com/Cxbx-Reloaded/XbSymbolDatabase) (MIT licence code, [ODbL](https://opendatacommons.org/licenses/odbl/1-0/) data), the kernel export
list from [nxdk](https://github.com/XboxDev/nxdk) (CC0), AMD FidelityFX Super Resolution (MIT licence; the signed
FSR 3 libraries under AMD's licence), and NVIDIA DLSS (NVIDIA RTX SDK licence; DLSS is NVIDIA's). The build downloads
and runs [Python](https://www.python.org/) (PSF licence), [Capstone](https://www.capstone-engine.org/) (BSD licence)
and [zig](https://ziglang.org/) (MIT licence); Make 4x textures downloads Real-ESRGAN ncnn Vulkan (BSD 3-Clause),
numpy (BSD 3-Clause) and Pillow (MIT-CMU). Forza Motorsport is Microsoft's; this project contains none of it.
