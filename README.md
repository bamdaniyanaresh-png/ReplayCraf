# ReplayTools (Replay Lite) - LeviLauncher native mod

Fork of [BedrockTools](https://github.com/RadiantByte/BedrockTools) (MIT, (c) RadiantByte) with an added **Replay** module.
Original LICENSE is kept. **Untested: this was written without being able to compile or run it.**

## Replay module
- **Record** button: every tick saves your position/rotation/hitbox and nearby players + mobs (30 block range, max 48, max 5 min).
- Stopping saves `replays/replay_YYYYMMDD_HHMMSS.btr` next to the mod's config file.
- **Play** button: loads the newest replay and draws it over the live world as ghost hitboxes
  (green = you, cyan = players, orange = mobs, white line = look direction, yellow = your path).
- **Restart** button restarts playback. Module settings: speed (`m_timeScale`), loop, trail, show others, range.

### Not possible with this approach
No packet/world replay, no free camera replay, no real skins/models (needs new game-binary signatures + hooks).

## Build
1. Edit `include/bedrocktools/Version.hpp` (Author) and `lip.toml` (`id` = github.com/YOU/REPO).
2. Push to GitHub; Actions (`.github/workflows/build.yml`) builds `ReplayTools.mcmod` (xmake + NDK r28c).
   Locally: `xmake f -p android -a arm64-v8a --ndk=... -m release && xmake && python scripts/package_mcmod.py ...` (see build.yml).
3. Tag `v0.1.0`, release with `ReplayTools.mcmod` attached.

## Updating per game version
Signatures live in `include/bedrocktools/memory/Signatures.hpp`; offsets in `Offsets.hpp`. Replay uses:
TessellatorBegin/Color/Vertex, MeshHelpersRenderMeshImmediately2, ActorIsPlayer, plus Actor/AABB/rotation offsets.
