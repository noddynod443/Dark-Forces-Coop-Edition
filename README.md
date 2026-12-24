# Star Wars: Dark Forces — Co-op Edition

**Created and developed by Noddynod443. Powered by The Force Engine.**

An unofficial, noncommercial Windows modification for Star Wars: Dark Forces. This repository contains the corresponding source for **v0.2.0 Public Beta**, multiplayer protocol **35**.

## Features

- Play all 14 original campaign missions with 2–8 players, with shared objectives, cooperative extraction and checkpoint support.
- Host Deathmatch, Team Deathmatch and Capture the Plans with up to 32 participants, including host-controlled bots.
- Host in-game or run a Windows dedicated server. Players can join directly or use LAN discovery.
- Use your own original CD/DOS or Remaster game data. Mixed-edition multiplayer is supported.

## Play and community

Playable Windows packages are distributed through **ModDB**. Extract the Windows package, run `DarkForcesCoop.exe`, then use **Settings → Browse** to select your installed game-data folder.

- [Discord](https://discord.gg/K3snhRaCHU)
- [Release trailer](https://youtu.be/ExpNyxL4Hnc)

## Build on Windows

1. Install Python 3.11 or newer and the MSYS2 MinGW x64 toolchain. The release used GCC 13.2.0.
2. Build or install the static MinGW x64 packages for libogg 1.3.6, libtheora 1.2.0 and libvorbis 1.3.7. The corresponding MSYS2 source recipes and notices are in [third-party/remaster-codecs](third-party/remaster-codecs). Point the build command at the prefix containing their `include` and `lib` directories.
3. Run from the repository root.

~~~powershell
python -B tools/build_mingw.py --source engine --out build --jobs 6 --remaster-codecs "D:\Toolchains\codec-prefix"
~~~

The build produces `build/DarkForcesCoop.exe`. To run it, use the runtime layout from the matching Windows package, including the SDL libraries and resource folders. See [BUILD.txt](BUILD.txt) for the exact upstream and project revisions.

## Source correspondence

The `v0.2.0` Git tag contains the released source and build materials. The Windows executable has SHA-256 `021b140a70df3861ffc8d6a36f1e382490d8a2e0bbf52c736baec4b46ebda84a`. The corresponding source ZIP used for this import has SHA-256 `877df7305421a578c48000540cc9b7cbb664fd46da5517df38ddfde6b848c948`.

## Licensing

The engine and co-op code are distributed under the [GNU General Public License](LICENSE), as specified in their source notices. See [The Force Engine credits](engine/TheForceEngine/Documentation/markdown/Credits.md) and the bundled dependency notices for upstream and third-party attribution. Original game assets are supplied by the player. Star Wars and Dark Forces are the property of their respective rights holders. This fan modification is independent of the original developers and publishers.
