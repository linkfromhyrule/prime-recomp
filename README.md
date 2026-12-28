# Prime Recomp

Metroid Prime Trilogy (Wii, NTSC-U) running as native ARM64 code on Android, made on the device from your own disc.

The app reads the game code from your disc image, translates it into native code once (about 25 minutes on the AYN Thor), and then runs it on top of Dolphin and PrimeHack: Dolphin still does the graphics, sound and the rest of the Wii, PrimeHack adds the shooter-style aiming and Prime-specific fixes. No PC is needed after installing the app.

**Not made or endorsed by Nintendo or Retro Studios. No game files come with the app or this repository: you need your own disc.**

**Version 0.1 is an early test version.** All three games start and are playable on device, but full game completion from start to finish has not been completed yet. Save at the save stations, keep more than one save file, and expect bugs.

## Screenshots
Taken on the AYN Thor. The games' pictures show both screens: the game on top, the live map below.

| Metroid Prime | Metroid Prime 2: Echoes | Metroid Prime 3: Corruption |
|---|---|---|
| ![Metroid Prime in the Chapel of the Elders, with the map of Phendrana Drifts on the bottom screen](design/screenshots/prime-1.jpg) | ![Metroid Prime 2 in Hive Chamber C, with the map of the Temple Grounds on the bottom screen](design/screenshots/prime-2.jpg) | ![Metroid Prime 3 in Hypermode at a save station, with the map of Bryyo on the bottom screen](design/screenshots/prime-3.jpg) |

The map comes in four colour themes:

| Classic (default) | Cyan | Phazon | Chozo |
|---|---|---|---|
| ![The map in the Classic theme](design/screenshots/map-classic.jpg) | ![The map in the Cyan theme](design/screenshots/map-cyan.jpg) | ![The map in the Phazon theme](design/screenshots/map-phazon.jpg) | ![The map in the Chozo theme](design/screenshots/map-chozo.jpg) |

| Start screen | Settings |
|---|---|
| ![The start screen: Play, Settings, About, and all three games ready](design/screenshots/start-screen.jpg) | ![The settings: resolution, HD textures, texture pack import, music, controls](design/screenshots/settings.jpg) |

The HD texture packs were installed for these pictures. They are a separate download, see [below](#hd-textures-and-button-icons).

## What you need
- **An AYN Thor.** The app is built and tested on it: the bottom screen shows a live map, and the controls and button prompts are the Thor's. Similar ARM64 handhelds (e.g. AYN Odin) should work, without the map if there is no second screen. Android 10 or later, ARM64 only.
- **Your own Metroid Prime Trilogy disc, NTSC-U (game ID R3ME01)**, as a disc image: dumped from your own disc with a Wii and a dumping tool (ISO, WBFS, RVZ and the other formats Dolphin reads). PAL and Japanese discs are not supported. 
- **About 1.5 GB of free storage**, besides your disc image. Measured on the Thor after preparing and trying all three games: 1.1 GB (the app 185 MB, the translated games 560 MB, saved shaders 345 MB; the shaders grow a little as you play). HD textures need much more, see below.

## First start
1. Install the APK, open the app and choose your disc image.
2. The app checks the disc and prepares all three games: about 25 minutes. Plug the device in and leave the screen on (the work pauses while it is off). If it is stopped, it continues from there next time. Certain app updates may force a recompile again.
3. Press Play. Settings (resolution, HD textures, music, controls) are on the start screen.

**The fan gets loud during the first couple of minutes of a game. That is normal.** The app then prepares the game's graphics (shaders) on all processor cores while you already play. The fan calms down once that is done. New areas can bring a short burst again.

The bottom-screen map has four colour themes. Classic is the default; the in-game menu (Back button) changes it under "Map theme".

## Controls
The app starts with these controls, laid out for the Thor. You can change them under **Settings > Controls**; **Default** there brings these back.

**The game shows Wii buttons until the [button icons](#hd-textures-and-button-icons) are installed.** "Press A" then means R2; the last column has the others.

The hints for beams and visors always name your own buttons, for example "Hold L1 and press D-pad Right to enter Scan Visor". They follow your changes in Settings > Controls.

| Button | What it does | Wii button |
|---|---|---|
| Left stick | Move | Nunchuk stick |
| Right stick | Aim and look, move the pointer in menus | Pointing the Wii Remote |
| **R2** | **Shoot, select in menus** | A |
| L2 | Lock on | Z |
| B | Jump, cancel | B |
| A | Morph Ball | C |
| X | Missile | D-pad down |
| Y | Spring Ball | |
| D-pad | Choose a beam (Prime 1 and 2) | |
| L1 + D-pad | Choose a visor | |
| R1 | Hypermode (Prime 3), + in menus | + |
| L3 (press the left stick) | - in menus | - |
| R3 (press the right stick) | Center the view, Grapple Lasso (Prime 3) | |
| Select | Map | 1 |
| Start | Menu, hint | 2 |
| Back | The app's own menu: map theme, exit and more | |

| D-pad | Up | Right | Down | Left |
|---|---|---|---|---|
| Prime 1 beams | Power | Wave | Ice | Plasma |
| Prime 2 beams | Power | Dark | Light | Annihilator |
| Prime 1 visors (hold L1) | Combat | Scan | Thermal | X-Ray |
| Prime 2 visors (hold L1) | Combat | Scan | Dark | Echo |
| Prime 3 visors (hold L1) | Combat | Scan | Command | X-Ray |

The Wii version's own beam and visor menus are off, because the D-pad is faster. To use them too, turn on "Enable Beam Menu" and "Enable Visor Menu" under "PrimeHack Controls" in the controller settings: hold R1 (beams, Prime 1 and 2) or L3 (visors) and point with the right stick.

## Bringing your saves
Saves from the same version of the Trilogy (NTSC-U, R3ME01) work here, whether they come from Dolphin, PrimeHack or a Wii. One save holds all three games.

1. Get one of these files and put it on your device, for example in the `Download` folder:
   - **From Dolphin or PrimeHack on a computer:** right-click the game and choose **Export Wii Save**. You get a `data.bin`.
   - **From a Wii:** copy the save to an SD card. It is the `data.bin` in the folder `R3ME`.
   - **From Dolphin or PrimeHack on Android:** use its **Export User Data**. The app takes only the Trilogy save out of the `.zip`.
   - A plain `save.bin` works too.
2. If you haven't played here yet, tap **Play** once, go on until you see the three save slots, and exit to the menu. The game makes its own save files there.
3. On the start screen, choose **Settings > Import save > Choose file** and pick the file.

If you already have progress here, the app asks before replacing it and keeps the old save: **Import save > Earlier saves** brings it back.

Save states from other emulators don't work, and neither do saves from the GameCube games, the separate Wii release of Prime 3, or PAL and Japanese discs.

"Import User Data" in the advanced settings is something else: it restores a whole backup made with Prime Recomp's own "Export User Data", and replaces your settings, textures and saves with it.

## HD textures and button icons
Both are optional, and neither comes with the app: the texture packs are other people's work, downloaded from their authors' pages.

**The game shows the original Wii button icons (Wii Remote and Nunchuk) until you install packs 1 and 2 and turn on HD textures.** From these two packs the app draws icons for your own controller (R2, L2, A, ...). They follow your button settings.

| Pack | Author | What it does | Size | Where to get it |
|---|---|---|---|---|
| 1. HD Interface Textures (v1.7, PNG) | Terg500 | Sharp HUD, menus and texts. **Needed for the button icons** | about 160 MB | [Dolphin forums][interface], first post |
| 2. PrimeHack Controller Icons | jvook | Gamepad art. **Needed for the button icons** | about 1 MB | [same thread][interface], jvook's post of 13 January 2022 |
| 3. "Another" Metroid Prime HD Texture Pack | Venomalia | Sharper world textures, a download per game | about 9 GB download, 12 GB installed | [Dolphin forums][world], first post |

[interface]: https://forums.dolphin-emu.org/Thread-metroid-prime-trilogy-hd-interface-texture-pack
[world]: https://forums.dolphin-emu.org/Thread-another-metroid-prime-1-2-3-or-trilogy-hd-texture-pack-ai

### Installing them
1. Download the packs and place them into the `Download` folder. **Don't extract them**: the app takes the `.zip` and `.7z` files as they are.
2. In the app: **Settings > Import texture packs > Choose files**, and pick them. You can pick several at once (hold the first one, tap the others). If a pack comes in parts (`.7z.001`, `.7z.002`), pick all of its parts together.
3. Wait until it says they are installed. Large packs can take a few minutes. You can use other apps meanwhile, but don't swipe this one away. The app sorts them into the right folders and turns on HD textures.
4. Delete the downloaded files. The installed textures are separate copies, so the app needs as much free space as the pack takes extracted.

The next game you start uses them. The app then also draws the icons for your buttons (a folder `0 - PrimeHackDS Button Prompts`, made from packs 1 and 2).

### If something doesn't show
- **The file picker shows an empty folder:** Android's "Downloads" shortcut can hide files in subfolders. In the picker's side menu, choose the device's own name instead, then `Download`.
- **Still Wii buttons:** packs 1 and 2 must both be installed, and **Settings > HD textures** must be on. If a game was running, close it and start it again.
- **A button you mapped as a combination** (such as L1 + Up) keeps its standard icon.
- **No HD world textures:** pack 3 needs a graphics chip that supports BC7 textures (the Thor's does).
- Leave "Prefetch Custom Textures" in the advanced settings off: pack 3 is far larger than the device's memory.

### By hand, and removing packs
The textures are in `Load/Textures/R3M`. To get there, open Android's own **Files** app, its side menu, and **Prime Recomp**. Delete a pack's folder there to remove it, or copy extracted folders into it. If a texture is in several folders, the first folder in alphabetical order wins:

```
Load/Textures/R3M/
    0EXTRA - PrimeHack Controller Button Icons/    from pack 2
    1MAIN - HD Interface Pack/                     from pack 1
    1MAIN - HD Texts/                              from pack 1
    2HD - Prime 1/  (also 2 and 3)                 from pack 3
```

Don't copy files from a PC straight into `Android/data/org.primerecomp.android`: Android then keeps the app from reading them.

## How it works
- `runner/translator/`: finds the functions of each executable (four DOLs and 165 RSO modules) and translates PowerPC to LLVM IR.
- `runner/`: the runtime (CPU state, memory access, a reference interpreter for what is not translated) and the instruction semantics as LLVM bitcode.
- `dolphin/`: PrimeHack (github.com/shiiion/dolphin, commit `53f53e0f5bad27ad62a807cb93b136d84f68777f`), changed for this project in December 2026; most changes are marked "Prime Recomp". It adds a CPU core that runs the translated code, compiled on the device with LLVM and cached, and the start screen, map and controls of the Android app. Compare the folder with that commit for the full list of changes.
- `tools/`: the PC-side prototype and test bench (a Python translator, a recorder of real function calls in Dolphin, and a replay runner that checks the translated code against them).

## Building
Built on Windows 11 with Git Bash; other systems are untested. You need Git, Python 3, Node 22 or later, Java 17 (`JAVA_HOME`), and Edge or Chrome (`PHR_BROWSER`), which draws the start screen's pictures once.
1. Clone into a short path (Windows path limits), with the submodules: `git clone --recursive <this repository> C:/pr`
2. Put the tools into `dl/` (or a folder named in `PHR_DL`):
   - `dl/android-sdk`: the Android SDK with platform 36, build tools 36.0.0, CMake 3.31.6 and NDK 29.0.14206865
   - `dl/llvm`: LLVM 23.1.7 for Windows; `dl/llvm-project-23.1.7.src.tar.xz`: its source. Both are from the official LLVM release.
3. `runner/build_llvm_android.sh` builds LLVM for ARM64 Android into `dl/llvm-android`.
4. `PHR_ONLINE=1 tools/android_build.sh` makes the debug APK, `PHR_ONLINE=1 tools/android_build.sh :app:assembleRelease` the release APK (unsigned: sign it with your own key and `apksigner`). `PHR_ONLINE=1` lets Gradle download what it needs; leave it out afterwards.

The released app also holds `Sys/PrimeRecomp/mp1_listgen.txt`, `mp2_listgen.txt` and `mp3_listgen.txt`: lists of the engine's graphics settings, which prepare shaders ahead of time. They were measured from the running games and are not in this repository. Without them the app works, but shaders are made while you play, so there are more short hitches in new places. `tools/shaders/` holds the scripts that made them.

Those scripts, the ones in `tools/harness/` and `tools/recomp/`, and the PC test programs in `runner/` are the author's own workbench: some have fixed paths (`C:/phr`) or need files made from a disc. Comments that name `notes/` mean development notes that are not published.

## Credits
- **PrimeHack** by shiiion and contributors, and the **Dolphin** emulator by the Dolphin team, which this is built on.
- The **Retro Modding Wiki**, for its documentation of the Prime file formats, which the map relies on.
- **Terg500**, **jvook** and **Venomalia** for the texture packs above. They are not included.
- Written with [Claude Code](https://claude.com/claude-code), Anthropic's AI coding assistant, directed and tested on the device by linkfromhyrule.

## License
GPL version 2 or later, like Dolphin and PrimeHack (see `LICENSE`). The app also contains LLVM (Apache License 2.0 with LLVM Exceptions) and the Oxanium font (SIL Open Font License 1.1); their license texts are in `licenses/` and in the app under About > Licenses.
