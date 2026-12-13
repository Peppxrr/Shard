# Changelog

## 0.1.17

- Hotkeys now work in games that run as administrator, such as League of Legends and Red Dead Redemption 2, when Recording priority is on. Without it, Shard tells you when a game is out of reach of your shortcuts.
- Games made with Godot, LÖVE, FNA and RPG Maker XP/VX/VX Ace are now detected, and so is League of Legends.
- Fixed custom themes' replacement icons not appearing.
- The export finished window no longer shows a checkmark.

## 0.1.16

- Fixed games that run at a different aspect ratio than your screen (such as Counter-Strike 2 at 4:3 stretched) showing a second, stretched copy of the game in the black bars of clips.
- Fixed an app's audio moving to a different Desktop audio track mid-clip when it used more than one output device.
- Fixed minimized apps whose game capture does not work (such as Blender) recording a black or frozen picture. In auto mode, Shard now shows the desktop while such a game is minimized and returns to the game when it is restored.
- Switching back to a game whose game capture does not work now shows it right away instead of a few seconds of black, and Shard stops retrying that capture endlessly in the background.
- Games that start in the background and minimize themselves before you see them are now detected.
- Fixed Shard freezing on an endless "write EPIPE" error when the terminal or tool that started it closed.

## 0.1.15

- Much smaller download and install: the installer is about a third smaller (around 112 MB) and Shard takes about 400 MB on disk. The editor's video tools are now a lean build made for Shard, with the same export encoders, and parts of the app framework Shard never uses are no longer included.
- Exports start almost immediately and finish faster. Exporting part of a long recording no longer waits while everything before your cut is read, HEVC and AV1 clips are decoded on the GPU, and CPU (x264) exports no longer encode twice to fit the size limit.
- Shard uses much less memory while it sits in the tray: about 30 seconds after you close the window, it is fully unloaded and reopens in under a second from the tray. An open editor or unsaved settings keep it loaded, and clip saved sounds still play.
- Fixed clips of BeamNG.drive showing a mod's settings window (such as a graphics utility or CobaltEssentials) instead of the game when the mod opens its own window.
- Fixed games in secondary Steam library folders not being found.
- Recording priority now explains when hardware-accelerated GPU scheduling already gives Shard the same GPU priority.
- The capture runtime is no longer packaged twice.

## 0.1.14

- Fixed Space in the editor: it now always plays and pauses, even right after clicking a toolbar button, and can no longer reopen the clip viewer behind the editor.
- Themes can now target the full-screen editor with `data-shard-modal="editor"`.

## 0.1.13

- Fixed HDR games looking washed out or blown out in clips.
- Fixed audio from some games, such as BeamNG.drive launched through Steam, not being recorded when an App audio source is kept off Desktop audio.
- Clip audio tracks now keep their source names, so reordering audio sources no longer mislabels tracks in the editor. Clips saved before this update show generic track names.
## 0.1.12

- **Very early Linux preview.** An experimental Linux AppImage (Wayland, tested on Fedora with KDE Plasma) is now built alongside Windows. Expect bugs and missing features; see [Linux](docs/LINUX.md).
- Durations are now typed in one box: enter `30s`, `5m`, `1h 30m` or `1:30` and press Enter. Replay length, stop delay and shortcut clip lengths all use it, and the Capture page and status bar show buffered time as minutes and seconds.
- The Games page, status bar and App audio sources show each game's or app's own icon, skipping anti-cheat launchers, crash reporters and generic icons.
- Settings › Audio is much more compact: each track is a single row with its device or app, volume, on/off switch and remove button. App audio is always kept off Desktop audio, so the separate option was removed.
- Redesigned the clip saved sound settings with matching sound, file and volume rows.
- Double-click any volume slider to reset it to 100%.

## 0.1.11

- Video and separated audio now move, trim, and split together when linked. Hold Alt to edit a clip independently; trims keep the source material available so they can be adjusted again.
- Playback and exports skip unused space before and after the edited content while preserving intentional gaps inside the timeline. Preview timing, seeking, and export progress now follow the same output bounds.
- Clip previews use more of large windows while staying below the window controls. Playback speed controls are more compact and have a visible hover highlight.
- Redesigned the export result dialog with a larger rectangular layout, a draggable video thumbnail, a Library button, and clearer open, folder, delete, and error actions.
- Added optional Windows Recording priority with clearer setup, active-state feedback, and recovery after capture-core changes. Improved recording stability and diagnostics under heavy GPU load.
- Fixed clip-save feedback so accepted saves remain pending until they finish or fail, with clearer busy and error states.
- Trimmed packaged runtime files, shared FFmpeg libraries, and included only required OBS and native modules to reduce download and installed size. Added detailed package-size reporting to release builds.

## 0.1.10

- Rebuilt the editor timeline around movable clips. Drag a clip to move it, drag its white edges to trim it, and leave gaps on purpose: empty time plays and exports as black video and silence.
- Clip edges snap to other clips, the playhead, and the start of the timeline. Hold Shift while dragging to place freely.
- Audio now stays collapsed into one waveform on the video track by default, giving the player more room. Separate audio tracks from the video track's right-click menu to trim, move, split, or delete audio on its own; collapsing again keeps those edits, and **Relink audio to video** makes audio follow the video again.
- **S** splits every track at the playhead; **Shift+S** splits only the selected clip. Deleting a clip leaves its space empty until you move other clips into it.
- Each audio track has its own color, waveforms are easier to tell apart, and only the selected clip is highlighted. Separated audio that plays where there is no video shows as an "Audio only" block.
- Exports now show progress on the player itself, and a finished export opens a small dialog to open it in the Library, show it in its folder, or delete it.
- Added per-application audio isolation: an App audio source can be kept off the Desktop audio track so it is recorded only on its own track.
- Improved switching between running games: another game must keep focus for 5 seconds before capture follows it, replay history is kept across swaps, and returning to a game reuses its existing hook.
- Reworked automatic storage cleanup. Favorites, recordings, very large videos, new arrivals from the last 24 hours, and the five newest clips are kept, and large one-off overages wait for confirmation through **Clean up now** instead of deleting automatically.
- Waveforms and timeline previews load faster when reopening clips in the editor.

## 0.1.9

- Made WGC window and desktop capture request SDR-compatible surfaces on HDR displays, matching Shard's SDR recordings and avoiding the HDR capture path that can produce black video.
- Added target-monitor HDR and capture color-space details to bounded capture diagnostics, following captured windows between displays without unnecessary capture resets.
- Kept hook recovery available when the WGC fallback becomes black, stale, or unknown, while preserving healthy static fallback behavior.
- Improved update shutdown by waiting for the capture core and bundled media helpers to exit before the installer replaces runtime files. Failed or unconfirmed shutdown blocks installation with clearer diagnostics.
- Paused background work during update handoff and restored runtime services if installation preparation or installer launch fails, including capture, library, storage, hotkeys, and theme watching.

## 0.1.8

- Improved capture recovery with independent pixel checks for game capture, window capture, and the final video output, plus conservative recovery for black, stale, and frozen frames.
- Added automatic, vendor-neutral graphics adapter selection using Windows GPU preference, with clearer adapter diagnostics.
- Preserved replay history and continuous recordings across compatible game-window size changes, and improved replay startup while a game capture is being acquired.
- Improved Minecraft Java client detection while keeping launchers, servers, and other Java applications out of automatic game capture.
- Redesigned the Capture, Games, and Settings layouts with clearer controls, responsive sections, and a recent-clips grid that adapts to the available space.
- Added keyboard-accessible Settings search that opens the matching control, plus search and a scrollable list for custom themes.
- Moved Medal imports into Settings → Storage, made Favorites a Library tab, and cleaned up clip metadata and filename controls.
- Expanded capture-health and recovery diagnostics and documented theme support for the updated interface.

## 0.1.7

- Redesigned the Library with source counts, Favorites filtering, clearer search and sort controls, larger clip previews, and simpler metadata.
- Added a video-focused clip preview with capture details, responsive layout, keyboard navigation, and themed loading and error states.
- Added safe file renaming in the clip preview and editor while preserving playback position and editor changes. Rename and Show in folder now align consistently.
- Added playback speeds from 0.25x to 2x in the clip preview and editor, including fullscreen playback.
- Added Medal imports for clips and edited exports, with progress, duplicate detection, and supported game and capture-date metadata. Imports leave the original files untouched.
- Made fullscreen playback controls hide after inactivity and return with pointer or keyboard activity.
- Tabs and Settings sections now remember their scroll position. The footer update notice opens the Updates panel; only its close button dismisses it.
- Redesigned the Developer Console with source and severity filters, search, pause, filtered copying, and complete session-log export.
- Added more detailed startup and capture diagnostics to help investigate black video and capture recovery, with documented theme support for the new interface regions.

## 0.1.6

- Added automatic window-capture fallback when the game hook produces black video. Shard keeps retrying the hook and switches back once usable frames return.
- Improved capture recovery when games replace their window during startup, including games launched while Shard is already running.
- Capture and exports now preserve the app's aspect ratio, including 4:3, laptop, and ultrawide resolutions, without adding black bars. Custom capture dimensions act as maximum bounds.
- Resolution changes restart replay history and continue active recordings in a new file.
- The editor and clip viewer now remember their playback volume and mute settings separately.
- Fixed dropdowns and context menus being misplaced or clipped by custom themes.
- Improved capture cleanup during recovery and shutdown.

## 0.1.5

- Added a more powerful CSS theme API with stable page, component, and state hooks, plus styling controls for the editor, timeline, waveforms, icons, and overlays.
- Added optional theme manifests and customizable colors, toggles, sliders, and dropdowns, with settings saved separately for each theme.
- Themes now appear automatically when CSS files or theme folders are added. Saved CSS, font, image, and manifest changes reload without pressing Reload; failed loads keep the last working theme visible.
- Made local theme assets and CSS imports work consistently in development and installed builds, and prevented slow theme loads from overwriting a newer selection.
- Added a complete theme authoring guide, API reference, JSON schema, and the downloadable Afterglow example in the repository. Afterglow is not bundled with the app.
- Improved updates with startup and periodic checks, dismissible notifications, download progress, and a choice to install immediately or on the next launch.
- Made immediate updates install silently and added progress during deferred startup installation, with better recovery from missing downloads, damaged caches, or failed installer launches.
- Improved differential-update cache preservation and cleanup so compatible installed releases can download only changed data, with a verified full-download fallback when needed.
- Added persistent update/install diagnostics and Developer Console filtering, search, pause, and copy controls.
- Improved capture shutdown before updates and runtime replacement so failed dependency preparation preserves the previous usable runtime and successful upgrades remove obsolete files.

## 0.1.4

- Fixed replay timestamp handling that could cause uneven playback, preserving frame order and clean clip endings.
- Prevented replay-buffer stalls under tight memory limits and during capture restarts.
- Reduced capture interruptions caused by filesystem work while saving clips.
- Made export sizes depend on video quality and content instead of trying to fill the entire size limit. The selected size remains a hard maximum.
- Preserved the source frame rate during exports and avoided blocking the app while checking exported files.
- Improved playback diagnostics for short clips and paused playback, and clarified that measured playback FPS differs from the file's encoded frame rate.

## 0.1.3

- Made the playback timeline smoother and added brief play/pause feedback.
- Improved capture recovery after display wake and graphics resets, and kept retrying unavailable game hooks.
- Added “Copy playback diagnostics” to the player’s right-click menu to help investigate playback problems without sharing clip paths or contents.
- Added manual update checks in Settings → App, with release notes, download progress, and an explicit restart to install for installed Windows builds.
- Portable builds can check for updates and open the GitHub release for a safe manual replacement.
- Standardized version numbers and added a verified GitHub Releases build pipeline. Existing users must install this version manually once to receive the new updater.

## 0.1.2.1

- Refreshed the interface, settings, hotkeys, and Games page with consistent controls and icons.
- Expanded the clip library and recent clips; edited clips now have one clear blue badge.
- Made editor previews load progressively and reuse cached thumbnails.
- Fixed seeking after zoom, audio controls moving the playhead, and playback jitter. Added Ctrl+scroll zoom and finer timeline markings.
- Improved game detection across monitors and stopped Unity avatar projects from being detected as games.
- Made replay clips match the requested duration and stop at the save request.
- Improved NVIDIA, AMD, and Intel encoder detection and CPU fallback for capture and export.
- Enforced export size limits and corrected storage accounting for protected clips.
- Updated Shard naming, documentation, and source-build setup.

## 0.1.2

- Fixed live audio toggles and replay-buffer recovery for minimized games.
- Improved capture notifications, storage-folder selection, and interface sizing.

## 0.1.0

- Initial Windows release with replay capture, recording, a clip library, editing, and exports.
