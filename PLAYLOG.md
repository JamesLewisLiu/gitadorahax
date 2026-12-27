# Playlog v2

The recorder writes one JSON file per song and seat. The filename contains UTC save time, music ID, title, instrument, difficulty, seat, process ID and a serial number. Use JSON fields for identification. A title may contain underscores. A missing catalog entry uses Unknown.

- `format` is `gitadorahax.playlog.v2`. Check `build`, `music_id`, optional `seq_id`, `part`, `difficulty`, and one-based `player`. DELTA option previews 6010–6013 are excluded.
- `grid` contains song tick, pulse and a measure flag. The song clock is 300 Hz. `replay.chips` contains playable runtime SQ3 events with event ID, timing, lane, identity, hold length, wail direction, line frame and sound parameters. Do not randomize the chart again. Guitar and bass use RGBYP bits 1/2/4/8/16 and OPEN = 0.
- `random_mode` and `random_name` describe the applied string instrument setting. An installed auto patch alone does not prove automated play.
- Decode `replay.frames` using `frame_fields`. Each sample contains tick, frets, pick, pads, score, combo, points, speed and judge line. Input is sampled during game processing. These are not hardware timestamps. Settings are native values specific to the recorded build.
- `notes` preserves scoring order, including multiple judgements in a frame. Negative offset_ms means FAST. Positive means SLOW. MISS has no timing offset. A null event means no unique association. Do not match by proximity. MISS reasons describe available evidence only.
- `replay.history.best_phrase` represents the historical 64-bin clear bar, not individual named phrases. Preserve 64-bit masks as decimal strings. PF clocks use 60 Hz. A missing value is distinct from zero.
- A completed result can include separate achievement and phrase record flags. DELTA can update the same file after result initialization. If the stage now belongs to a different song, the original take is retained as incomplete without that result.
- Check `complete`, `dropped`, `replay.frames_dropped`, `clock_ordered` and native counts. Limits are 65,536 judgements and 131,072 frames. No file is written before the first judgement. Abrupt termination can prevent saving. Loading and result markers are logical boundaries, not recorded durations.
