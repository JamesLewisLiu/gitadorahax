# gitadorahax

Windows x64 extensions for GITADORA. Use only with a compatible local installation. No game installation, player data, media, or credentials are included.

## Installation

Back up your current configuration. Extract the ZIP in the game contents directory. Add **one** of these options to the launcher, replacing any previous LayeredFS hook:

- `-k gitadorahax.dll` loads the standard build.
- `-k gitadorahax-debug.dll` adds the diagnostics window. Press the top-row **0** key to toggle it. **Save minidump** writes to `gitadorahax-debug/`. Dumps can contain private process memory. Do not post them publicly.

Both builds support the same gameplay features. A separate INI switch for debugging is not required. Restart after configuration changes. To uninstall, remove the launch option and restore your previous setup.

## Compatibility

| Windows x64 build | Features |
| --- | --- |
| FUZZ-UP 2024022000 | PREMIUM FREE, Omnimix, Playlog, one HYPER RANDOM mode |
| GALAXY WAVE 2025021201 and 2025042300 | The same features with four HYPER modes |
| GALAXY WAVE DELTA 2025122301 | Four HYPER modes, PREMIUM FREE, Playlog, Omnimix, custom charts and Subscreen SEARCH |

Regular song selection time is paused on recognized builds from the first GITADORA through DELTA. This is independent of PREMIUM FREE. Unknown or conflicting layouts may disable individual features. Check `gitadorahax.log` for details.

## Configuration

Create `gitadorahax.ini` beside the selected DLL if you want to change these defaults.

~~~ini
[premium_free]
enabled=1
max_stages=64
cycle_timer=1

[playlog]
enabled=1
~~~

**PREMIUM FREE.** Set the limit from 1 to 64 completed songs per session. The final song goes directly to settlement. Both players' stages are retained and submitted through the standard gameend request. The clock counts down to 00:30, up to 15:00 and down again. Set `cycle_timer=0` for the normal countdown. Disable conflicting external timer patches.

**Song search.** Tap SEARCH or press Ctrl+F on the DELTA song list. Search by title, artist, alias or number. Select a result to move the cursor. Esc or CLOSE cancels. The touch keyboard and results use local game fonts when available.

**Guitar and Bass.** Use the native options menu for HYPER RANDOM. On supported WAVE and DELTA builds, H.RANDOM, H.S.RANDOM, H.RANDOM+ and H.S.RANDOM+ are available. Turn off external menu patches first.

**Local packs.** Use `omnimix/<id>/` on older builds and `customs/omnimix/<id>/` on DELTA. DELTA also supports replacement charts, MASTER additions, EDIT charts and original songs in `customs/<id>/`. Use a separate save profile for replacement charts. The merged catalog is exported to mdb.xml under the pack root. The hook never installs a server plugin.

Optional launcher switches: `--layered-gitadora-disable-playlog`, `--layered-gitadora-disable-search`, `--layered-gitadora-keep-random-menu`, `--layered-gitadora-keep-select-timer`. Existing game-specific spellings remain accepted.

## Built-in Playlog recording

Both DLLs record Playlog v2 by default. To turn recording off, set `enabled=0` under `[playlog]` in `gitadorahax.ini` and restart the game. Existing files stay intact.

Recordings are saved in `playlog/` under the working directory. They can include display names, titles, personal Skill and performance history. Review files before sharing them.

The recorder writes one JSON file per song and seat. The filename contains UTC save time, music ID, title, instrument, difficulty, seat, process ID and a serial number. Use JSON fields for identification. A title may contain underscores. A missing catalog entry uses Unknown.

- `format` is `gitadorahax.playlog.v2`. Check `build`, `music_id`, optional `seq_id`, `part`, `difficulty`, and one-based `player`. DELTA option previews 6010–6013 are excluded.
- `grid` contains song tick, pulse and a measure flag. The song clock is 300 Hz. `replay.chips` contains playable runtime SQ3 events with event ID, timing, lane, identity, hold length, wail direction, line frame and sound parameters. Do not randomize the chart again. Guitar and bass use RGBYP bits 1/2/4/8/16 and OPEN = 0.
- `random_mode` and `random_name` describe the applied string instrument setting. An installed auto patch alone does not prove automated play.
- Decode `replay.frames` using `frame_fields`. Each sample contains tick, frets, pick, pads, score, combo, points, speed and judge line. Input is sampled during game processing. These are not hardware timestamps. Settings are native values specific to the recorded build.
- `notes` preserves scoring order, including multiple judgements in a frame. Negative offset_ms means FAST. Positive means SLOW. MISS has no timing offset. A null event means no unique association. Do not match by proximity. MISS reasons describe available evidence only.
- `replay.history.best_phrase` represents the historical 64-bin clear bar, not individual named phrases. Preserve 64-bit masks as decimal strings. PF clocks use 60 Hz. A missing value is distinct from zero.
- A completed result can include separate achievement and phrase record flags. DELTA can update the same file after result initialization. If the stage now belongs to a different song, the original take is retained as incomplete without that result.
- Check `complete`, `dropped`, `replay.frames_dropped`, `clock_ordered` and native counts. Limits are 65,536 judgements and 131,072 frames. No file is written before the first judgement. Abrupt termination can prevent saving. Loading and result markers are logical boundaries, not recorded durations.

## Build and test

Use Windows x64, Python 3, Meson 1.10.0, Ninja and LLVM-MinGW 20261020 UCRT x86_64 on PATH. Meson retrieves the pinned GoogleTest dependency on first configuration.

~~~powershell
meson setup build --cross-file cross-clang-mingw-64-win.ini
ninja -C build gitadorahax-both
meson test -C build --print-errorlogs
~~~

The game-free tests cover configuration, search, Playlog metadata, event association and texture packing. Native integration probes require compatible local files. A successful build cannot verify actual hardware timing.

## License

Original gitadorahax code is GPL-3.0-only. See [LICENSE](LICENSE) and [third-party notices](LICENSES/ThirdParty.txt). The [LayeredFS terms](LICENSES/LayeredFS.txt) apply to the underlying filesystem component. This is an independent project.
