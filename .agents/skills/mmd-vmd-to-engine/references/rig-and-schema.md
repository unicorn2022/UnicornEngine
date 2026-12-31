# Rig Invariants, `.uscene` Schema & Runtime Notes

Technical reference for [SKILL.md](../SKILL.md).

## 1. Coordinate & Scale Conversions

- **MMD (left-handed Y-up) -> glTF (right-handed Y-up)** (`import_vmd_to_gltf.py`):
  - `MMD_SCALE = 0.08`
  - `pos_gltf = (+px, +py, -pz) * 0.08`
  - `q_gltf_world_delta = (-qx, -qy, +qz, +qw)`
- **glTF -> UnicornEngine** (`AssetImporter.cpp`):
  - `(x_g, y_g, z_g) -> (X_ue = -z_g * 100, Y_ue = +x_g * 100, Z_ue = +y_g * 100)`

## 2. `LuoTianyi.gltf` Rig Invariants

- Y-up meters, rest floor `Y = 0.000 m`, height `1.672 m`, faces `+Z`, Left is
  `+X`, Right is `-X`.
- **Skinned vs. mirror leg bones**: Skinned bones are `左足D / 左ひざD / 左足首D / 左足先EX`
  (and Right). `import_vmd_to_gltf.py` writes identical transforms to both `*D`
  and non-weighted mirror bones (`左足 / 左ひざ / 左足首`, etc.).
- **`センター` rest rotation**: `センター` has a 180° X rest rotation — always
  compute parent-child offsets via world rest deltas
  (`rest_wp[child] - rest_wp[parent]`), never raw local `rest_t`.
- **Combined root motion**: Combine `全ての親 + センター + グルーブ` and apply
  uniform auto-centering offset to both root and foot IKs so zero foot sliding
  is introduced.
- **Forearm / wrist anti-twist**: Fold wrist Y-twist (plus VMD `手捩` if active)
  into `手捩` and `手捩1..3` (`0.25 / 0.50 / 0.75`), clamped to `±85°`, keeping
  `手首` local-Y strictly `0.000°` to prevent candy-wrapper pinching.
- **Knee hinge constraint**: Strict 1-axis X-hinge (`+0.5°..+162.0°`,
  `Y = Z = 0.0°`) in both CCD-IK (28 iterations) and Direct-FK modes.
- **Direct-FK leg mode**: Automatically engaged when neither `左足ＩＫ` nor
  `右足ＩＫ` has active motion. Applies a 5-frame Gaussian-smoothed floor
  anti-sink lift (`raw_lift = max(0, 0.004 - minToeY, 0.035 - minAnkY)`,
  `lift = max(raw_lift, smooth_lift)`).
- **Secondary physics**: 2nd-order damped springs drive hair (`V4.LoopSwing.*`,
  `TouFa_*`), skirt, 8 `V4.Hem.*` panels, curls, ribbons, and bows at 15 fps,
  followed by error-bounded keyframe decimation.
- **MorphTarget status**: `LuoTianyi.gltf` contains 49 real MMD morph targets,
  but UnicornEngine runtime currently animates skeletal bones (including eye
  gaze) only. GPU MorphTarget / BlendShape skinning is tracked in
  `docs/开发计划/05-开发计划.md` (`M30-4 / GAP-09`).

## 3. `.uscene` Multi-Sequence JSON Pattern

```json
"SkelStateMachine": {
  "EntryState": 0,
  "FloatParams": [
    { "Name": "Song", "Value": 0.0, "MinValue": 0.0, "MaxValue": 5.0 }
  ],
  "States": [
    { "Name": "曲目名 (m:ss)", "ClipIndex": 0, "PlayRate": 1.0, "bLoop": true, "EditorPos": [140.0, 100.0] }
  ],
  "Transitions": []
}
```

```json
"AnimationSequences": [
  {
    "Name": "《曲目名》副标题",
    "BgmRelativePath": "Assets/BGM_Song.mp3",
    "Duration": 234.10,
    "PlaybackRate": 1.0,
    "bLoop": true,
    "bPlaying": true,
    "Tracks": [],
    "SkeletalTracks": [
      {
        "TargetNodeId": 15,
        "CachedNodeName": "洛天依 · 流光协奏 (演唱会舞台)",
        "bEnabled": true,
        "Sections": [
          {
            "StartTime": 0.0,
            "EndTime": 234.10,
            "ClipIndex": 0,
            "PlayRate": 1.0,
            "bLoop": true,
            "StartOffset": 0.0
          }
        ]
      }
    ]
  }
]
```

- **Chinese font glyphs**: `EditorEngine.cpp` automatically collects glyphs
  from `AnimationSequences[*].Name` at startup, so Chinese song titles render
  in ImGui without manual font-atlas edits.
- **Audio-clock lock** (`Engine.cpp:SyncSceneBGMWithSequence`): Locks visual
  animation 1:1 to the SDL2 audio clock when `abs(Seq.Duration - BgmDur) < 3.0`.
- **Mute on missing BGM** (`World.cpp:SetActiveAnimationSequence`): Setting a
  non-empty `BgmRelativePath` overrides `DefaultBgmRelativePath`; if that file
  is missing, `UEngine::UpdateSceneBGM` stops the previous track cleanly.

## 4. Windows PowerShell 5.1 & Smoke-Test Pitfalls

- Do not use `&&` / `||` in PowerShell 5.1; chain with `;` and check
  `$LASTEXITCODE`.
- Use here-string piping (`@' ... '@ | python -`) for multi-line Python
  snippets instead of nested escaped quotes in `python -c`.
- Never pipe `UnicornEditorApp.exe` stdout into `Select-String -First N`, which
  closes stdout early and kills the process before `--dump-frame` writes.
- Use `--smoke-frames 4` for fast smoke/screenshot verification.
