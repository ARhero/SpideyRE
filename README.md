# SpideyMod

A mod for the PC port of **Spider-Man (2000, Neversoft/Activision)** that makes it play well on a
modern Windows PC: widescreen and high resolutions, menus that keep their shape on wide screens,
Xbox/PlayStation controller support with rumble, a mouse/right-stick camera, and working Alt+Tab
(including with Lossless Scaling frame generation).

You need your own copy of the game. This repository contains only the mod's own code; it does not
contain or distribute any game files or art.

## Install (players)

You need the game installed (the retail **v1.0** PC release, `SpideyPC.exe`) and Windows 10 or 11.

1. Download `SpideyMod.zip` from this repository's **Releases** page and unzip it anywhere.
2. Right-click `install.ps1` → **Run with PowerShell**, and pick your Spider-Man folder (the one with
   `SpideyPC.exe`). Or from a PowerShell window:

   ```powershell
   powershell -ExecutionPolicy Bypass -File install.ps1 -GameDir "C:\Games\Spider-Man"
   ```

3. Start `SpideyPC.exe` as usual. Under **Options → Video**, pick your screen's resolution.

What the installer does:

- Checks that your `SpideyPC.exe` is the v1.0 build (the mod does nothing on other builds).
- Downloads **dgVoodoo2 2.87.6** from its official GitHub release
  ([dege-diosg/dgVoodoo2](https://github.com/dege-diosg/dgVoodoo2)), verifies its SHA-256, and puts
  its 32-bit `DDraw.dll` and `D3DImm.dll` in the game folder. dgVoodoo2 runs the game's DirectX 7
  renderer on modern GPUs, keeps it at the 30 fps it was made for, and offers widescreen modes.
  If dgVoodoo2 is already in the game folder, it is kept.
- Sets up `dgVoodoo.conf`: 30 fps cap, borderless window at your desktop size (`-Fullscreen` for
  exclusive fullscreen), aspect-correct scaling, 8x antialiasing, no watermark.
- Copies the mod (`dinput8.dll`) and its settings (`SpideyMod.ini`; an existing one is kept).
- Copies every file it replaces to `SpideyMod-backup` first.

If the game is under `C:\Program Files`, run PowerShell as administrator, or copy the game folder
somewhere else (for example `C:\Games\Spider-Man`) and install there.

To remove everything again: `uninstall.ps1` (same `-GameDir`). It restores the backed-up files.

## Features

Settings are in `SpideyMod.ini` next to `SpideyPC.exe`; each module has its own section and
`Enabled` switch. A log is written to `SpideyMod.log` when `[General] Log=1`.

| Module | Section | What it does |
|---|---|---|
| Controller | `[Controller]`, `[ControllerMapping]` | Xbox (XInput) pads, and DualShock 4 / DualSense read directly (no Steam Input or DS4Windows needed): stick, D-pad, button mapping in the ini, Enter/Esc stand-ins for menus and intros, rumble including optional hit rumble |
| Camera | `[Camera]` | Mouse and right-stick orbit camera with sensitivity, invert, smoothing and auto-recenter |
| Display | `[Display]` | Every resolution your display supports in Options → Video (widescreen, 1440p and up), Hor+ widescreen field of view; pre-game menus, the save and name screens at your resolution, kept 4:3 and centred on wide screens over a widescreen background |
| AltTab | (always on) | Alt+Tab and Lossless Scaling frame generation work: lost DirectDraw surfaces are restored instead of the game exiting, textures survive, and keyboard/mouse keep working while the game or Lossless Scaling is in front |
| ErrorLog | (always on) | Logs the game's own graphics/input errors and window focus changes to `SpideyMod.log` |
| HookTest | `[HookTest]` | Diagnostic: logs frame timing; changes nothing |

While a pad is connected its buttons come from `[ControllerMapping]` (names are the Xbox ones: A =
Cross, B = Circle, X = Square, Y = Triangle, LB/RB = L1/R1, LT/RT = L2/R2, Back = Share/Create or a
touchpad click, Start = Options), not from the in-game Controller Config screen. A DualShock 4 or
DualSense plugged in by USB or Bluetooth is read directly (`PlayStationPads=0` turns that off);
rumble works over USB. With an XInput pad and a PlayStation pad both connected, both work: the
one you pressed last is in use, and button names, hints and the controller picture follow it.
Without any of these, the game's original DirectInput handling is used.

Options → joystick configuration shows a picture of the connected controller (Xbox or PlayStation
layout) with a line from each button to what it does under the current mapping
(`ControllerPicture=0` brings back the game's own screen). The pad itself comes from
`SpideyMod\pad_xbox.png` and `SpideyMod\pad_playstation.png` in the game folder (`PadPictureXbox` /
`PadPicturePlayStation`). These pictures are not in git; they come in the optional art pack (see
below). The button
positions in `padscreen.cpp` are measured on them, and a solid backdrop colour is cut away. The
triggers can't be seen from the front, so a trigger-shaped stand-in is drawn above each
bumper. Without the pictures, a drawn pad is used. To check the drawing without the game, build
the `padpreview` target and run `build\Release\padpreview.exe <folder> [backdrop.png] [picture folder]`
(the optional image goes behind the picture, such as a screenshot of the menu).

On the name screen (when saving, or entering a cheat) the D-pad types: Up/Down change the last
letter (A-Z, 0-9, space), Right adds a letter, Left deletes one, A finishes and B cancels.

In the menus the mouse cursor hides as soon as you press a pad button or move the stick, and comes
back when you move the mouse (`HideMenuCursor=0` turns this off).

The mod follows whichever you used last: press a pad button or move the stick and the hints name pad
buttons ("Press RT in mid-air to swing") and the menu cursor hides; press a key or move the mouse and
hints go back to keyboard keys and the cursor returns (`HintButtonNames=0` keeps keyboard names).
A PlayStation controller (DualSense, DualShock 4) is recognised and hints say Cross, Triangle, R2...;
`ButtonStyle=xbox` or `playstation` forces one set of names. A pad plugged in after the game has
started also gets the Options "joystick configuration" item.

### Widescreen menu background

The first time the main menu is shown, the mod builds a widescreen version of the menu background
from the game's own art and saves it as `SpideyMod\menu_bg.bmp`; later starts just load it. Replace
that file with any 24/32-bit BMP to use your own picture, or set `GenerateMenuBackground=0` to keep
the game's background stretched.

### Widescreen title and legal screens (optional, your own art)

The title screen (PRESS ENTER) and the legal screen before it are drawn 4:3 in the middle of the
screen with a dimmed copy behind, unless you supply widescreen pictures: 24/32-bit BMPs at
`SpideyMod\title_bg.bmp` and `SpideyMod\legal_bg.bmp` (any size; cropped to fill the screen).
They are not in git; ready-made ones come in the optional art pack (see below).

`tools\compose_title.ps1` builds both from art you provide: a 16:9 city picture with nothing on
it (for example made by outpainting the original title screen with an image generator, with
Spider-Man and the text covered), plus transparent `spiderman.png` and `logo.png` cut-outs in one
folder. It draws the web, PRESS ENTER and the copyright text itself.

```powershell
powershell -ExecutionPolicy Bypass -File tools\compose_title.ps1 -Background <city.png> -Art <folder> -Out <folder>
```

Then copy `title_bg.bmp` and `legal_bg.bmp` from `-Out` into `<game>\SpideyMod`.
`node tools\pkr_list.mjs <game>\data.pkr Title.bmp <folder>` extracts the original screens for reference.

### Optional art pack

`SpideyMod-ArtPack.zip` is a separate download on the GitHub release page, kept out of git:

- `pad_xbox.png`, `pad_playstation.png`: the controller pictures for the joystick configuration screen.
- `menu_bg.bmp`: the widescreen menu background (the mod also builds this itself on first start).
- `title_bg.bmp`, `legal_bg.bmp`: widescreen title and legal screens.

Unzip it into the game folder so the files land in `<game>SpideyMod`. Everything in the mod
works without it.

The art pack is fan-made and unofficial, and it is not covered by this project's code license. It
uses or is derived from material owned by others: Spider-Man, the logo and the game's art are
© Marvel and © Activision; the Xbox controller is a trademark of Microsoft and the DualSense /
PlayStation controller of Sony Interactive Entertainment. All rights belong to their respective
owners, and no endorsement is implied. If you own any of this and want it removed, open an issue
and it will be taken down.

## Build from source

Requirements: Visual Studio 2022 (MSVC x86 toolset, Windows SDK), CMake ≥ 3.24, Git. MinHook is
fetched at configure time from [TsudaKageyu/minhook](https://github.com/TsudaKageyu/minhook), tag v1.3.4.

```powershell
.\build.ps1 -NoDeploy                        # build only: build\Release\dinput8.dll
.\build.ps1 -GameDir "C:\Games\Spider-Man"   # build and copy dinput8.dll (+ SpideyMod.ini if missing) into a game folder
.\install.ps1 -GameDir "C:\Games\Spider-Man" # or: full install (dgVoodoo2 too) using the built DLL
```

GitHub Actions builds the DLL on every push; pushing a tag such as `v0.5.0` publishes a release
with `SpideyMod.zip`.

The mod is loaded as a `dinput8.dll` proxy next to `SpideyPC.exe` (it forwards `DirectInput8Create`
to the system DLL) and hooks the game with MinHook. It only runs on the retail v1.0 exe (PE
timestamp `0x3B7A3167`) and checks the bytes of every function it hooks first.

## Credits

- [MinHook](https://github.com/TsudaKageyu/minhook) by Tsuda Kageyu (BSD 2-Clause); its license is in
  the release zip under `licenses`.
- [dgVoodoo2](https://github.com/dege-diosg/dgVoodoo2) by Dege, downloaded by the installer from its
  own release page, not redistributed here.
- Spider-Man is © Marvel; the game is © Activision. This is an unofficial fan project.
