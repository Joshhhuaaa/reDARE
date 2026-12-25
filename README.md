# ![reDARE](icon.ico) reDARE
A sound editor for Splinter Cell's DARE audio engine. It opens the game's DARE audio containers (`MAPS.SM0` / `MAPS.LM0`) and the `.uax` packages that name their sounds, so you can browse, play and extract them, and build or edit sound banks for custom maps.

reDARE was designed to be used with the Enhanced patches for these games, and comes included with the Unreal Editor in [Enhanced SC](https://github.com/Joshhhuaaa/EnhancedSC) and [Enhanced SCCT](https://github.com/Joshhhuaaa/EnhancedSCCT).

## Installation
- Place `reDARE.exe` in the game's `System` folder, next to the game's executable.
- The Sound Editor button in the Unreal Editor toolbar opens reDARE, or brings it to the front if it's already running.
- Settings and window layout are saved in `reDARE.ini`, next to the exe.

reDARE detects the game from the executable next to it and finds that game's sounds on its own:

| Executable           | Game             | Sounds Folder                                 |
|----------------------|------------------|-----------------------------------------------|
| `SplinterCell.exe`   | Splinter Cell    | `..\Sounds`                                   |
| `SplinterCell2.exe`  | Pandora Tomorrow | `..\Data\Sounds`                              |
| `SplinterCell3.exe`  | Chaos Theory     | `..\Data\Sounds`, or `System\dynamic-pc.umd`  |

> [!NOTE]
> Only the detected game's sound banks can be edited. Containers from other games and platforms open as read-only.

## Browsing
Open a container, a folder of containers, or a project from the `File` menu. The tree lists each container's sound maps, packages, events and resources, and the Properties panel shows the settings of whatever is selected.

- Play any sample, sequence or MultiTrack from the list. Looping sounds play from their own loop point.
- Extract the selection to `.wav` files with `File` > `Extract Selection`, or choose a folder first with `Extract Selection To...`.
- Go to `View` and choose `Graph` to see how an event's resources connect to each other.

reDARE can read containers from these releases:

| Game             | Platforms                                                     |
|------------------|---------------------------------------------------------------|
| Splinter Cell    | PC, Xbox, GameCube, PlayStation 2, PlayStation 3              |
| Pandora Tomorrow | PC, Xbox, GameCube, PlayStation 2, PlayStation 3              |
| Chaos Theory     | PC, Xbox, GameCube, 3DS, PlayStation 3                        |
| Double Agent     | PC, Xbox, Xbox 360, GameCube, Wii, PlayStation 3              |
| Essentials       | PSP                                                           |

> [!NOTE]
> Some formats (Ogg Vorbis, XMA, ATRAC3 and the Nintendo codecs) are extracted as-is rather than decoded.

## Editing
Edits are made in a project (`.redare`), which holds your changes along with a copy of the container it started from. To start one, go to `File` > `Make Project` and choose the whole container or only the sound maps you need. To start a custom map's sound banks from scratch, choose `File` > `New Map Container...` instead.

- Every edit applies immediately and can be undone with <kbd>Ctrl</kbd> + <kbd>Z</kbd>.
- Import samples from `.wav` files, or replace a sample's audio while keeping its settings.
- Create sound maps, packages, events, and Random, Sequence and Switch resources.
- Import events, packages or whole sound maps from another container.
- Create ambiance themes for a custom map from your own music tracks, along with their volume cues.
- Add and name dialogue lines, and assign lipsync.

When you're done, go to `File` > `Export...` to write the container. reDARE checks the new container once it's written and reports any problems in the log.

### Saving and Backups
- Projects (`.redare`) hold your edits and a copy of the container they started from.
- Exporting only replaces the target container once the new file is complete, so a failed export never leaves a broken container behind.
- `.uax` packages are edited in place. The first time reDARE edits a package, it saves the original as a `.bak`. Subsequent saves don't make another backup.

> [!WARNING]
> The Unreal Editor keeps any package it has loaded in memory. Restart the editor after reDARE changes a `.uax` it has open.

## Building
- Requires Visual Studio 2026 (toolset v145). Open `reDARE.slnx`.
- Requires Dear ImGui 1.93.0 in `..\imgui`, or set `ImGuiDir` in `Directory.Build.local.props`.
- `reDARE` builds `reDARE.exe`, the editor. `reDARE-cli` builds `reDARE-cli.exe`, a command-line tool for development and testing. It isn't part of the release.

## License
reDARE is released under the MIT License, see [LICENSE.md](LICENSE.md). Third-party components and their licenses are listed in [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).
