# HEAVY TUNE Motion Blur v1.0.7 — Test Protocol (run on the user's PC)

This document is for the user to run on their own PC (OBS Studio 33.0.3,
1080p60, RTX 4070 Ti). No part of this protocol was run on the build VM —
there is no OBS there, except the headless CI smoke test (see the build
report): portable OBS 33.0.3 on a Windows runner, media source + color
source, ~25 s recording, log + non-black frame checks. That smoke test
is the strongest check runnable without the user's machine; everything
below is still **to be measured** on real footage, not claimed.

v1.0.7 is the v1.0.6 code with one CI-only fix: the headless smoke-test
job now runs even when the Ubuntu package step fails (the 1.0.6 run
skipped the smoke test because the Ubuntu failure failed the whole
build job it depends on). No shader or C++ changes in v1.0.7.

v1.0.6 fixes the 8 items from the independent review of v1.0.5, plus the
black screen reported on the user's machine (filter enabled → picture
black immediately, on a video source):

- draw_pass() disables blending + clears the target and returns true
  only if a shader pass actually executed (a technique that never ran
  used to leave a black/empty texrender that was drawn as a frame).
- Exactly one screen draw per frame: end() is no longer called on any
  path that draws processed output (it double-composited
  semi-transparent sources). Every failure falls through to a safety
  net that draws the captured raw frame once.
- First-frame history is substituted with the current frame explicitly
  (the old NULL check could not detect an unwritten texture object),
  so the blur trail can never sample black on frame 1.
- GPU timers are optional and no longer gate the flow pipeline.
- Transparent pixels carry no flow (alpha-weighted luma, flow alpha
  channel, Dilate skips transparent pixels); the fallback no longer
  interpolates alpha.
- "flow pipeline initialized" is labelled init-only; a one-time
  runtime log fires when flow first completes a frame.
- The param checker now strips // and /* */ comments before both
  checks; the PR workflow runs the checker like the push workflow.

Run in this order: §0 → §1–§9 → §10–§11 → §12 (deliberate failure
LAST). The old order ("§0 and §10 first") contradicted §10's own text
("do it AFTER §0–§9 pass") and is fixed here.

## 0. Setup + compile acceptance (the gate — do this first)

1. Close OBS completely before copying files (Windows locks the DLL
   while OBS is running — a copy made with OBS open silently leaves
   the OLD DLL in place). Check there is only ONE copy of the plugin
   in total: either `%ProgramData%\obs-studio\plugins\
   heavy-tune-motion-blur\` or `%APPDATA%\obs-studio\plugins\
   heavy-tune-motion-blur\`, not both. Replace the plugin folder with
   the v1.0.7 DLL zip contents (do NOT delete your existing plugin
   backup; install into a copy or keep the old folder aside).
2. Open OBS, add the filter **实时动态模糊** to a 1080p60 gameplay source.
3. Open the OBS log (`%APPDATA%\obs-studio\logs\`) after starting OBS and
   confirm these lines exist:
   - `[heavy-tune-motion-blur] loaded v1.0.7`
   - `[heavy-tune-motion-blur] effect loaded: motion-blur.effect`
   - `[heavy-tune-motion-blur] created: flow pipeline initialized ...`
     (v1.0.7 rewords this: "initialized", NOT "available" — the init
     line alone is not proof the flow works.)
   - There must be NO `error X3004`, NO `undeclared identifier`, NO
     `effect parameter missing` warning and NO `flow pipeline DISABLED`
     warning. All six techniques (Gray, LK, Dilate, CutScore, Blur,
     Fallback) compile only if none of those lines appear — the log is
     the only proof; the CI build compiles C++ only and never proves
     the shaders compile.
   - **v1.0.7 gate, specific to this release:** the log must NOT contain
     `draw_pass: technique` (a technique executed zero passes) and must
     NOT contain `render pass failed`. If either appears, the release
     has failed its gate even if the picture looks fine — send the log.
   - If any of those error lines appear, stop and send the log lines —
     the release has failed its gate.
4. Play moving footage for a few seconds, then check the log again for
   the one-time runtime line:
   - `[heavy-tune-motion-blur] flow first completed a frame ...`
   This is the runtime proof the LK pipeline actually ran. The init
   line in step 3 cannot prove it.
5. Set: Blur Amount 0.65, Shutter 180, Motion Threshold 1.0 px/frame,
   Sampling Quality Medium (8 taps), Only-when-moving ON, Debug view Off.
6. Enable/disable check: with the filter enabled the picture is normal
   (original + blur on moving parts). Click the eye icon to disable the
   filter — the picture must stay normal. Re-enable — normal again.
   **Pass:** picture normal in all three states, no black frame at any
   point. **Fail:** any black screen, freeze, or missing picture.
7. Media source, first frame (the reported black-screen case — the
   most important check in this release):
   - Add a media source playing a video file (looping), or use the
     video source the black screen was seen on. Without the filter the
     video shows fine.
   - With the video playing, enable the filter **实时动态模糊** on it.
   - **Pass:** the picture stays visible on the VERY FIRST frame after
     enabling — never black on enable, never black at any point.
     Disable and re-enable again: still visible immediately, every time.
   - **Fail:** the picture goes black the moment the filter is enabled,
     or black on any later frame. If it fails, note the exact version
     in the log (`loaded v...`), the source type, and send the log
     lines: `effect unavailable`, `render pass failed`, `texrender_cur
     begin failed`, `draw_pass: technique`, `flow first completed a
     frame` (present or absent). Those lines distinguish the failure
     modes: missing effect / failed render pass / failed capture /
     zero-pass technique / flow never ran.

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
   A full-screen gray or abnormal magenta debug view 3 means the flow
   is still not running: check the log for `flow first completed a
   frame` first.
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
   (If a GPU timer failed to create, those lines simply do not appear
   — the flow still runs; note it and move on.)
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

## 10. Transparent source — the picture must stay transparent

This tests the v1.0.5 alpha fix (debug views 2 and 3 no longer force
alpha to 1.0; the blurred output and fallback already preserved it)
and the v1.0.7 alpha flow mask (transparent pixels carry no flow).

1. Add a source with transparency to the scene — e.g. a PNG image with
   a transparent background, a lower-third graphic, or a browser source
   with a transparent page — and put it over a different scene
   background so the transparent areas are visible.
2. Add the filter to that source. Set Debug view = **Off** (normal
   output). Move/animate the transparent source if possible.
3. **Pass:** the transparent regions stay transparent — you see the
   scene behind them, no black box, no opaque rectangle around the
   graphic, in normal output and in all four debug views.
   **Fail:** any black box or opaque rectangle appears where the source
   is transparent, in any debug view.
4. Also check Debug view = **Motion vectors** on the transparent
   source: moving transparent pixels show flow colors; fully
   transparent pixels show nothing (they carry no motion), never an
   opaque magenta/gray block. (v1.0.7: hidden RGB in transparent
   areas must not create false flow, and Dilate must not spread it.)

## 11. Texture-fetch failure — log-watch only (cannot be forced)

A failed capture of the input frame (`texrender_cur begin failed`)
cannot be triggered on demand from the UI, so there is no manual test
for it. It is verified by code inspection: the capture is tolerant,
and on any render failure the safety net draws the captured raw frame
once. What you can do:

1. After any long session, search the OBS log for
   `texrender_cur begin failed` and for `render pass failed`.
2. If either line EVER appears, the picture must still have been normal
   at that moment (no black frame) — the log line itself is the only
   visible trace. If you saw a black frame at the same time, report it
   with the timestamp.

## 12. Deliberate effect failure — the raw frame must survive

This tests the v1.0.4 null-effect fix (kept in v1.0.5 and v1.0.7). Do
it LAST, after §0–§11 pass, so a good install is the baseline.

1. Close OBS.
2. Go to the plugin folder
   `%APPDATA%\obs-studio\plugins\heavy-tune-motion-blur\data\`
   (or `%ProgramData%\obs-studio\plugins\heavy-tune-motion-blur\data\`
   if you installed there) and rename `motion-blur.effect` to
   `motion-blur.effect.BAK`. Do NOT delete it — you need it back.
   (Alternative failure mode, same expected result: open the file in
   Notepad, delete the first line, save.)
3. Open OBS. The filter is still on the source from §0.
4. **Expected picture:** the source shows the RAW frame normally —
   no black screen, no freeze, no missing picture. Toggle the filter
   off and on with the eye icon: picture stays normal in both states.
5. **Expected log lines** (in the new OBS log):
   - `[heavy-tune-motion-blur] failed to load motion-blur.effect`
   - `[heavy-tune-motion-blur] created: flow pipeline UNAVAILABLE ...`
   - `[heavy-tune-motion-blur] effect unavailable — showing raw frame`
     (exactly once — it must not spam every frame)
   - There must be NO crash, NO `render pass failed` spam.
   **Fail:** black screen at any point, or the `effect unavailable`
   line missing, or the line repeating every frame.
6. Restore: close OBS, rename `motion-blur.effect.BAK` back to
   `motion-blur.effect`, open OBS. The filter must work again:
   the log shows `effect loaded: motion-blur.effect` and
   `flow pipeline initialized`, and the blur is back.

## 13. What to send back

- §0 and §12: did all six techniques compile (log lines above)?
  Does the log say `flow pipeline initialized` (not `DISABLED` /
  `UNAVAILABLE` / fallback)? Did the runtime line `flow first
  completed a frame` appear? Did the deliberate-failure test show the
  raw frame?
- §0 step 7: does a video/media source stay visible from the very
  first frame after enabling the filter?
- §1: does debug view 3 show real motion vectors (not full-screen
  gray, not abnormal magenta)?
- §10: does a transparent source stay transparent in all debug views,
  with no false flow in fully transparent areas?
- Which of §1–§9 passed / failed, with screenshots of the debug views.
- The OBS log lines: `loaded v1.0.7`, `flow pipeline initialized`,
  `flow first completed a frame`, `GPU timing ...` lines, any `scene
  cut detected` lines, and any `WARNING`/`ERROR` lines from
  `[heavy-tune-motion-blur]`.
- OBS Stats numbers (rendering lag / encoding lag) and GPU memory delta.
