---
name: mmd-vmd-to-engine
description: >-
  Use this skill when auditing, converting, retargeting, or adding MMD (`.vmd`)
  dance motions and matching BGM audio tracks into UnicornEngine multi-clip
  glTF assets and `.uscene` selectable animation sequences (e.g., `LuoTianyiDate`).
---

# MMD `.vmd` to UnicornEngine Workflow

End-to-end procedure for strictly auditing, converting, audio-aligning,
rendering-verifying, and committing MMD `.vmd` dance motions into UnicornEngine
multi-clip glTF animations with per-sequence BGM playback.

For coordinate math, rig invariants, `.uscene` JSON schema, and runtime edge
cases, read [rig-and-schema.md](./references/rig-and-schema.md).

## Prerequisites & Tooling

- Converter & auditor: [import_vmd_to_gltf.py](../../../scripts/tools/import_vmd_to_gltf.py)
- Shader contract gate: [check_shader_contracts.py](../../../scripts/tools/check_shader_contracts.py)
- Media tools: `ffmpeg` and `ffprobe` on `PATH`
- Engine executable: `build-vs\bin\RelWithDebInfo\UnicornEditorApp.exe`
- Always extract archives, cache working VMDs, and write preview PNGs under the
  conversation scratch directory — **never** inside the repo.

## Stage 1 — Archive Extraction & Pre-Flight Audit (Mandatory Gate)

1. **Extract safely with encoding fallback** into a scratch directory. Legacy
   MMD archives frequently use `cp932` / `shift_jis` / `gb18030` filenames; try
   decoding non-UTF-8 zip entries in order: `utf-8` -> `gb18030` -> `cp932` ->
   `shift_jis`.
2. **Read `readme.txt` first** before choosing a `.vmd` variant:
   - Record exact authors, original video/song IDs, and redistribution rules.
   - Prefer `for Tda-type` or `foot-IK's Turn made to 0` variants over
     model-specific male/Genshin rigs or `original` files that break ankles.
   - Note any audio start-frame offset (e.g., `62フレーム目から音が始まります`
     = `2.067s` at 30 fps).
3. **Audit every candidate `.vmd` before baking**:
   ```powershell
   python scripts/tools/import_vmd_to_gltf.py --audit-only --clip "<Name>=<vmd_path>"
   ```
4. **Apply strict acceptance / rejection criteria**:
   - **Pass (CCD-IK Leg Mode)**: `0` missing body/limb bones (ignore costume
     accessories), `15–16/16` core bones, active `左足ＩＫ` / `右足ＩＫ` grounded
     near `Y ≈ 0.00m`, and `IK med <= 15mm` during conversion.
   - **Pass (Direct-FK Leg Mode)**: MotionBuilder-baked VMDs with no active
     `足ＩＫ` must have active `左足/左ひざ/右足/右ひざ` + `グルーブ`/`センター`,
     `12/12` upper/arm core bones, `0` missing body bones, and grounded
     `medLowToeY ≈ 0.01–0.03m`.
   - **Eye gaze**: Prefer motions with active `両目`/`左目`/`右目` keys.
   - **Reject & report honestly**: Prop-only or camera-only VMDs, tall-male-rig
     distortions (`IK med > 15mm`, stiff narrow/crossed legs), elevated platform
     offsets (`minToeY >> 0`), or severe duration mismatch vs. bundled audio.
   - **Honesty reminder**: UnicornEngine currently drives skeletal bones
     (including eye gaze `両目/左目/右目`) only; GPU MorphTarget / BlendShape
     facial playback is tracked in `docs/开发计划/05-开发计划.md` (`M30-4` /
     `GAP-09`) and is not yet active at runtime.

## Stage 2 — Multi-Clip glTF Baking & Visual Pose Verification

1. Copy all vetted `.vmd` files to stable ASCII paths in the scratch directory.
2. Bake all kept clips together into the target character glTF (repeatable
   `--clip`):
   ```powershell
   python scripts/tools/import_vmd_to_gltf.py `
     --clip "ClipA=$s\clip_a.vmd" `
     --clip "ClipB=$s\clip_b.vmd" `
     --preview "$s\verify_preview.png"
   ```
   - Optional decimation flags (use if `.bin` approaches GitHub limits):
     `--core-pos-tol 0.0025 --core-rot-tol 0.75 --sec-pos-tol 0.0050 --sec-rot-tol 2.20`
   - **Binary size guardrail**: `LuoTianyi.bin` non-animation base is
     `36.57 MB`. GitHub warns at `50 MB` and hard-rejects at `100 MB`.
3. Confirm CLI output reports **`STATUS: PASS`** and for every clip:
   - `nan=0`, `flip=0`, `wy=0.000°`, `kyz=0.000°`
   - Grounded `minAnkY` / `minToeY` with no floating or deep floor penetration.
4. **Mandatory visual gate**: Inspect `verify_preview.png` using `read_file`
   before editing any `.uscene`. Drop any clip whose legs, knees, feet, or arms
   look awkward or twisted.

## Stage 3 — BGM Acquisition, Onset Alignment & Audio-Clock Lock

1. Prefer bundled `.wav`/`.mp3` audio if its duration matches the VMD.
2. Otherwise, source a matching public upload (e.g., Bilibili DASH `dash.audio`
   highest bandwidth via public `playurl` with `Referer: https://www.bilibili.com/`).
   Never bypass logins, paywalls, extraction codes, or CAPTCHAs.
3. **Measure onset timing**: Decode the first 8 seconds to a temp mono WAV and
   scan 50 ms RMS windows to find the first beat:
   - Compare measured onset against the `readme.txt` start frame
     (`frame / 30.0` s).
   - If audio starts immediately (`< 0.5s`) while the VMD expects lead-in
     silence (e.g. `2.067s`), prepend `-af "adelay=<ms>|<ms>"` during conversion.
   - If the official MV upload already contains the matching lead-in silence
     (within `~0.4s`), do not double-pad.
4. Convert to 192 kbps stereo MP3 in
   `Content/Scenes/<Scene>/Assets/BGM_<Song>.mp3`:
   ```powershell
   ffmpeg -y -i $in -vn -c:a libmp3lame -b:a 192k $out
   ffprobe -v error -show_entries format=duration -of default=nw=1:nk=1 $out
   ```
5. Ensure `abs(Seq.Duration - BgmDur) < 3.0` so
   `UEngine::SyncSceneBGMWithSequence` locks animation 1:1 to the SDL2 audio
   clock.

## Stage 4 — Scene & Credits Wiring

1. Edit `Content/Scenes/<Scene>/<Scene>.uscene` (see schema in
   [rig-and-schema.md](./references/rig-and-schema.md)):
   - Update `SkelStateMachine.FloatParams[0].MaxValue` and append the new state
     in `SkelStateMachine.States`.
   - Append the sequence object to `AnimationSequences` with exact `ClipIndex`,
     `BgmRelativePath`, `Duration`, and `Sections[0].EndTime`.
   - Always keep `BgmRelativePath` **non-empty** (even as a reserved path when
     BGM is missing) so switching to that song mutes the previous track instead
     of falling back to `DefaultBgmRelativePath`.
2. Update `Content/Scenes/<Scene>/CREDITS.md` with exact authors, source URLs,
   bone/IK/eye/morph audit stats, and BGM source + onset alignment notes.

## Stage 5 — Verification Gate

1. Verify every sequence's BGM MP3 exists on disk and satisfies
   `abs(Seq.Duration - BgmDur) < 3.0`.
2. Run the shader contract gate:
   ```powershell
   python scripts/tools/check_shader_contracts.py
   ```
   Confirm `0 violations`.
3. Run live Vulkan smoke + frame dump (do **not** pipe stdout to
   `Select-String -First`, or the process terminates before writing the PNG):
   ```powershell
   $env:UNICORN_SYNC_VALIDATION = "1"
   build-vs\bin\RelWithDebInfo\UnicornEditorApp.exe `
     --scene Content\Scenes\<Scene>\<Scene>.uscene `
     --play-sequence --smoke-frames 4 --width 1280 --height 720 `
     --dump-frame "$s\editor_frame.png"
   ```
   Confirm exit code `0`, `序列=N`, `ValidationErrors=0`, and visually inspect
   `editor_frame.png` via `read_file`.

## Stage 6 — Submodule-First Git Commit & Push

1. Check `git -C Content/Scenes status --short` and `git status --short`. Never
   stage `Cache/`, `*.uasset`, `build/`, `build-vs/`, or scratch files.
2. Commit and push `Content/Scenes` first (`feat(<Scene>): ...`). Note: if
   `Content/Scenes` is on detached HEAD at a parent commit, check `show-ref`
   and align local `main` before pushing.
3. Stage the updated `Content/Scenes` pointer plus any script/doc edits in the
   main repository, commit (`feat(Import): ...` or `chore(Scene): ...`), and
   push to `origin main`.
