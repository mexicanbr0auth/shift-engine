# Android Touch HUD

## Audit baseline

The redesign starts from `862a22bc` (`feat(android): restyle touch HUD for mobile layout`), which introduced the first neon layout. The original implementation before that experiment is available at `636168da` and in the parent history. The user-provided capture after `862a22bc` showed opaque, block-like controls, a toolbar too low on the screen, and side buttons crowding the speedometer.

Input is handled by `TouchControls` in `apps/carview/touch_controls.{h,cpp}` from SDL finger down/motion/up/cancel events. Fingers retain both SDL touch ID and finger ID; `recompute_output` combines simultaneous steering, throttle, brake, handbrake, clutch, and look-back roles. Coordinates are normalized to the physical viewport. `TouchHudViewport` maps drawing through the HUD scale/origin so rendering and hit regions share the same layout. Focus/background cleanup is performed by the existing app lifecycle path.

`build_overlay` appends shapes and text to the existing `ui::List`; the renderer submits that list through the existing UI pass. Rounded rectangles and outlines use the UI SDF primitives. The game HUD, including the speedometer and tachometer, is rendered separately by `build_drive_hud` from `DriveHud` values sourced from gameplay state. The Android controls do not duplicate or fabricate vehicle telemetry.

## Changes in this revision

- Removes the distressed texture overlay that was drawn as an unclipped rectangle over rounded buttons.
- Uses a translucent dark base, thin purple/cyan borders, and white labels. No blur, texture loading, or extra render pass is introduced.
- Moves the six action buttons into the upper band and keeps the existing action handlers and hit testing.
- Uses round steering/brake/handbrake controls and a tall accelerator with a proportional input fill.
- Gives LOOK/CAM near-circular hit regions left of the tachometer, with a gap from the tachometer safe rectangle.
- Adds a compact FPS/derived frame-time panel using the engine's live frame statistics.
- Adds a launcher section named Touch HUD with persisted Ultra Minimal, Neon, Classic, Performance, and Custom presets; primary/secondary color choices; size and opacity controls; FPS panel and glow toggles; and a restore-defaults action. The in-game settings page reads the same settings token path.
- Android defaults to **Ultra Minimal** (`minimal`/`ultra-minimal` token): large ghost steering circles, tall ghost accelerator, round brake/handbrake, pause and a `...` toggle only. Secondary actions (steer mode, rewind, radio, map, reset, photo, camera, car reset, look-back) live in a 3x3 tray opened by `...`; tray hitboxes are inert while closed. The FPS readout is a compact status dot plus `NN FPS`, without frametime text. Other presets keep the previous top action bar and FPS/frametime panel.
- Pressed controls shrink visually to 96% while their touch hit areas remain fixed, so feedback never delays commands or changes input reach.

## Validation status

Automated geometry coverage includes 2400x1080, 1920x1080, 1600x720, 1280x720, and 2048x1536, safe insets, hit testing, color parsing, and settings persistence. The physical device screenshot and GPU/frame-time measurements remain device-only validation. A free-drag layout editor and per-control persisted positions are not yet implemented; the current launcher exposes responsive presets, color, size, opacity, FPS, and glow controls.
