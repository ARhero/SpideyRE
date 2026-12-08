# SpideyMod

A hook DLL for the PC port of Spider-Man (2000, Neversoft/Activision), retail v1.0 build
(`SpideyPC.exe`, PE timestamp `0x3B7A3167`). It is loaded as a `dinput8.dll` proxy placed next to
`SpideyPC.exe` and forwards `DirectInput8Create` to the real system DLL.

This repository contains only our own code. It does **not** contain or redistribute any game files.

## Build

Requirements: Visual Studio 2022 (MSVC x86 toolset, Windows SDK), CMake ≥ 3.24, Git (MinHook is
fetched at configure time from github.com/TsudaKageyu/minhook, tag v1.3.4).

```powershell
.\build.ps1             # Release build, copies dinput8.dll (+ default SpideyMod.ini if missing) into C:\SpideyRE\game-work
.\build.ps1 -NoDeploy   # build only
.\build.ps1 -ForceIni   # also overwrite the game folder's SpideyMod.ini with the default
```

## Configuration

`SpideyMod.ini` next to the game exe. Every feature module has its own section and `Enabled` switch.
A log is written to `SpideyMod.log` next to the game exe when `[General] Log=1`.

| Module | Section | Status |
|---|---|---|
| HookTest | `[HookTest]` | Smoke test: hooks `PCGfx_EndScene` (0x506160) and logs frame timing |
| Controller | `[Controller]`, `[ControllerMapping]` | XInput pads (Xbox; PlayStation via Steam Input/DS4Windows): stick, D-pad, ini button mapping, menu/intro Enter/Esc stand-ins, rumble incl. optional hit rumble |
| Camera | `[Camera]` | Mouse and right-stick orbit camera with sensitivity, invert, smoothing and auto-recenter |
| Display | `[Display]` | Extra resolutions (incl. widescreen/1440p+) in the in-game video menu and Hor+ widescreen FOV with matching object culling; pre-game menus at the saved resolution, kept 4:3 and centred on wide screens with a widescreen background |
| AltTab | (always on) | Alt+Tab and Lossless Scaling frame generation work: restores lost DirectDraw surfaces instead of exiting, keeps textures as managed textures so they survive, and keeps keyboard/mouse input working while the game or Lossless Scaling is in front |
| ErrorLog | (always on) | Logs the game's own graphics/input error reports and window focus changes to `SpideyMod.log` |

While an XInput pad is connected, its buttons come from `[ControllerMapping]`, not from the in-game
Controller Config screen. Without an XInput pad the game's original DirectInput handling is used.

## Widescreen menu background

The menu background picture is not shipped (it is derived from game art). To make it, set
`DumpMenuBackground=1`, open the Options menu once (saves `SpideyMod\menubg_dump_0.bmp`), then run

```powershell
node tools\make_menu_bg.mjs <game>\SpideyMod\menubg_dump_0.bmp 2560 1440 <game>\SpideyMod\menu_bg.bmp
```

Without the file the game's own background is stretched to the screen width.

The title screen (PRESS ENTER) and the legal/copyright screen before it can also be replaced with
widescreen art: put 24/32-bit BMPs at `SpideyMod\title_bg.bmp` and `SpideyMod\legal_bg.bmp` (any
size, cropped to fill the screen). Without them those screens stay 4:3 in the middle of the screen.
They are recognised by their content (`Title.bmp` / `LegalPC.bmp` in `data.pkr`).

`tools\compose_title.ps1` builds both from your own art: a 16:9 city picture with nothing on it,
and a folder with transparent `spiderman.png` and `logo.png` cut-outs. It draws the web, the
PRESS ENTER text and the copyright text itself. No art is kept in this repository.

```powershell
powershell -ExecutionPolicy Bypass -File tools\compose_title.ps1 -Background <city.png> -Art <folder> -Out <folder>
```

Then copy `title_bg.bmp` and `legal_bg.bmp` from `-Out` into `<game>\SpideyMod`.
`tools\pkr_list.mjs <game>\data.pkr Title.bmp <folder>` extracts the game's original screens for reference.

## Uninstall

Delete `dinput8.dll`, `dinput8.pdb`, `SpideyMod.ini`, `SpideyMod.log` and the `SpideyMod` folder from the game folder.
