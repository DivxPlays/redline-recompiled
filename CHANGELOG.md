# Changelog

<!-- /kit:release adds one section per version, newest first:

## 1.2.0 Beta (2026-11-10)

### New
- ...

### Fixed
- ...
-->

## 0.4.0 Alpha (2026-12-24)

### New
- Photo Mode: in a replay, press P or click the right stick. The replay stops, everything drawn over it goes away, and
  you fly the camera: anywhere within 100 metres of the car, with zoom and tilt. The keys and buttons are listed on screen (H or Y
  hides them, and they are never in the picture). Leave it, and the replay goes on where it was. It doesn't open during
  a pit stop.
- A screenshot key, F9, anywhere in the game. Pictures go to the Redline Recompiled folder in
  your Pictures, as PNG and without the version number in the corner; Photos in the launcher opens it. With Video
  mode 1080i and Render scale 4x they are 3840x2160, even on a smaller screen.
- Your own music: put songs in the music folder beside RedlineLauncher.exe (Music in the launcher opens it). Each folder in
  it is a soundtrack to choose in Options > Soundtracks or in a race's pause menu; songs outside a folder become "My
  music". MP3, M4A, AAC, FLAC, WAV and WMA files play; the game looks for new ones when it starts. (#41)
- Steering wheels (beta), with pedals, buttons and, if you turn it on, force feedback. Plug yours in, then set the pedals
  once in Recomp Settings > Steering wheel: the game asks you to press each one, so any make should work, separate pedals
  too. The car steers as it did with the Xbox's own wheels: as far as you turn, at once, without a pad's dead zone and
  delay.
  Steering range, a dead zone and what each button does are there as well. Force feedback is experimental and off to
  start with: begin at 10%. There was no real wheel to try this on, so please tell us how yours does. (#27)
- Report a problem without typing out the details. When a build or Make 4x textures stops, the launcher shows "Report this
  problem"; in the game, Report a problem is the last row of Recomp Settings, and Steering wheel has "Tell us how it works".
  Each opens a GitHub issue in your browser with your version, Windows, graphics card, memory and the end of the log
  filled in (from the game, your settings too), and your name and folders taken out. Nothing is sent until you submit it there, which takes a free
  GitHub account.
- Field of view, in Recomp Settings and the launcher: see 10, 20, 30 or 40% more while driving, from every camera. The
  mirror and the replays' TV cameras keep their own.
- Mouse look, in Recomp Settings and the launcher, off to start with: look around with the mouse while you race, from every
  camera. Let the view swing back to the front by itself, or stay where you leave it; the middle button looks ahead again.
  Mouse speed and Invert mouse are there too. While it is on, the mouse stays in the game's window during a race; pause or
  Alt+Tab lets it go. In split screen it is player 1's. (#7)
- Car detail: High keeps the other cars' badges, mirrors, exhausts and rear windows when they are further away. On the
  Xbox, they lost them from about 20 metres. A little slower with many cars in view.
- HDR (experimental), in Recomp Settings and the launcher, off to start with: on a screen with HDR turned on in Windows,
  the sun on the cars' paint, brake lights and the edges of bright clouds shine brighter than white, as the game always
  worked them out; the Xbox cut them off at white. HDR brightness sets how bright white text and the picture are, HDR
  peak the brightest your screen can show; both start on Auto. Screenshots and photos stay ordinary pictures. On
  other screens nothing changes.
- Shadow quality: High gives your car's shadow a smooth edge, where a low sun showed steps. It needs Render scale 2x or
  more.
- The launcher's Settings have three tabs: Display, Graphics, and Game & sound.
- A new install starts sharper on a graphics card that is up to it: 1080i with the 16x texture filter, on cards with about
  4 GB of their own memory or more (Render scale 1x there, 2x from about 6 GB). Other PCs start as before. If you already
  play, your settings stay as they are. The launcher's main page shows the video mode too.

### Changed
- The mouse cursor is out of the way in a race, a replay and Photo Mode. In a race it comes back when you pause; it is
  always there over the window's frame and in other windows.
- Recomp Settings and Mods react at once: a row changes the moment you press it, and every quick press counts. Each
  change used to take half a second, and the next half second of presses was lost.
- After an update, the game prepares the graphics your races have used again while it starts (a few seconds,
  before the intro; "Preparing graphics: 120 of 196" shows in the corner meanwhile), so the first car select and
  races after updating don't pause or flicker while it does. This version starts keeping a list of them, so it works
  from the next update on.
- The graphics an update leaves behind are cleared from the shader cache (shadercache, beside the game) at start:
  it had kept every version's (one PC's had gathered 4,100 files, 30 MB, of which it still used 168).
- Mods is on the game's main menu now, between Achievements and Recomp Settings; it was a page inside Recomp
  Settings. The main menu's Achievements entry reads "Achievements 10/32" (its "10 of 32" took two lines).
- A crash report says how much memory was in use (the game's, Windows' and the graphics card's), so a crash from running
  out can be told from the rest. It also takes your user name out more cleanly (only where it stands as a word of its
  own, not out of the middle of others), and the log no longer names your driver profile.
- A key or a controller button skips the start-up screens, so the intro starts about 5 seconds sooner. (#64)
- Made a 4x texture pack with an earlier version? The launcher's button reads "Update 4x textures" now: it takes the
  spoilt pictures (below) out of your pack and makes the menu backgrounds again, in a few minutes. What it takes out goes
  to build\replaced_textures, in case one was your own; delete that folder when you like (about 0.4 GB). (#38)
- Recomp Settings calls Button prompts "Prompts" and the keys' Brake/Reverse "Brake", so their longest choices fit on the row.
- Groundwork for Steam Deck and Linux, which are not supported yet: the launcher can't build the game there. The game
  itself runs better under Proton, and Button prompts has a Steam Deck choice.

### Fixed
- The game is sharp on screens that Windows enlarges (125%, 150% and so on: most 4K screens and many laptops). It drew a
  smaller picture, which Windows stretched: 2560x1440 on a 4K screen at 150%. It fills every pixel now, which asks a
  little more of the graphics card there.
- FSR 1 works at 480p with Render scale 2x in the window the game first opens. The picture was one line too small for it.
- A split-screen race no longer writes 60 lines a second to the log, so a crash report from one shows what happened.
- The window is black, not white, for the moment before the game's first picture.
- The game's first window always fits on the screen (on a 1080p laptop at 125% it hung over the edge), and so does one last
  used on another monitor that is scaled differently.
- The pause menu no longer leaves a thin bright line of the race along the left and top edges of the screen.
- With Ultrawide on, the other cars switched to their simplest look at half the distance they should. They keep it as
  long as on a 16:9 screen now.
- The game no longer stops with "guest heap exhausted" while a race loads, after an evening of racing or a while in
  the track list. It never gave back the memory of the track previews, races and sounds it was done with, until none
  was left. Now it does, and 480p gets as much memory as 720p and 1080 have. (#17, #37, #42, #48, #52, #54, #66, #67)
- Opponents' cars no longer drown out your own. The game turns them down by 3 dB for every opponent you can hear, and
  Redline Recompiled erased that setting: with four of them near you, they were 12 dB too loud. (#53, #34, #38)
- Races distort much less when the sound gets busy: everything plays 6 dB quieter, as on the Xbox, which leaves room for
  many cars at once. You may want to turn your speakers up a little.
- A buzz on engines, tyres and other effects is gone, and they play at their right speed and pitch (they were 1.5% slow).
- With Enhanced Audio on, looped sounds repeat without a tiny jump at the seam. (Thanks to mafph, #50)
- In 720p and 1080i, the TV cameras (replays, after the finish, Drivatar races) no longer turn into a small picture in
  the top-left corner with streaks over the rest. The blur they are meant to have is there now. (#43)
- Alt+Tab no longer presses Start in the menus (it could resume a paused race), nor do Shift+Tab, Alt+Enter and the
  like. A controller no longer drives the game, or rumbles, while another window is in front. (#39)
- build\redline.exe can be started by itself, from a shortcut or Steam: it finds the game folder you chose in the
  launcher. If the game's files aren't there, it says what to do instead of offering to report a crash. (#65)
- The launcher no longer hangs when a build tool's download goes silent (it could wait an hour): after a minute it tries another
  way, and Cancel works at any time. (#40)
- When Windows has no memory left for a picture, the game leaves it out for a moment instead of crashing. (#69)
- A crash report's title is the error itself. It could be an unrelated line that was logged at the same moment.
- New graphics are prepared about 3 times faster. Each is still prepared only once: the game keeps them.
- The game no longer stops at start with "D3D11CreateDevice failed (887A0004)" on graphics cards that have Direct3D
  11 but not its 11.1 level (GeForce 600 and 700 series, many laptop chips): it runs on them now. If the fastest card
  in a PC can't, it uses Windows' default one. (#31)
- Make 4x textures runs on graphics cards with less memory: when it runs out, it tries again in smaller pieces (about
  0.6 GB instead of 2.3, and slower). If that is still too much, it says so; it used to blame Vulkan. A card only just
  too small could also have left broken textures in the pack without a word. (#32)
- A sponsor's logo on your car no longer has pieces of other sponsors' logos under it (the paint shop's decals). A car
  painted before may need its design opened and saved once more. In 1080i, the small pictures of your layers
  show the right logos too. (#28)
- With a frame rate above 60, the game no longer freezes, or drops to a frame every second or two, when the graphics
  card can't keep up (seen on an integrated Radeon at 144). The game now waits for the card, and every picture it
  finishes is shown. (#51)
- At 120 and 144, races no longer run in slow motion while the game gets fewer than 30 or 36 frames a second.
- 4x textures no longer spoil the dials, their needles and small numbers, the button icons and the largest pictures
  (those stay as on the disc), and menu backgrounds have no fine scratch lines any more. (#38)
- The launcher says what is really wrong: a disc image that was cut short in copying is "incomplete" (it was "not the
  right disc"), and a folder Windows won't let it write in, such as Program Files, is named as such with what to do.
- A game folder left half-unpacked, by a full drive or a closed launcher, is completed by the next Build. It counted as
  finished, and the build or the game then failed. Files the build itself left half-written are made again too.
- A download that stops halfway is tried again instead of being taken for complete; when it keeps failing, the launcher
  says so in plain words.
- Make 4x textures stops when the game's folder is gone (a drive that isn't connected) instead of finishing with nothing.
  A texture it was writing when you pressed Cancel is made again the next time; it could stay missing for good.
- Long rows in Recomp Settings and Mods (Shift on shoulders, Rumble strength, Achievement sound, a mod's long name) stay
  on their line; their ON or OFF used to land on the row below.
- The launcher shows the whole error when a build step fails: the start of the line could be missing. A step that ends
  without a word (a virus scanner, a crash) is said to have done so, instead of showing the last good line as the error.
- Dropping another disc image on the launcher's "The build stopped" page no longer leaves the log over the buttons, and a
  failed Make 4x textures no longer stays on screen after a Rebuild or once you choose another copy.
- Accented letters in folder names show properly in the launcher.
- Sound comes back by itself when your headset or speakers are unplugged, reconnected or given other settings in Windows,
  and it follows when you pick another output device. It used to stay silent until the next start. (An idea from mafph, #80)
- With DLSS or FSR 3, lettering stays sharp and still over a moving picture: the race clock no longer smears, and the results,
  the pre-race menu and the showroom's menus no longer shimmer at their edges. It is drawn at your window's own size now.
- With DLSS or FSR 3, menus after a race or the showroom no longer flicker, a video played after one no longer risks
  standing still, and split screen uses FSR 1: player 1's half was blurry or ragged at speed.
- With DLSS or FSR 3, the game no longer risks freezing for good as a race starts, while new graphics are still being
  prepared.
- If the graphics driver restarts or is updated while you play, the game stops and says so instead of going on behind a
  frozen picture. A few rare errors that closed it without a word show the crash message too.
- A mod that changes a file the game checks itself (a track's QuickPreview1.xb2, or mega, megaxpr, ui_ntsc or cars.ca2 in
  media\cabs) no longer stops the game: the disc's file is used, and the log says so.
- Recomp Settings > Driving Keys and Menu Keys: a row waiting for a key gives up after 5 seconds, or when you press a
  button, instead of taking the next key you press later.
- Updating always builds the new version, also when your last build is newer than the release's files (it could stop with
  "zig c++ failed" every time).
- From the next update on, unzipping it while the launcher is open no longer leaves the launcher asking to Update for
  ever: it says to close it and unzip the update again.
- The launcher's window fits the screen when it opens: at 1080p and 150% its bottom row was behind the taskbar.
- In a folder whose name has letters the PC's language settings lack, the launcher says so at once instead of blaming a
  download. A disc of another edition, such as World, is no longer called damaged.
- Cancelling Make 4x textures no longer leaves its pictures in Windows' temporary folder, and cancelling a build while it
  copies the DLSS or FSR files no longer leaves a broken one behind.
- The launcher's What's new scrolls (mouse wheel, or up and down on the keyboard or a controller), so a long list
  of changes can be read to the end. (#29)

## 0.3.0 Alpha (2026-11-12)

### New
- A Language setting, in the launcher's Settings and the game's Recomp Settings: English, German, French, Spanish,
  Italian, Japanese, Korean or Chinese, the eight the game came with. It used to always start in English. Until you
  choose one, it is Windows' display language when the game has it (else English). It takes effect the next time the
  game starts. (#19)
- Shift on Shoulders, in the launcher's Settings and the game's Recomp Settings: on a controller in a race, RB
  shifts up and LB down (in any controller layout), and the camera and HUD move to the right and left stick clicks.
  (#3)
- Achievement Sound, in the launcher's Settings and the game's Recomp Settings: turns the fanfare of the achievement
  pop-up off or on.
- Controller Buttons, in the game's Recomp Settings: choose a controller's button for each racing action
  (accelerate, brake, e-brake, gear up and down, look back, left and right, camera, HUD). Your buttons hold in every
  layout of the game's Controller Options, and the menus keep the usual ones. Until you change one, the controller
  works as before; Layout: The Game's goes back to that. (#3)
- Make 4x textures, on the launcher's Ready page: every texture on your disc made four times as detailed by
  Real-ESRGAN on your graphics card, with no command line. It takes about an hour and a half on a fast graphics
  card and longer on others, needs about 12 GB and a graphics card with Vulkan, and the first time downloads its
  tools (Real-ESRGAN and two Python packages, about 67 MB). Cancel stops it; the next time it picks up where it
  stopped.
- Rumble Strength, in the launcher's Settings and the game's Recomp Settings: 100%, 75%, 50% or 25% of the game's
  rumble, for controllers that rumble harder than the Xbox's did. The game's Controller Options still turn it off.
- Mods: a folder in the new mods folder (beside the game folder) whose files take the place of the game's own, at
  the same paths as in the game folder (media\cars\...). Each one can be turned off in Recomp Settings > Mods; when
  two mods have the same file, the one first by name wins. Changes take effect the next time the game starts. Mods
  in the launcher's footer opens the folder.

### Changed
- With Ultrawide, the menus' sides are no longer black: each menu's own picture carries on into them, blurred and
  darker towards the screen's edges, while the menu itself stays 16:9. Menu Sides (Settings and Recomp Settings)
  keeps them black. Screens with 3D across the screen, such as the showroom and the starting grid, already filled it.
- Frame rate has an Auto setting, now the default: the refresh rate of the screen the game opens on (halved above
  165 Hz), so each frame stays on screen for one refresh. At 60 frames a second, a 120, 144 or 165 Hz screen without
  G-Sync or FreeSync showed frames for 2 and 3 refreshes in turn, which looks like a stutter however smoothly the game
  runs. A frame rate you chose before stays as it was.
- The launcher's Settings has two tabs, Picture and Game & sound (LB / RB or Tab switch them), and every setting of
  the game's Recomp Settings: Button prompts and Texture dump were in the game's menu only.
- Achievements now pop up the way the Xbox 360 showed them, in Redline's colours: at the bottom of the screen a red
  ring with the emblem pops up, a bar opens out of it with "Achievement unlocked" and the name, and it closes back
  after 4 seconds. Each one plays the opening of the game's own fanfare, read from your disc.

### Fixed
- Night tracks such as Tokyo: half the road and its barriers no longer glow white with a hard straight edge, and the
  shadow under the car no longer shows as a dark box against them. At night only the headlights light up the road
  now. (#24, #28)
- A car painted in The Garage's Customize Paint keeps everything printed on it: its lights, badges, grille,
  lettering and interior used to go blank, the grille and other parts taking the paint's colour or grey, and the car
  looked flatter. A car painted with an earlier version gets them back when you paint it again. (#28)
- A picture in a race (such as the car status box's drivetrain diagram) no longer shows an old picture instead,
  like a car's picture from the garage. (#28)
- With the frame rate at the screen's refresh rate (as Auto sets it), frames now keep step with the screen. The game
  kept time by a clock of its own, which drifts against the screen's, and whenever the two lined up badly (for
  about 45 seconds every few minutes on a 144 Hz screen) a frame was shown twice and the next skipped many times a
  second: a stutter that came and went however smoothly the game ran.
- On PCs with few CPU cores, loading the texture pack and preparing graphics in the background no longer competes
  with the game itself, which caused some of the stutters in races as new scenery came in.
- The keyboard's racing keys now do what their names say in every controller layout of the game's Controller
  Options. With a layout other than the default, they used to do another layout's job: with "Shift on A/B Buttons",
  E (gear up) shifted down and Space (handbrake) shifted up. Controllers were already right.
- The launcher says at once whether a disc image or folder is the right one, as soon as you choose it ("the right
  disc", or what it is instead: another release of Forza Motorsport with its version, another game by name, a damaged
  or modified copy, or no Xbox disc at all). Build with a wrong one stops within seconds with the same words; it used
  to download the build tools and unpack all 3.6 GB first, then report only a checksum. (#1)
- After an update, the launcher builds the game again ("Update your build") before Play. It used to go on playing
  the game built by the earlier version, so the game's own fixes and features never arrived and its corner showed
  the old version number. (#25)
- A car you own could get a blank picture (a grey box with a black band) in the bar under the cars: the game draws
  each owned car's picture and saves it, and that drawing sometimes failed. A picture already saved blank comes back
  when you repaint that car once (The Garage > Customize Paint). (#26)

## 0.2.3 Alpha (2026-11-11)

### Fixed
- Build no longer stops at "not an XDVDFS image" with a full-disc dump of the game (the kind Redump makes, with the
  disc's video partition first): the launcher finds the game in it, as in the smaller XISO kind. (#23)

## 0.2.2 Alpha (2026-11-11)

### Fixed
- Build no longer stops with "The download failed (error 800C0008)" on PCs where the browser downloads fine: when
  Windows' download fails, the launcher tries again with curl (built into Windows). If that fails too, it names the
  file to download in your browser, and Build takes it from your Downloads folder. The update check uses curl the
  same way, so those PCs are told about new versions too. (#22)
- While the launcher downloads a build tool that way, the build card shows how far it has got ("5 of 82 MB").

## 0.2.1 Alpha (2026-11-10)

### Fixed
- No more freeze of about 2 seconds the first time a 3D scene shows with DLSS or FSR 3 on (at car select, or a race's
  countdown): the upscaler now starts while the game boots.
- Far less stutter in races the first time new cars, tracks or effects appear: the graphics they need are now
  prepared in the background, several at once, instead of the race waiting for them (the first race's loading
  screen froze for about 3 seconds, its start for 1). (#3)
- With Ultrawide on a 21:9 or 32:9 screen, the rear-view mirror was stretched sideways, its cars twice as wide; it
  keeps its shape now.
- The loading screen before a race shows the track's picture, map and conditions. It showed a magnified, cut-off
  copy of the car select screen with a black box where the car had been. (#21)

## 0.2.0 Alpha (2026-11-10)

### New
- 32 achievements the original game never had (racing, career, garage, modes and tracks): each one pops up when
  earned, and Achievements on the main menu lists them all, earned or not.
- The launcher says when a newer version is out (it asks GitHub at most once a day, and says nothing when
  offline); a click shows its notes and offers its download page. It never downloads or installs it itself. (#11)
- The first start after an update shows what changed in that version, once. (#12)
- The launcher works with a gamepad alone (or the arrow keys): the d-pad or stick moves a ring over the buttons,
  A (Enter) chooses, B (Esc) goes back, and left and right change a setting. Choosing the disc image still opens
  Windows' own file picker, which needs a mouse, touch or the keyboard. (#13)
- When the game stops on an error, its message offers to report it: a new GitHub issue opens in the browser, filled
  in with the version, the Windows version, the video settings and the end of the log, with your user name, PC
  name and folders taken out. Nothing is sent unless you submit it. (#14)

### Changed
- Nothing to install: the launcher no longer needs Python or Visual Studio. The first build downloads what it needs
  (Python, capstone and the zig compiler, about 95 MB, each checked against a fixed checksum) into the port's
  build\tools folder, and builds with them. (#1, #8, #15)
- The launcher's footer says the port is made with the help of AI. (#10)
- The zip has no folder inside any more: unzip it into the port's folder, and a new version unzipped into the same
  folder updates it, keeping your saves and settings. (0.1.0's zip had a RedlineRecompiled-0.1.0 folder inside: to
  update from it, unzip this version into that folder.)

### Fixed
- The build no longer runs out of memory ("C1002: compiler is out of heap space") on PCs with 16 GB of RAM or
  less. One of the generated files needed 65 GB to compile; now the whole compile needs about 3 GB.
  (#2, #3, #8, #16)
- The build no longer stops with "No such file or directory: analysis\Forza.functions.json" after you choose the
  disc image with the launcher's file picker. (#5, #9)
- "cl not found on the MSVC PATH": the build notices when Visual Studio was installed, updated or repaired after a
  failed try. If Visual Studio's setup still fails, the log now shows its own message. (#18)
- In the launcher's Settings, the ‹ arrow now steps a setting back; it used to step it forward. (#6)
- At 720p the game no longer crashes to the desktop ("guest heap exhausted") while loading a race after one or
  more races. (#17)
- The bumper and hood camera views in a race showed only the rear-view mirror on a black screen; they now show the
  road.
- Cancel in the launcher stops the build at once; it used to let the step it was on (extracting the disc,
  translating, compiling) run to its end.
- Achievements are kept between starts (they were earned again, with their pop-ups, each time a profile loaded).
- The track previews in the event list play at their own speed when the frame rate is above 30 (they ran up to
  almost 5 times too fast).
