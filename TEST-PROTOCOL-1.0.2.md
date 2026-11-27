# HEAVY TUNE Motion Blur v1.0.2 — Test Protocol (run on the user's PC)

This document is for the user to run on their own PC (OBS Studio 33.0.3,
1080p60, RTX 4070 Ti). No part of this protocol was run on the build VM —
there is no OBS there. Every result below is **to be measured**, not claimed.

## 0. Setup

1. Close OBS. Replace the plugin folder with the v1.0.2 DLL zip contents
   (do NOT delete your existing plugin backup; install into a copy or keep
   the old folder aside).
2. Open OBS, add the filter **实时动态模糊** to a 1080p60 gameplay source.
3. Open the OBS log (`%APPDATA%\obs-studio\logs\`) after starting OBS and
   confirm these lines exist:
   - `[heavy-tune-motion-blur] loaded v1.0.2`
   - `[heavy-tune-motion-blur] effect loaded: motion-blur.effect`
   - `[heavy-tune-motion-blur] created: flow pipeline available ...`
   - There must be NO `effect parameter missing` warning and NO
     `flow pipeline DISABLED` warning. If either appears, the filter is
     running the temporal-accumulation fallback, not optical flow — stop
     and report the log lines.
4. Set: Blur Amount 0.65, Shutter 180, Motion Threshold 1.0 px/frame,
   Sampling Quality Medium (8 taps), Only-when-moving ON, Debug view Off.

## 1. Original vs Motion Vectors comparison (the key check)

1. Play fast-moving footage (a game with camera pans, e.g. Valorant).
2. Set Debug view = **Original frame**. Take a screenshot (or note the look).
3. Set Debug view = **Motion vectors**. Same footage, same moment if
   possible (pause the game or use a repeatable scene).
4. **Pass:** moving objects/characters show bright colored flow
   (direction = color, speed = brightness); static background shows dark
   gray; the flow field follows the moving shapes, not random noise.
   **Fail:** the whole screen is dark gray (no flow), or everything is
   magenta (flow unreliable), or the colors do not follow the motion.
5. Switch back to Off and confirm the normal output looks like the
   original frame plus blur on moving parts only.

## 2. Fast camera pan

- Footage: continuous fast pan across a textured scene.
- Debug Motion vectors: the whole frame should show a coherent flow
  field in one direction (pan direction), roughly uniform magnitude.
- Debug Blurred output: the pan should produce directional smear along
  the pan direction.
- **Pass:** coherent direction, visible directional blur.
  **Fail:** flow is random/magenta, or no blur despite visible flow.

## 3. Moving character

- Footage: a character running across a static background.
- Debug Motion vectors: the character is bright/colored, the background
  is dark gray.
- Debug Frame difference: the character's outline is bright, background dark.
- **Pass:** blur follows only the character (trail behind it), background
  stays sharp.
  **Fail:** background also blurs, or the character stays sharp while
  the background blurs.

## 4. Moving object

- Footage: a fast-moving object (ball, vehicle) against a static scene.
- Same observations as §3. Additionally check the trail extends slightly
  past the object's edge (dilation) — the blur should not be clipped
  exactly at the silhouette.
- **Pass:** directional trail behind the object, sharp background.

## 5. Static background

- Footage: static scene / paused game with only a HUD or text on screen.
- Debug Motion vectors: almost entirely dark gray.
- Debug Blurred output: identical to the original frame (no blur, no
  ghosting on text/UI).
- **Pass:** no visible change, no shimmer on static text.
  **Fail:** static text smears or shimmers.

## 6. Scene cuts

- Footage: hard cuts between two different scenes (edit a video with
  cuts, or switch scenes in OBS).
- **Pass:** no ghost/double-image on the cut frame or the frame after;
  the OBS log shows `scene cut detected (score ...), history reset
  queued for next frame`.
- **Fail:** a visible ghost of the previous scene for more than 1 frame
  after the cut.

## 7. Shutter verification (90 vs 360)

- Same motion (repeatable footage, e.g. a looping pan or a recorded clip).
- Shutter 90, Debug = Blurred output: measure the blur trail length
  (in pixels, on screen, along the motion direction).
- Shutter 360, same footage: measure again.
- **Pass:** the 360 trail is ~4x the 90 trail
  (blur length = |flow| x angle / 360, so 360/90 = 4x).
  **Fail:** no measurable change, or the ratio is far from 4x.

## 8. Static protection vs slow motion

- Footage: very slow camera drift or a slowly walking character.
- Motion Threshold 1.0 (default): slow motion must still blur.
- Raise Motion Threshold to 4.0: the slow motion should now stay sharp
  (protected), while fast motion still blurs.
- Debug Motion vectors at threshold 4.0: the slow-moving pixels must
  show dark gray (protected), fast-moving pixels bright.
- **Pass:** threshold actually separates slow from fast motion.
  **Fail:** slow motion is suppressed at 1.0, or threshold changes
  nothing.

## 9. Performance (1080p60) — report, do not guess

1. Run the game + filter for 10 minutes at 1080p60, Debug view Off.
2. In the OBS log, find the lines starting
   `[heavy-tune-motion-blur] GPU timing 1920x1080: flow P50 ... P95 ...
   | blur P50 ... P95 ...` (logged every 600 frames = every 10 s).
   Copy the last few lines — those are the measured GPU times.
3. OBS Stats (View -> Stats): note **Frames missed due to rendering
   lag** and **Frames skipped due to encoding lag** before and after the
   10-minute run.
4. Task Manager -> Performance -> GPU: note GPU memory used by OBS
   before and after (the filter adds a few tens of MB of textures).
5. 2-hour stability: leave the filter running for 2 hours of normal
   use. **Pass:** no OBS crash, no growing lag, no log spam of
   `render pass failed`.
6. Latency: duplicate the source (one with the filter, one without),
   play them side by side. **Pass:** no visible 1-frame delay between
   the two — motion starts at the same moment on both.
   (The flow is backward flow, designed for zero added latency.)

## 10. What to send back

- Which of §1–§9 passed / failed, with screenshots of the debug views.
- The OBS log lines: `loaded v1.0.2`, `flow pipeline available`,
  `GPU timing ...` lines, any `scene cut detected` lines, and any
  `WARNING`/`ERROR` lines from `[heavy-tune-motion-blur]`.
- OBS Stats numbers (rendering lag / encoding lag) and GPU memory delta.
