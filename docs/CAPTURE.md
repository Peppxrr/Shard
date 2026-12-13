# Capture and OBS invariants

Read this before changing OBS startup, source creation/ordering, Game Capture/WGC behavior, replay/recording encoders, muxing, capture recovery, or native capture tests.

These notes describe constraints that are easy to break while making a locally reasonable change. Current source remains authoritative when implementation details evolve.

Platform scope: everything below about WGC, Game Capture, DXGI, DisplayConfig, WASAPI and Recording priority describes the Windows backend in `core/src/platform/windows/`. The capture model and recovery policy in `sources.cpp` are shared; the Linux backend (portal ScreenCast, obs-vkcapture, PulseAudio-on-PipeWire) and its differences are in `docs/LINUX.md`. OS-specific source ids, settings and window/display queries belong in `core/src/platform/capture_backend.h` implementations, never in shared files.

## OBS initialization and scene output

WGC capability in the OBS win-capture module depends on the active graphics device at module-load time. Shard must establish its D3D11 video context before loading OBS modules. Reordering startup so modules load before graphics initialization can silently fall back to a capture path that is black for GPU-rendered windows.

The main scene must be connected to the primary OBS output view with `obs_set_output_source(0, obs_scene_get_source(scene))`. Without that connection the video mix is empty, producing black video and preventing scene audio sources from becoming active. Clear the output source before releasing the scene during shutdown.

Shard explicitly adds the libobs data path. Do not add duplicate module paths simply because a plugin is not found; the staged working-directory/layout and OBS's default module paths are intentional. Diagnose the actual staging or startup-order problem first.

Process DPI awareness is established before OBS/window capture setup so Win32 client geometry and WGC physical-pixel surfaces agree on scaled monitors.

On Windows, startup enumerates DXGI adapters and selects a D3D11-capable hardware adapter using Windows' high-performance preference. Its LUID is mapped back to the normal `EnumAdapters1` index required by OBS; preference-list indices must never be passed directly to OBS. Software adapters are excluded. Older DXGI implementations fall back to the hardware adapter with the most dedicated memory, independent of vendor. All adapters and the actual selected index/name/vendor/LUID are logged. Selection is fixed for the graphics-device lifetime: `obs_reset_video` rebuilds the video mix while retaining the device. There is currently no user adapter override.

## Capture sources

Desktop capture uses OBS `monitor_capture` with WGC selected and resolves the configured monitor to the device identifier expected by the modern monitor source.

Shard records Rec.709 SDR. Both WGC `window_capture` and modern
`monitor_capture` intentionally set OBS 32.2.1's boolean `force_sdr=true`, on HDR
and SDR displays alike. The staged `libobs-winrt` selects an SDR-compatible BGRA8
frame pool at capture initialization instead of an HDR FP16 surface. Creation,
retargeting, retries, recreation and full video-source rebuilds preserve this
setting. This does not add HDR recording or HDR metadata.

SDR output does not mean every source is already SDR: Game Capture's injected
hook can receive an HDR10 (Rec.2100 PQ) or scRGB FP16 swapchain. libobs tonemaps
those into the SDR canvas, but only after `obs_set_video_levels()` supplies the
SDR white level and HDR nominal peak. libobs zero-initializes both, and the OBS
frontend is what normally sets them; Shard embeds libobs directly and must call
`applyVideoColorLevels()` after every successful `obs_reset_video()`. Without it,
the `80 / white` and `10000 / white` conversion multipliers are infinite, which
turns HDR sources into white or NaN instead of a tone-mapped image.

Windows Game Capture also needs to know how to read a 10-bit
`DXGI_FORMAT_R10G10B10A2_UNORM` swapchain. Shard sets `rgb10a2_space=srgb` on SDR
displays and `2100pq` while the target display is in HDR mode; 8-bit and FP16
surfaces ignore the setting. The hint is re-applied when the target display
changes HDR state and does not recreate the hook. This assumes a 10-bit surface
on an HDR display is PQ, which is the standard game HDR10 format; OBS cannot
recover the swapchain color space from the signed hook payload, so the display
state is the available signal. The signed hook/injection payload itself is never
modified.

Capture-health/recovery snapshots include `target_monitor`, `target_monitor_hdr`,
`target_monitor_advanced_color`, `wgc_force_sdr`, `hook_rgb10a2_space`, and
`output_color_space=Rec709/SDR`. Window subjects use `MonitorFromWindow` on the
captured HWND, not the primary/configured desktop monitor. OBS's `get_hooked`
procedure reports metadata from its acquired window; Shard resolves this uniquely
within the target PID (ambiguous matches are unknown), falling back to Shard's
resolved target only before acquisition. `target_monitor_hwnd` identifies the
window used for diagnostics. Active
DisplayConfig advanced-color state and HDR mode (where supported), or the matching
DXGI output's PQ color space on older Windows, supply display state. API failures
are reported as `unknown`. Monitor moves are observed each watchdog tick; color
state refreshes at most every five seconds on the same display. Changes participate
in the existing bounded health-log schedule. Forced SDR keeps the effective WGC
format fixed, so HDR toggles and moves between HDR/SDR monitors do not trigger
Shard source recreation, audio interruption, recording splits or replay resets.

Game capture keeps two backends alive:

- `game_capture`, using the official signed OBS graphics-hook/injection payload, is the preferred backend when healthy;
- `window_capture` using WGC remains available as the fallback.

Scene ordering currently places the WGC window source below the Game Capture source, so healthy hook frames cover the fallback. Recovery logic can promote WGC when the hook is present but not producing usable frames, while leaving both sources alive so the hook can recover.

WGC keeps the complete window surface. Client-area cleanup is applied through validated scene-item geometry/cropping instead of configuring the source so bad Win32 geometry can suppress the entire capture.

Video geometry uses the validated WGC client extent before its small caption-boundary inset. That inset remains display cleanup; it must not manufacture a new aspect ratio/output format when transitioning between WGC and the hook.

The signed hook latches the first swap chain of the process that presents after injection and keeps it while other swap chains present in between (it only drops it after 16 consecutive foreign presents, a `ResizeBuffers`, or the swap chain's destruction). Games that pop UI out into separate OS windows, such as BeamNG.drive ImGui mod utilities, can leave the hook on a tool window. Shard's game_capture patch reports the latched window as `window` from `get_hooked`; when its root differs from Shard's target HWND and has a smaller client area, the watchdog treats the hook as rejected (`hook_on_secondary_window`) and selects WGC for the target window. It does not recreate or retry the hook for this, because re-injection keeps the latched swap chain; the hook is preferred again as soon as it reports the target window (for example after the tool window closes and the hook re-initializes).

Do not replace the signed hook/helper payload with locally rebuilt or re-signed binaries. Shard's build verifies the official payload hashes/signatures against the pinned OBS release and applies its source changes separately through `patches/obs-game-capture.patch`.

## Capture subject and game sessions

Game detection and capture selection are separate responsibilities.

A game session may contain multiple related PIDs, including helpers. Session probing examines the available PIDs/windows and can move representation toward the PID that owns the useful game window. Avoid assuming the process that launched first is necessarily the capture target.

Focus-driven primary selection lives in `GameSystem::applyFocusPrimary`. `GameSystem::updateCaptureSubject` should only propagate the already-selected primary into `SourceManager`. Do not introduce a second competing primary-selection algorithm inside capture code.

Swapping between running games requires the other game to keep focus for 5 seconds (`kFocusDebounceMs`), including a newly launched game that starts focused. The first detected game becomes primary immediately, and when the primary closes the newest remaining session takes over immediately; with no sessions left, auto mode returns to the desktop and game-only mode to no subject. `SourceManager` retains GameSystem's latest primary request across capture-mode changes, so leaving screen mode resumes a still-running game.

Swaps retarget the existing hook/WGC sources in place; they never restart outputs. A title-only change on the subject's current HWND (FPS counters, level names) updates the subject without retargeting, because a new descriptor would restart both the hook and the WGC session. Returning to a game whose process already contains the graphics hook uses OBS's existing-hook restart; the patched initialization timeout applies only to an attempt that launched the helper for that same target, and a capturing target clears its helper-attempt tracking.

Focusing a normal non-game window does not by itself end the game session or force the primary away from the running game. Sessions are tied to process/session lifetime rather than only to foreground focus.

Detection needs a captureable window (visible, on screen, at least 320x200, not minimized); a game window behind other windows qualifies through its visible dwell without focus. A known game started while another window had focus can minimize itself before it is ever captureable. For an exact executable match of a registry product only, a minimized top-level window also qualifies: user mappings as they are, launcher-confirmed games with a graphics or engine runtime, and learned runtime products with an engine runtime (a minimized window has no client area, so area and dwell evidence are never used for it). Editor, media, hosted-web and OS-application exclusions still apply, and unknown processes still need a captureable window. GameSystem checks minimized windows of known executables in its two-second visible-window scan. Such a game becomes primary immediately only when it is the first session; swaps still need focus.

## Recovery/watchdog

`SourceManager` owns capture health and recovery. It samples actual rendered capture state and handles source retry/recreation around no-frame conditions, display/power transitions, and graphics-device loss. Keep potentially blocking source teardown/update work off the OBS graphics callback.

When changing recovery behavior, preserve the distinction between:

- target/session still exists but a backend is temporarily unhealthy;
- target metadata/window geometry changed and sources need retargeting;
- target/session actually ended.

Use the existing capture-resilience logic/tests instead of accumulating unrelated timing checks directly in the watchdog.

Source existence and nonzero dimensions establish readiness, not health. Independent 64x36 interior samples at 2 Hz observe hook, WGC (or desktop monitor), and the actual main composed texture after rendering. Each successful map records content, a fingerprint from the same pixels, observation age, and time since fingerprint change. Failed maps/staging and skipped callbacks do not refresh observation timestamps. Observations older than 2.5 seconds are degraded/unknown. A scheduling gap discards pending samples and resets sustained failure evidence. Graphics callbacks only sample with `try_lock`; teardown/recreation stays on the watchdog.

Black hook versus content WGC still rejects the hook after three seconds. A content-bearing hook unchanged for at least 30 seconds is also rejected when WGC has sustained movement evidence for five seconds (at least three changes spanning two seconds). Frozen rejection requires a subsequent hook change and two seconds of content before restoring preference. Both static content sources remain healthy; their unchanged fingerprints alone never initiate recovery. Minimized games and sleeping displays suspend failure escalation.

Movement evidence requires at least 5% of the sampled interior pixels to change by eight RGB levels, excluding cursor-sized motion and small noise from proving a frozen hook. Any fingerprint change is still reported diagnostically. An absent, stale, or persistently unknown hook probe yields to verified content WGC after 15 seconds of continuous disagreement, including sources that have dimensions but have never supplied mapped pixels.

A minimized target hides the WGC layer (it has no surface, or a stale compositor frame), so the hook's last texture is the game surface. A rejected hook (black, frozen or on a secondary window) is not rendered while minimized either: its texture is what WGC was selected to replace, such as Blender's black OpenGL surface with only the timeline drawn. Rendering is suppressed with `obs_source_set_enabled`, not scene-item visibility, because a hidden `game_capture` stops capturing and would drop the hooked-window evidence. In game-only mode the output is then empty until the window is restored.

In auto mode a minimized primary game whose hook shows no frames (rejected, detached, black or unobserved) for three seconds raises the desktop layer above the game layers (`CaptureMinimizedDesktopFallback`, method `wgc_monitor`/desktop with reason `game_minimized_no_frames`). The subject stays the game: no `capture.subject` event, canvas or geometry change. The hook is not disabled for this, so its probe keeps observing it: while minimized only the WGC and composed-scene probes are skipped, and a sample with unknown WGC can never create a new rejection. Hook content or restoring the window hides the desktop again at once. A hooked game that keeps presenting while minimized keeps the game; another running game takes over only through the usual focus debounce. Monitor capture frees its WGC session while hidden, so the desktop appears after a short session start.

After frozen-hook takeover, a now-static WGC menu does not cause repeated hook destruction: WGC stays selected, and frozen-hook recreation resumes only with changing comparison content. The hook can still restore preference by demonstrating its own recovery.

A hook rejected by `CaptureBackendHealth` (black, frozen or probe-degraded while WGC has content) gets three retry/recreate actions (`kRejectedHookRetries`) at the 15-second rejected-hook spacing, which covers loading screens. Afterwards Shard logs `action=hook_retries_exhausted` once and stops retrying it; the still-attached hook can regain preference only through its own recovery (two seconds of content, changed after a freeze), which also resets the count. A hook that is merely not attached and not rejected keeps retrying, because slow-starting games need it. An exhausted rejection is remembered for that pid, executable and window (`CaptureHookRejectionMemory`), pruned when the process exits: switching back to the same window starts on WGC with the rejection in place instead of re-proving it with seconds of black output. A replaced window or reused pid starts unproven. Secondary-window rejection is never retried and never remembered.

For a live non-minimized target, persistently black/unknown/stale paths first get a target settings retry after 120 seconds, then hook recreation after another 30 seconds, WGC recreation after 30 more seconds, and video-source rebuild after 60 more seconds. Desktop capture shares the policy with retry then video-source rebuild. Source-only actions preserve audio and encoded-output continuity. Successful source and composed-content observations clear escalation; source rebuilds do not erase failure progress, and action cooldowns survive evidence resets. Fresh both-black output may retry later but never warrants a video reset by itself.

Healthy source content with black/unknown/stale composed output targets the downstream path: rebind the scene, visibility, ordering and transforms after 15 seconds, without reinjecting healthy sources. Persistent downstream failure can request a video-mix reset after 120 seconds. An otherwise unusable capture can request that reset only after at least 300 seconds with stale composed observations and exhausted source recovery. Hard resets are limited to one per five minutes and run on the RPC/main lifecycle thread using the existing recorder/replay stop/reset/restart sequence. This can finalize a recording segment and clear replay history. It resets the OBS video mix, not the D3D11 device; actual device-loss rebuilds remain OBS's existing driver recovery path, with wake/reset source recovery coalesced to avoid duplicate loops.

Every automatic retry/recreation/escalation emits a pre-action `capture-recovery` snapshot with reason, action/level, previous backend, PID/HWND, dimensions, classifications, fingerprint-change/probe ages, retry counts, and time since previous recovery. Routine `capture-health` snapshots remain bounded by state changes and ten-second heartbeats.

## Encoded output media wiring

Replay and recording use encoded OBS outputs. Wire encoders directly to the global media objects with `obs_encoder_set_video(..., obs_get_video())` and `obs_encoder_set_audio(..., obs_get_audio())`. Do not switch these encoded outputs to `obs_output_set_media`; that is not the supported wiring for this path.

Multi-source audio depends on separate OBS mixes and one audio encoder per used mix. The replay output must retain `OBS_OUTPUT_MULTI_TRACK`; otherwise only the first track survives.

## Per-application audio isolation

Mix 0 is the master; configured audio row `i` uses mix `min(i + 1, 5)`. Each output track's stream title is its row's source name (`audioTrackTitles`, track 0 `Playback Mix`), so the editor names a clip's tracks by what was recorded. Clips from older cores carry `ring-audio-N`/`rec-audio-N` titles and are named from the current row order. Adding, removing, reordering or swapping a row changes the titles and restarts the ring and an active recording, like any other track-layout change; enable/gain changes do not. An App audio row (`kind: "process"`) with `excludeFromDesktop: true` is an isolated app, and its audio must exist on exactly one row mix while mix 0 still contains it once. The app always saves App audio rows with the flag set (older settings are upgraded on load); the core still treats a row without it as the original OBS `wasapi_process_output_capture` window-based capture, where the app is also heard in Desktop audio.

Never build the Desktop track by subtracting an app capture from an endpoint capture. Independent streams differ in buffering, clocks, resampling and gain, so cancellation leaves artifacts. `PROCESS_LOOPBACK_MODE_EXCLUDE_TARGET_PROCESS_TREE` is also unsuitable: it excludes one tree from a system-wide capture that is not tied to an endpoint, so it also contains VoiceMeeter's own re-rendered mix and cannot exclude a second app.

When at least one enabled isolated app exists, `audio_isolation_capture.*` owns the isolated rows and every enabled Desktop (`output`) row:

- Shard registers `shard_process_loopback_capture`, a PID-addressed process-loopback source (`PROCESS_LOOPBACK_MODE_INCLUDE_TARGET_PROCESS_TREE`, Windows 10 19041+, the same gate as OBS app capture). It needs no window, so tray-hidden apps and Chromium/Electron audio helper processes work.
- An isolated row captures every process tree rooted at a process with the row's executable (all instances; restarts and PID changes are followed by executable and creation time).
- A Desktop row enumerates shared-mode sessions on its endpoint (`IAudioSessionManager2`/`IAudioSessionControl2`) and captures the tree of each session owner unless the owner or an ancestor is an isolated executable. Process loopback hears a process on every endpoint, so a process with sessions on several filtered endpoints is captured on one row only: the row whose endpoint it is actively playing on, else the row it is already captured on (a new idle session must not move an app's audio to another track mid-recording), else the first row. Shard's own core executable is never a Desktop session owner: its process-loopback captures register as sessions on the endpoints they hear, and capturing a core yields silence.
- `INCLUDE_TARGET_PROCESS_TREE` reaches only the target and its direct children, not grandchildren (measured: a capture of `steam.exe` is silent for a game that Steam's launcher started, while the launcher's capture hears it). A session owner is therefore skipped only when its direct parent is already captured; deeper descendants get their own capture. Isolated apps follow the same rule: a session owner inside an isolated app's tree that the app's own captures do not reach is captured on the app's track.
- OBS mixes the per-tree sources onto mix 0 and the row mix. One controller thread reconciles about once per second and immediately on `IAudioSessionNotification::OnSessionCreated`. Sources are added/removed in the scene only; encoders, the ring and recordings are not restarted by application or session churn.

The routing decisions live in `audio_isolation.*` and are covered by `shard_audio_isolation_tests`.

Known limits, reported on stderr with the `[audio-isolation]` prefix:

- Process loopback has no single-process mode. A captured tree that also contains another track's root, such as a launcher with an audio session that started an isolated game, makes that subtree audible on both tracks. This is logged as `event=isolation_overlap state=degraded`.
- Isolating an executable also isolates the processes it launches.
- The Windows system-sounds session has no owning process tree and is absent from filtered Desktop audio (`event=system_sounds`).
- Process loopback is not endpoint-specific. A Desktop process that renders to several endpoints contributes all of its audio. Audio another router (for example VoiceMeeter's engine) re-renders as its own process cannot be split by app.
- An unavailable endpoint leaves its Desktop track silent until it returns (`event=endpoint_state`). Isolated apps keep recording.
- If process loopback or session enumeration fails persistently (`event=capture_failed`, `session_enumeration_failed`), every Desktop row falls back to whole-endpoint `wasapi_output_capture` so no audio is lost. This is logged as `event=isolation_state state=degraded`, isolated apps are then duplicated in Desktop audio until the audio configuration changes, and the state is not silently hidden. On builds without process loopback, the rows keep their original routes and `state=unavailable` is logged.

## Replay ring

The RAM ring retains encoded packets and purges on both time and byte caps while preserving decodable keyframe boundaries. It intentionally retains extra decode preroll beyond the user-visible history so an exact requested interval still has a preceding keyframe.

AV1 keyframe handling is special: the ring parses AV1 OBUs because relying only on the encoder packet keyframe flag is insufficient for the supported NVENC path.

On restart, the save worker's run flag must be re-armed before the save thread starts. Be cautious when modifying output lifecycle or restart behavior; a ring can appear active while saves silently stop if worker lifecycle is broken.

Game-only startup waits for a capture subject instead of briefly buffering empty video. Once a ring starts, initial source acquisition and later target/window transitions share the configured stop delay (15 seconds by default); a skipped readiness signal must not immediately discard newly buffered packets before that delay expires. The Replay history setting uses `game.graceSeconds` for both replay inactivity and automatic recording after the final game closes; zero stops immediately. Replay snapshots this setting atomically when config changes.

Stable source geometry uses live scene transforms when its aspect ratio and effective encoded dimensions/FPS match the current video path. For example, a 2560x1440 game with custom 1920x1080 output can fill the existing 1920x1080 canvas without resetting OBS, clearing replay history, or splitting recording. Native output-size, aspect-ratio or FPS changes of the subject that owns the canvas still require a video reset and a new recording segment. The 1.5-second source-size stability gate remains in place and restarts with each subject. `capture-geometry` logs distinguish preserved history from a necessary format boundary, while `replay-ring` logs a sustained inactivity stop. The displayed counter reflects retained encoded packets, not an independent timer.

The canvas belongs to the subject it was fitted for (`CaptureCanvasOwner`). After a swap (game to game, desktop to game, game to desktop) the new subject is fitted inside the existing canvas, letterboxed if its aspect differs, and the ring keeps the previous subject's history (`replay_preserved=true reason=subject_switch`). A different subject takes over the canvas only after the ring has been idle — for example a game started after game-only mode's configured inactivity stop — or after a full video-pipeline restart. Auto mode therefore keeps the desktop canvas for games that appear while it is buffering. While the hook is the visible top layer, the WGC fallback beneath it is fitted to the hook's rectangle rather than the canvas, so a hook whose aspect differs from the window surface (a 4:3 game presented stretched on a 16:9 display) leaves black bars instead of exposing a stretched WGC copy; WGC fills the canvas normally whenever it is the selected backend.

Clip snapshots keep a preceding video keyframe as decode-only negative-timestamp preroll, normalize packet timestamps in their stream timebases, and mux with an MP4 edit list so presentation still begins at the requested interval.

## Recording and muxing

Recorder output uses fragmented MP4 (`frag_keyframe+empty_moov`) so an interrupted recording is substantially safer and does not require a normal final remux step.

Replay saves pipe encoded packets to OBS's `obs-ffmpeg-mux` helper. `ffm_packet_info` is the wire-format struct from the OBS mux helper interface; do not casually change its layout or serialization assumptions.

`obs-ffmpeg-mux.exe` is a staged runtime dependency. Treat a missing helper as a build/staging problem, not as a reason to rewrite the capture pipeline.

## Diagnostics and verification

Normal protocol output must not be polluted with debug logging. The core announces `PORT <n>` on stdout; capture/diagnostic logging belongs on stderr.

All stderr output, including libobs' `blog` handler, goes through `log.*`: callers only format and enqueue, and one writer thread drains a bounded queue. Never write stderr directly from libobs graphics, audio, encoder or output callbacks. Likewise `Events::emit` only enqueues; `Server`'s sender thread does the WebSocket sends. Shard registers no raw-video/raw-audio consumers and no OBS display; the only render callback is the watchdog's 64x36 probe (`try_lock`, staged readback read half a second later).

## Frame pacing diagnostics

`PerfMonitor` samples `obs_get_total_frames`/`obs_get_lagged_frames` (render lag) and `video_output_get_total_frames`/`video_output_get_skipped_frames` four times a second, plus `obs_get_average_frame_time_ns`, and the `\GPU Engine(*)\Utilization Percentage` PDH counters (English names; capture adapter LUID only; split by engine type and process) once a second. It emits `perf.stats`, logs `[perf]` cause transitions and 30 s heartbeats, and `[perf-session]` (elevation, launch mode, GPU priority result, CPU priority class, HAGS, adapter/driver, capture method and hook API/transport, base/output/FPS/scaling, encoder, zero-copy state and settings) whenever an output starts. `[capture-method]` logs every change of the active method and its reason.

libobs does not drop work when the encoder falls behind: frames queue (10 texture slots on the GPU path, 16 on the raw path) and, once the queue is full, each new frame is replaced by a repeat of the last queued one. The repeats are all encoded later, so the encoder's packet timestamps fall behind real time during GPU starvation and the output interleaver holds audio back with them; when the load ends, libobs encodes the backlog in a burst and keeps dropping new frames until the queue drains (a few seconds). `perf_analysis.h` models this backlog ("stalled" frames, counted when lost) and attributes losses: saturated 3D engine → `gpu_starved` (also while a starvation backlog drains, and for texture-encoder stalls whenever the video encode engine has headroom: a zero-copy NVENC/AMF/QSV encoder that is not busy is waiting on the GPU queue, even when the once-a-second 3D average reads below 90 %), otherwise more stalls than render lag → `encoder_overloaded`, otherwise `render_stall`. Clip and recording events carry `lag` segments computed from the same history.

The replay ring maps a save request onto the media timeline with the smallest observed video delivery delay, not "newest packet + time since it arrived" (which during a backlog cut clips up to tens of seconds early, entirely inside the stutter). A save then waits (up to 30 s, while video keeps arriving) for the encoder to catch up, and never ends a clip after its newest video.

NVENC uses the `*_tex` ids with obs-nvenc keys (`preset` p3, `tune` ll, `multipass` disabled, `lookahead` and `adaptive_quantization` off); the output canvas equals the base canvas unless a preset/custom size requires bilinear scaling. Each output start logs `[encoder] zero_copy=...` from `obs_encoder_video_tex_active`, encoder scaling and the plugin's own fallback message.

## Recording priority

libobs-d3d11 is built with `GPU_PRIORITY_VAL=7`, so libobs itself calls `D3DKMTSetProcessSchedulingPriorityClass` (HIGH with HAGS, REALTIME without) and `SetGPUThreadPriority` when it creates the device; Shard never sets GPU or CPU priority itself. Without administrator rights that call can fail (always for REALTIME), logged as `D3D11 GPU priority setup failed (not admin?)`. The opt-in Recording priority setting registers a per-user scheduled task (`\Shard\Recording priority <SID>`, RunLevel highest, ACL: SYSTEM/Administrators full, user read/execute) that runs a copy of the core runtime in `%ProgramFiles%\Shard\RecordingPriority\<SID>\core-bin` (admin-only, so the elevated binary cannot be swapped by the user account; editor FFmpeg tools excluded). `shardcore --priority-bridge` is the non-elevated stand-in Electron spawns: it starts the task with a random pipe name, verifies the pipe client's image path, relays stdout/stderr and the terminate request, and exits with the elevated supervisor's exit code; if the task or copy is missing or stale (e.g. after an update) it exits 124 and Electron starts the core normally. Elevated cores harden DLL search and refuse to write clips/recordings where the user's non-elevated token cannot. The hook/injector payload is untouched.

Setup is refused without a UAC prompt when the signed-in account is a standard user (non-elevated default token): over-the-shoulder credentials would elevate a different SID, whose task and runtime this user could never start. The elevated helper also receives the requesting SID and refuses to act if its own token differs. Install is transactional: the runtime is staged beside the old copy and swapped by rename (a still-running elevated core makes the swap fail and is reported, leaving the old copy intact); a failed task registration or a post-install status check that is not `current` removes this SID's task and runtime, and the app never leaves the setting on after a failed install. Only the requesting SID's task/runtime are ever removed. Status (`current`) also checks that every file in the protected copy's manifest still exists at its recorded size and that no unlisted file was added (`runtime_copy_invalid`); sizes, not hashes, to keep launch cheap. The task runs at Task Scheduler priority 5 (normal); Shard changes no CPU priority class, thread priority or MMCSS. Recording priority counts as active only when the core is elevated **and** libobs reported `D3D11 GPU priority setup success` (`gpuPriority: "set"`); libobs skips the call on Intel adapters, which the UI and diagnostics (`recordingPrioritySummary` in `system-info.json`) report as unsupported. With HAGS on, libobs requests HIGH, which a non-elevated core already obtains (`[perf-session] elevated=false gpu_priority=set`), so the elevated launch changes nothing; the UI says so (`priority-hags`) and diagnostics report `limitedByHags`. Shard does not request REALTIME under HAGS: NVIDIA drivers have reported NVENC hangs with realtime GPU priority, more often with HAGS.

Hotkeys in games that run as administrator: Windows does not deliver input aimed at an elevated window to a lower-integrity hook, so the app's uiohook keyboard hook (medium integrity) misses hotkeys while such a game has focus. An elevated core therefore runs its own non-consuming `WH_KEYBOARD_LL` hook (`platform/windows/global_shortcuts_windows.cpp`, accelerators parsed by `hotkey_combo.h`) and answers `hotkeys.bind` as supported; the app then ignores uiohook matches and triggers on `hotkey.pressed`. A core without administrator rights answers unsupported and the app keeps uiohook. Keys are never swallowed and nothing is injected into the game (low-level hooks run in the hooking process); the core never logs key presses, only the bound accelerators. `game.changed` and `game.sessions` carry `elevated` for the game process (read with `PROCESS_QUERY_LIMITED_INFORMATION` + `TokenElevation`, which a normal core may do); without an elevated core the app shows a once-per-game overlay/notification and the `hotkeys-elevated-notice` on Capture and Settings › Hotkeys.

Clip saves emit `clip.queued` {request} as soon as the request is queued (the save may wait up to 30 s for the encoder to catch up after GPU starvation, then mux); `clip.save` returns the same `request` id (absent when no replay buffer runs), and each accepted request ends with exactly one of `clip.saved`, `clip.dropped` or an `error` carrying it. `app/src/shared/clip-saves.ts` tracks requests until that terminal event: the Capture page spinner stays on until then (a 5-minute no-event failsafe only covers a lost core connection), and Electron shows a "Saving clip…" acknowledgement only when a save is still pending after one second, once per batch. Re-enabling Recording priority first stops Shard's own elevated core through the normal supervised shutdown so setup can replace its runtime; Shard never kills other elevated processes, so a runtime still locked by another Shard core is reported ("close Shard completely, or restart").

Save acceptance is synchronized with the save worker (`save_queue.h`): a request is accepted, given an id and acknowledged with `clip.queued` (inside the queue lock, before the worker can take it) only between the ring starting and `stopLocked()`; a rejected request (`clip.save` → `queued:false`) never enters the queue. Stopping closes acceptance atomically with telling the worker to finish, and the worker completes every accepted request while the ring is still intact, so each `clip.queued` gets exactly one terminal event even across concurrent stop/restart (`shard_save_queue_tests`). Recording priority's effective state uses only the connected core's session: `CoreClient` emits `disconnected` on socket close, process exit and shutdown, which clears it (the diagnostics bundle still records the last session as `lastSession`). The runtime manifest is compared as a set (entries sorted by relative path, any order accepted), and the copy/swap code lives in `priority_runtime.*` (`shard_priority_tests` exercises it on temporary directories): a swap interrupted between its renames is recovered by restoring `core-bin.old` before anything else, a `.old` beside an active copy is discarded as a completed swap's leftover, and if setup fails with no active runtime the task is removed so it never points at a missing core.

For capture/replay/source/encoder changes, run the `capture` verification scope unless `docs/VERIFYING.md` says a narrower core-only check is sufficient for the exact change. The capture scope already includes the required native build/tests and E2E content checks; do not automatically stack old selftest/E2E rituals on top of it. GPU starvation and backlog behaviour is reproduced with `shard_gpu_stress_fixture` (see `docs/VERIFYING.md`).

Changes to the OBS/runtime dependency pins or packaging gates follow `docs/DEPENDENCIES.md` and may require release verification as described there.
