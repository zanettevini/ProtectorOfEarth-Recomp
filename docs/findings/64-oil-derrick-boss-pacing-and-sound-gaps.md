# 64. The Oil Derrick boss: 60/30 fps switching back and forth, and the sound's gaps

What was seen (the maintainer, Windows, 2026-12-19): frame drops in the
boss fight of Oil Derrick (level 44), and crackling, slowed-down sound
when the frame rate drops.

## 1. What the log shows

The level's summary: 2 min 42 s, 35.5 frames/s on average, game speed
98%, 30 s under full speed, and 60 fps fell back to 30 fourteen times
(122 s at 30). The `[60fps]` lines alternate: "39.5 to 53.4 VBlanks per
second (game thread 100% busy): 30 fps" then, 2 s later, "game thread
32-39% busy at 30 fps for 2 s: 60 fps again". The `[vif1-async]` lines of
the same stretch: the EE waited for the VIF1 worker 54 to 273 times per 600
transfers, 5 to 10 ms each.

- At 30 fps the EE thread is about a third busy, so the early-resume rule
  (findings/61: 60 fps needs at most twice the work) predicted room for
  60. It was wrong here: at 60 fps the EE thread waits on the VIF1 worker
  (the VU1 programs and the GS packets of a scene full of effects), so the
  limit is that thread, which the EE's busy share does not measure.
- Each try at 60 cost about a second of slow motion before falling back
  (3 slow windows of 4), the PS2 clock fell behind real time, and the
  sound ran dry.
- `[spu2]`: the host waited for 42,871 frames before the fight and 116,937
  after it, about 1.5 s of gaps in 2 minutes.

## 2. The switching (frame_pace_rule.h)

When 60 fps falls back again within 10 s of an early resume, the early
resume failed: from then on a hold ends only when its time is up (4, 8,
16, 30 s), until 60 fps has run 30 s without slowing down. The fight would
switch about 5 times in its 2 min 42 s instead of 14. Test:
`FramePaceRule.FailedEarlyResumeWaitsForTheHold`.

## 3. The sound (src/audio/spu2_device.cpp)

- The rate control played the samples up to 10% slower when the queue ran
  low: in a slow stretch the sound was audibly slower and lower. Now at
  most 2% (about a third of a semitone).
- The queue the host keeps is 80 ms instead of 50 ms, to ride out short
  stalls.
- An underrun switched from sound to zeros at once and back at once; the
  steps were the crackling. The last frame now fades to silence over 2 ms,
  and the sound fades back in over 2 ms after the refill.
- Not done: a pitch-keeping time stretch. When the game runs slower than
  real time for longer than the queue lasts, the sound still breaks up,
  now without clicks; the fix for that is the game keeping full speed
  (s.2, s.4).

## 4. Open

- The VIF1 worker's work in this fight is not profiled yet. The profiler
  (`BEN10_PROFILE`, "Profiler" in the launcher's Experimental tab) now
  samples the game thread and the VIF1 worker by default
  (`logs/profile-GameThread.txt`, `logs/profile-VIF1Worker.txt`).
- Not run on Windows yet; the boss fight was not replayed here (no save
  there).
