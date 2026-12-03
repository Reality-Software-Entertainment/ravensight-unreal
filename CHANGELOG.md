# Changelog

All notable changes to this plugin are documented here.

## [0.8.0] - 2026-12-03

### Added

* `RavensightPlaytest`, a second runtime module (Mac and Linux) that hands
  the game's own frames to the `ravensight-playtest` CLI, and takes its mouse
  input as the game's own Slate input, over a pipe the CLI opens at launch
  (`-RavensightPlaytestFd=<fd>`). A packaged game can then be playtested
  locally without screen capture permission and without moving the system
  cursor. Inert without the switch; no keyboard, no network, no files, no
  events. Built and run in a sandboxed Mac Shipping build on Unreal Engine
  5.8.3.
* `RavensightPlaytest` protocol 3 (`RSPT1 hello 3`): mouse look (a move by an
  amount, as the viewport's `MouseX` and `MouseY` axes, so a game that captures
  the mouse turns its camera without the system cursor moving), the mouse
  wheel at a pixel, a virtual gamepad (buttons, sticks and triggers as
  `FKeyEvent` and `FAnalogInputEvent`), and the names and places of tagged
  actors for aiming. The request parser moved to the standard C++
  `RavensightPlaytestPipe.h`, checked by `Tools/host-check/playtest-pipe.cpp`.
  The module now depends on `ApplicationCore`.

- Playtest pause hook. `URavensightPlaytestTimeSubsystem` starts only when the Ravensight playtest runner launches a Windows, macOS or Linux game with `RAVENSIGHT_PLAYTEST_CONTROL`, `RAVENSIGHT_PLAYTEST_TOKEN` and `RAVENSIGHT_PLAYTEST_RUN_ID`. It connects to the runner on 127.0.0.1, runs a mutual challenge and response keyed by the per launch secret (the secret is never sent, and nothing is obeyed before the runner proves it), and accepts `pause`, `resume`, `time_scale` (above 0, at most 1), `advance` and `state` through `SetGamePaused` and `SetGlobalTimeDilation`, or the game's own `OnPlaytestTimeScale`. A pause resumes by itself after its timeout (30 seconds by default) and at once when the runner goes away. Off in the editor, every player's build, mobile and consoles, and with `bEnabled = false`. The protocol is `Private/RavensightPlaytestCore.h`, standard C++ checked by the host check against the shared vectors. The module now also depends on `Sockets` and `Networking`. Sends nothing to Ravensight.
- A pause that times out, or a runner that goes away, now always ends the pause, even when `OnPlaytestTimeScale` refuses the running scale. The `auto_resumed` notice says `handler_refused`, and the next pause asks the handler again. The hello's `pause_mode`, `unscaled_time` and `capabilities` come from `RavensightPlaytest::HelloMode`, checked against the shared vectors.
- Playtest 3D view (pause hook contract section 9). The hook offers `view3d` and answers `state` with `view3d: true` from the first player's `PlayerCameraManager` (location, rotation, an overlap on the camera channel at the near clip distance for a camera inside geometry), the controlled pawn (`UCharacterMovementComponent::IsMovingOnGround`, its velocity, and a short sweep of its shape along its movement input for a wall) and the bounds of the static colliding actors (at most 4,096, read once per level change), converted to metres with Y up, so the runner finds a player stuck or fallen out of the world, a camera inside a wall or upside down, and moves that get nowhere. `OnPlaytestView3d` answers it instead (an `FRavensightView3d` in Unreal units); `bView3dEnabled = false` offers none. Capped at 4,096 bytes, no NaN ever sent, read only by the local runner. The encoder is `RavensightPlaytest::EncodeView3d` in `Private/RavensightPlaytestCore.h`, checked by the host check against the shared vectors.
- The game challenge now takes its 32 random bytes from the engine's PlatformCrypto plugin (`FEncryptionContext::CreateRandomBytes`) instead of `std::random_device`, whose randomness the C++ standard does not promise. The plugin now enables PlatformCrypto, and on Windows, macOS and Linux the module depends on it; if it gives no bytes, the pause hook stays off.

## [0.7.0] - 2026-11-29

Sampled positions for Level heatmaps.

### Added

* `SamplePositions(TFunction<TOptional<FRavensightPosition>()>)`, its
  Blueprint form **Sample Positions** (`SamplePositionsWithDelegate`),
  `StopSamplingPositions()`, `IsSamplingPositions()` and
  `GetPositionSampleInterval()`. The getter runs on the game thread from
  the core ticker and returns X and Y in the game's units and the level
  name, or nothing when there is nothing to sample.
* The plugin reads `positionSampling.intervalSeconds` from the settings and
  session answers. Only 2, 5, 10, 30 and 60 turn sampling on; absent, 0, 1
  or anything else is off, so nothing is sent until the studio turns it on.
  A new interval restarts the timer and 0 stops it.
* Each sample is one `rs_position` event with `rs_kind` `position`, `rs_x`,
  `rs_y` and `level`, queued like any other event, so consent and batching
  apply. At most 3,600 samples a session, counted again when a new session
  opens; none without a key, without consent, while tracking is off or
  while the app is in the background. A position that is not usable, or a
  Blueprint getter whose object is gone, sends nothing and warns once.
* `RavensightTyped::BuildPosition`: `position` is a known `rs_kind`.
  The engine-free `RavensightPositions.h` holds the rules and the sampler,
  checked by the host check and a new `Ravensight.Positions` spec.

Error capture scrub contract version 8.

### Fixed

* A URL loses its query and fragment wherever it sits: after the other
  rules, a last pass takes the scheme as the whole word before `://`, so
  `1.https://`, `9https://`, `x_https://`, a scheme joined to a letter
  outside ASCII and a placeholder before `://` count too. A URL nested in
  another URL's path loses its `user:password@`.
* IPv6 short forms that end in an IPv4 address (`::ffff:1.2.3.4`,
  `::1.2.3.4`) and runs of colons before an address (`::::1`) become one
  `[ip]`, and a full eight-group address is `[ip]` with or without a
  digit. The IPv6 rules now follow the server's matching.
* An email address glued to the end of one already scrubbed
  (`a@b.com+c@d.com`) becomes `[email]` too, as on the server. The email
  rule itself now matches version 7's exactly: an address never starts
  right after another one.
* Whitespace is the server's: a no-break space or an ideographic space ends
  a URL query, and `Bearer` followed by a no-break space is still a token.
* Every scrub rule is linear: a long line of `a.`, `a-`, `eyJ-` or similar
  text no longer takes seconds (the URL and JWT rules rescanned a run from
  every start).
* `Source/Ravensight/Private/Tests/Fixtures/scrub-vectors.json` is version
  8 (132 cases), and the spec runs its 51 timing cases: 100,000 characters
  each, scrubbed inside the 3 second limit. The generator writes them to
  `RavensightScrubTiming.inl` and now writes characters outside the BMP.

### Changed

* Screenshot uploads only go to Ravensight's own file host (or today's
  storage host until the switch), and are refused before sending
  otherwise, with the existing `invalid_upload` error. The check is the
  shared upload host check, version 1: an exact `https://` address with a
  plain host name, no user name, port, fragment, backslash, space or
  letter outside ASCII. It runs every shared case in the editor and in the
  engine-free host check.
* Uploads never follow a redirect on purpose: any answer outside 2xx is
  `upload_failed`. The engine's HTTP module follows redirects by itself on
  every platform with no per-request switch, so an upload that the module
  reports ended at another address is also `upload_failed` and is never
  finalized (Unreal Engine 5.4 or newer).

## [0.6.1] - 2026-11-28

Error capture contract version 7.

### Fixed

* Device scrubbing closes two gaps. A run of 32 or more key like
  characters with no digit (a mixed-case or base64 secret, or words joined
  by `_` or `-`) is now `[token]` unless it is a code name made of ordinary
  words: followed by `(` or ` (`, or right after `.` or `::`. A run with
  slashes is kept as a path only when it starts with `/` or is followed by
  a real file extension (a dot and 1 to 6 letters or digits), and only when
  every piece is made of ordinary words, so a secret shaped like a path is
  now `[token]`. Every word is under 32 characters and holds at most one
  number of up to 4 digits, at its end; a capital and digit acronym is at
  most 3 characters (`UE5`). A bare name outside a call or member, a word of
  32 or more characters and a relative folder with no extension are now
  scrubbed too. A path piece may not have doubled, leading or trailing `_` or `-`.
  A `(` followed by a combining mark is not a call, so the name before it
  is scrubbed. A Windows home folder right after a digit (`1C:\Users\ann`)
  is now `~` too, and the scrub rules run in the server's order, long runs
  last. The shared scrub vectors are version 7 (70 cases).
* A URL loses its `user:password@` up to the last `@` before the path
  (`https://user:pa@ss@host` keeps only the host), and an empty home folder
  name (`C:\Users\/...`) becomes `~` too, as on the server.
* A `UE_LOG` line at `Error` and a failed `ensure` are now sent with
  `rs_severity` `error`, matching the Godot SDK and the contract; 0.6.0 and
  earlier sent `warning`. `Fatal` stays `critical`.

## [0.6.0] - 2026-11-21

Implements the Ravensight identify contract (version 2). Needs a Ravensight
server whose session answer carries `identify.salt` and that offers
`POST /api/v1/identify`; against an older server identify does nothing.

### Added

* `URavensightSubsystem::Identify(AccountId)`, `ResetIdentity()` and
  `IsIdentified()`, Blueprint callable under Ravensight | Identity. The id
  is checked on the device (not empty, at most 256 UTF-8 bytes, no `@`,
  never trimmed; `Identify` returns false with one warning otherwise) and
  only its HMAC-SHA256 with the game's salt is sent, once per session, with
  the session token. The salt and hash are saved under `[Ravensight]
  Identity`; the raw id is held in memory only until the salt is known.
* A different salt deletes the saved identity, a session answer with no
  salt drops a held id for the launch, signing in as another account resets
  first, and opt-out and consent withdrawn forget it. `SetEnabled(false)`
  keeps it. A Playtest run keeps it in memory and sends nothing.
* `RavensightIdentify.h`: the engine-free checks, hash and state machine,
  run by the host check against the contract's binding vectors
  (`Tests/Fixtures/identify-vectors.json`, generated into
  `RavensightIdentifyVectors.inl` by `Tools/identify-vectors/generate.py`).
* Campaign links: `URavensightSubsystem::SetCampaignLink(LinkId)` and the
  static `CampaignLinkFromUrl(Url)`, Blueprint callable under Ravensight |
  Campaign Links. The id from a deep link, App Link or install referrer the
  game handles goes once, as `campaignLink` on the next `POST /session`.
  Only a 24 character hex id is taken, sent lower case. It is never saved,
  only a session the server opens clears it, a Playtest run never sends
  it, and consent applies as to everything else. `RavensightCampaignLink.h`
  holds the engine-free parsing, run by the host check.

### Changed

* `device.model` is the model part of `GetDeviceMakeAndModel`'s
  `make|model[|chipset]`, so a Mac sends `Apple M4 Pro` instead of
  `Apple|Apple M4 Pro`, iOS sends `iPhone15,2` and Android sends `Build.MODEL`,
  the same text as the native iOS and Android SDKs.

## [0.5.0] - 2026-11-06

Follows the platform's SDK delivery, ads and attribution, exposure and device
contracts. Needs a Ravensight server that accepts origins, signatures, gzip bodies,
`rs_exposure` and the `rs_ad_*` and `rs_attr_*` keys; the hosted service at
ravensight.io runs one.

### Changes for 0.4.0 games

* The queue is persisted in `Saved/Ravensight/queue-<hash>.json` (version 2 of
  the delivery contract, 500 events, 89 days) and read back on the next launch.
* Event timestamps are unix milliseconds (were seconds).
* Retry waits are the backoff times a random factor between 0.5 and 1 (were
  plus or minus 20 percent). A forced flush (`Flush`, background, quit) cuts a
  backoff short but never a server `Retry-After`.
* A batch `400` with `index` drops that event only; `400 batch_too_large` and
  `413` halve the batch; any other `400` drops the request's events; `415`
  resends once uncompressed. A batch `403` keeps the events and stops sending
  until the next launch (a `403 tracking_disabled` on a batch included). One new
  session after a batch `401`, then the backoff (was two).
* The error queue rules every SDK shares: an incoming capture with no queued
  capture to evict is now dropped and never evicts a gameplay event (0.4.0
  evicted the oldest gameplay event). The capture flag is stored with the
  queue, so a restored capture still queues behind gameplay; `rs_trail` is
  never written to the queue file (a restored capture has none); a capture is
  written at once; opt-out and `ResetDeviceId` delete the file. Captures are
  stamped in milliseconds like every event.
* A `400` that is not `batch_too_large` no longer halves the batch (0.4.0
  split every `400`); `413` still halves.
* Experiment tags follow the exposure contract: a fetch alone tags nothing;
  the first typed config read in a session queues one `rs_exposure` and tags
  that session's later events. A well formed `rs_exp_<key>` of the game's own
  is kept (it was removed).

### Added

* Origin replay: each event carries the session it was tracked under; on
  mobile an expired saved exit is queued under its origin.
* gzip for batches of 1,024 bytes or more, and request signing when the
  session answers with `signing` (secret in memory only).
* The 8,192 byte check measures as the server does: a typed error's message,
  stack and trail count one byte a character.
* `TrackAd`, `TrackAdRevenue`, `TrackAdRevenueFromMediation` and
  `SetAttribution` (once per device), Blueprint callable.
* `device` on `POST /session` from `GetDeviceMakeAndModel`, `GetOSVersion` and
  `GRHIAdapterName`. The module now depends on `RHI`.
* `RavensightDelivery` (engine-free) with the shared delivery vectors in
  `RavensightDelivery.spec.cpp`, run by the host check.

* On iOS the queue file gets the do-not-backup attribute: set on the
  temporary file before it is moved into place, checked, and retried once on
  the final file with a warning (no path or contents) when it fails. At load
  the folder and an existing file are marked too, so files from older
  versions are covered. A failed write deletes its temporary file, and every
  delete of the queue file deletes `queue-<hash>.json.tmp` as well. The README
  gives the Android Auto Backup rules a game adds.

## [0.4.0] - 2026-11-06

- Add automatic error capture, on by default with a new **Error Capture**
  project setting to opt out. An output device on `GLog` captures `Error`
  lines (`rs_source` `log`, severity `warning`) and `Fatal` lines
  (`critical`); `FCoreDelegates::OnEnsureFailed` captures ensures with
  their stack; `FBlueprintCoreDelegates::OnScriptException` captures
  Blueprint script exceptions (`uncaught`, `error`). Hooks copy into a lock
  protected list from any thread; the subsystem drains it on the game
  thread.
- Nothing is installed without a key, before consent, or while the game's
  `errorCapture.enabled` is false. Up to 5 boot errors are held until the
  settings or session answer and discarded unsent when it says off.
- Device caps per session: 30 captures, 3 per dedupe key, 10 trails, 6 a
  minute. Message, stack and trail are scrubbed on the device with the
  platform's shared fixture, which the specs run case for case.
- A home folder scrubs as the whole name, spaces included, and
  `C:\Documents and Settings\<name>` is a home folder (scrub contract 5).
- Optional trail of the last 20 log lines, attached only when the game's
  trail switch is on; with it off, Warning and lower lines are dropped
  before any copy.
- Cheap when spent: the caps and the bucket are checked before any scrub or
  dedupe work, the hook list keeps separate quotas for errors and trail
  lines, and the hooks stop copying errors once the session's captures are
  spent. Builds without logging (`NO_LOGGING`, the Shipping default) skip the
  log device and keep the ensure and Blueprint hooks.
- Gameplay events are queued ahead of error captures, and error captures are
  dropped first when the queue is full. A `413` on a batch is handled like a
  `400`.

## [0.3.1] - Unreleased (held)

- Add Blueprint prepared Player Reports, bounded encoded images, stable session-bound retries, explicit status/cancel and local handle cleanup.
- Upload binary multipart through a fresh credential-free HTTPS request; reject stale consent/identity callbacks and keep synthetic screenshots in playtest artifacts.

- Add native and Blueprint remote config getters, refresh and readiness delegate.
- Fetch automatically at session start, cache by the complete player/build context, and reuse exact ETags.
- Add bounded config validation and automatic experiment exposure labels at event enqueue time.
- Clear active config and reject stale responses after opt-out or identity changes.
- Adapt JSON key iteration to UE 5.8 shared-string keys and add config protocol/subsystem specs.

## [0.3.0] - 2026-10-16

For games whose builds or source anyone can download. A project that sets
only its key and none of the new settings behaves as on 0.2.1, except for
the changes listed first. Still a beta: not yet run in a packaged game or on
a device.

### Changes for 0.2.1 projects

* A `401` or `403` to the settings check or to `POST /session` (other than
  `tracking_disabled` and a refused Playtest token) now ends the run: the
  queue is cleared, the timers stop, nothing more is sent, and
  `OnTrackingDisabled` fires with the new source `key`. In 0.2.1 the events
  stayed queued and `Flush()` made one more attempt. The status reason is
  still `invalid_key`, logged once. A batch `401` still opens a new session
  first; a later batch `403` still only stops the automatic retries.
* Retry waits carry plus or minus 20 percent jitter, never under half a
  second and never over 5 minutes. `Retry-After` is still obeyed exactly.
  `FRavensightQueue::SetRandomSource` replaces the source; one that returns
  0.5 gives the 0.2.1 ladder exactly.
* Every event's data gains an `rs_event_id` key, and an event with no data is
  sent with that one key instead of `{}`.
* An event whose data is over 8,192 bytes as JSON is dropped before it is
  queued, with one warning for the run and `OnFlushFailed("event_too_large")`.
  In 0.2.1 it was sent and dropped on the server's `400`.
* `Init` with an empty key, or auto initialize with an empty Ingest Key,
  sets the status reason to `no_key` and drops anything tracked so far.
* `LoadTrackingEnabled()` reads the choice for the project's Consent setting;
  with the default it returns what it did before.

### Added

* **Inert without a key.** An empty Ingest Key writes nothing to
  `GameUserSettings.ini`, makes no request and starts no timer, and every
  call is a no-op until an `Init` with a key. One warning, silenced by the new
  **Optional** setting.
* **`IsEnabled()`**, true only while the plugin is collecting, and
  `GetDistribution()`.
* **Consent** (`ERavensightConsent`, Opt Out by default, or Opt In), a project
  setting. With Opt In nothing is sent, no device id is made and tracked
  events are dropped until `SetTrackingEnabled(true)`. The yes is saved as
  `[Ravensight] OptIn` in `GameUserSettings.ini`; a no removes it and keeps
  the device id. Events tracked right after the yes are queued while the
  settings check runs. `ResetDeviceId` without a current yes forgets the
  saved id and makes none.
* **Distribution**, a project setting: a label of at most 40 characters, sent
  on `POST /session` as `distribution`. A label that is too long or has a
  control character is not sent and is logged once.
* **`rs_event_id`** on every event, including `game_exited` sent under an old
  session: the first 16 characters of the device id, the start time in hex,
  an 8 hex character launch nonce from `FGuid::NewGuid`, and a counter.
  Events tracked before `Init` get the device part when `Init` runs. A batch
  sent again carries the same ids. `RavensightProtocol::EventId`,
  `EventIdPrefix` and `ValidDistribution` are pure and covered by the host
  check.
* README: a "Public builds" section and a compatibility table.
* Specs: the jitter (`Ravensight.Queue`, 4 cases), the distribution label and
  `rs_event_id` (`Ravensight.Protocol`, 4 cases), and in `Ravensight.Subsystem`
  (13 cases) an inert start, Init with an empty key then a real one, Opt In
  before and after the yes, revoking, the distribution on the session body,
  a refused key on the settings check and on the session, a batch `401`
  still refreshing, the id shape, prefix and uniqueness, a resend carrying
  the same ids, and the 8 KB cap.

### Verified

* Unreal Engine 5.8 on macOS (Xcode 27.0), a scratch host project: the
  editor target builds with warnings and shadowed variables as errors, with
  no warnings; `RunUAT.sh BuildPlugin -TargetPlatforms=Mac` succeeds for the
  editor and the game in Development and Shipping; the automation specs run
  headless in the editor, **99 tests, 99 passed**; the host check, 74 cases,
  0 failed.
* Not run: a packaged game, iOS, Android, Windows, Linux, and any engine
  version other than 5.8.

### Typed events and performance sampling (included in this release)

Not yet compiled in Unreal. The engine free logic passes the host check
(`bash Tools/host-check/run.sh`); the subsystem changes, the new setting and
the Blueprint signatures need an editor build.

### Added

* Typed event helpers on `URavensightSubsystem`, Blueprint callable under
  Ravensight > Typed Events: `TrackPurchase` (and `TrackPurchaseText` for a
  digit string amount), `TrackResource`, `TrackProgression` and `TrackError`.
  Each sends the reserved `rs_` properties as a JSON object through
  `TrackEventJson`, so numbers stay numbers. Extra properties merge first and
  the reserved keys win; an event name override is optional.
* Opt in performance sampling, the `Performance` project setting (off by
  default). An `FTSTicker` samples the frame rate once a second into a
  reservoir of at most 600 samples, and one `health` event (median and 10th
  percentile fps, memory in MB, boot time in ms) is sent per session, on
  background entry on iOS and Android and on quit, never from the ticker.
* `RavensightTypedEvents`, the engine free property builders and health
  sampler, with the `Ravensight.TypedEvents` automation spec, also run by the
  host check.
* The session create request now carries `"sdk": "unreal/0.3.0"`.

### Changed

* Version 0.3.0 in `Ravensight.uplugin` and `RavensightVersion::Sdk`.

## [0.2.1] - 2026-10-10

First release compiled in Unreal. Still a beta: not yet run in a packaged
game or on a device (see the README's verification status).

### Verified

* Unreal Engine 5.8.3 on macOS (Xcode 27.0): the editor target builds with
  warnings and shadowed variables as errors, with no warnings. The 0.2.0
  source needed no compile fix.
* The Mac game target compiles and links in Development and Shipping, and
  `RunUAT.sh BuildPlugin -TargetPlatforms=Mac` succeeds for the editor and
  the game, arm64 and x64.
* The automation specs run headless in the editor: 78 tests, 78 passed.

### Added

* `Ravensight.Subsystem`, an automation spec over the real subsystem in a
  real game instance, with every HTTP request recorded instead of sent: a
  start with Enabled off makes no request, a saved opt-out carries into a new
  subsystem instance, suggestions and feedback while tracking is off send
  nothing, the Playtest header is on every request, and `ResetDeviceId`
  drops the old identity and session. Needs Unreal Engine 5.8 or newer.
* An internal transport seam (`RavensightTransport`), where every request is
  created and sent. By default it is the engine's HTTP module, unchanged.
* iOS: the flush on entering the background runs inside a UIKit background
  task, ended once nothing is in flight, on return to the foreground, on
  quit, or by iOS when time runs out. The Objective-C++ file
  (`Private/IOS/RavensightIOSBackgroundTask.mm`) compiles for iOS only and
  has not yet been built by UnrealBuildTool or run on a device: the iOS
  target platform was not installed on the build machine.

### Known limitations

* Not yet run in a packaged game, on iOS or Android, on Windows or Linux, or
  on any engine version other than 5.8.3.
* The iOS background task is unverified until it is built for iOS and run on
  a device.

## [0.2.0] - 2026-10-10

Brings the plugin to the contract every Ravensight SDK now shares. Still a
beta: not yet compiled in Unreal by its maintainers (see the README's
verification status).

### Breaking

* `game_paused` and `game_resumed` are no longer sent by default. Turn on the
  new **Track Pause Events** setting to keep them; they now fire on entering
  the background only, never on desktop focus loss.
* The player's opt-out is saved. `SetTrackingEnabled` writes `[Ravensight]
  TrackingEnabled` to `GameUserSettings.ini` and the plugin reads it on every
  launch before anything is sent. A game that re applied the choice itself can
  keep doing so, but no longer needs to.
* `TrackEvent` only queues. The per-event send is gone: events go out on the
  timer (5 seconds), at 50 queued, on `Flush`, on background and on quit.
* Feedback refused while tracking is off now reports `disabled` (was
  `tracking_disabled`), and a category outside `bug`, `suggestion`,
  `complaint`, `praise`, `playtest`, `other` or a rating outside 0 to 5 fails
  locally with `invalid_category` or `invalid_rating`.
* The default **Api Url** is the bare host `https://api.ravensight.io`; the
  plugin appends `/api/v1`. A saved full versioned URL keeps working.
* A refused ingest key stops automatic retries for the run instead of
  retrying forever, and a settings `401` is no longer read as "tracking
  enabled".

### Added

* **Enabled** setting and `SetEnabled(bool)`: off means no request of any
  kind. Not saved.
* `ResetDeviceId()`, `SaveTrackingEnabled(bool)` and `LoadTrackingEnabled()`.
* `GetStatusReason()` and `OnStatusChanged`, with the shared reason values
  `disabled`, `invalid_key`, `tracking_disabled`, `offline`, `rate_limited`,
  `session_failed` and `playtest_job_closed`.
* Ravensight Playtest runs: `RAVENSIGHT_PLAYTEST_TOKEN` and
  `RAVENSIGHT_PLAYTEST_RUN_ID` (or `--ravensight-playtest-token=` and
  `--ravensight-playtest-run-id=` on desktop), `SetPlaytestContext`,
  `IsPlaytest()`, an in-memory `pt-<runId>` device id and the
  `X-Ravensight-Playtest` header on every request.
* `GetSessionToken()`, for handing the session to a game server as
  `joinToken`.
* `GetFeedbackCategories()`.
* iOS and Android follow the 30 minute background rule (**Session Timeout
  Seconds**), with a saved marker so an app swiped away in the background
  reports its exit on the next launch.
* `RavensightProtocol`, the engine-free response table and lifecycle rules,
  with `RavensightProtocol.spec.cpp`.
* `Tools/host-check/run.sh`, which runs both specs on a plain C++17 compiler.
* README sections: automatic events, status reasons, Playtest runs, levels
  and deaths (`rs_kind`), telling players, and an opt-out and reset example.

### Fixed

* An opted out player's machine no longer reads settings, opens a session or
  fetches suggestions.
* `game_started` is queued once per session, at the real start time, however
  often the settings check or an opt in runs. `game_exited` is queued once,
  and the quit is held for at most 1.5 seconds to send it.
* A `403 tracking_disabled` from any request is the kill switch, not a
  retried failure.
* A `400` on a batch halves it, then drops the single event the server will
  not take, instead of blocking the queue for the rest of the run.
* A batch `401` re opens the session at most twice in a row, then backs off.
* A `503` with `Retry-After` waits that long.
* The ingest key is described accurately: it can also read this game's design
  suggestions.
* A batch the server accepts clears a lingering `rate_limited` or `offline`
  reason, and a batch that cannot reach the server reports `offline`.
* An answer to a batch or session request made before the queue was thrown
  away (opt out, Enabled off, `ResetDeviceId`) is ignored.
* A settings `429`, or `503` with `Retry-After`, waits that long.
* The quit flush also waits, within the same 1.5 seconds, for a settings
  check still in flight.

### Known limitations

* Not yet compiled in Unreal; see the README's verification status.
* On iOS the background flush is not wrapped in a background task, so iOS may
  suspend the app before the last batch is sent. The background marker still
  reports the session's exit on the next launch.

## [0.1.0] - 2026-08-28

First public beta.

### Added

* `URavensightSubsystem`, a `UGameInstanceSubsystem` entry point. Blueprint
  callable `Init`, `TrackEvent`, `TrackEventJson`, `Flush`, `SubmitFeedback`,
  `FetchSuggestions` and `SetTrackingEnabled`, plus `BlueprintAssignable`
  delegates for session, flush, feedback and suggestion results.
* `URavensightSettings`, a `UDeveloperSettings` panel under
  Project Settings > Plugins > Ravensight, so the plugin can be configured and
  shipped without writing code.
* `FRavensightQueue`, the complete protocol state machine with no UObject, HTTP
  or engine tick dependency: batching at the 50 event server limit, the offline
  queue with a 500 event drop oldest cap, re authentication on 401,
  `Retry-After` on 429, and exponential backoff from 10 seconds to 5 minutes.
* Server side kill switch honored at boot via `GET /settings`.
* Device id generated as a GUID and persisted to the local game user settings
  ini. No advertising identifier and no hardware identifier is used.
* Automatic flush on a 5 second timer, on `ApplicationWillDeactivate`,
  `ApplicationWillEnterBackground`, `OnWorldBeginTearDown` and `Deinitialize`.
* `RavensightQueue.spec.cpp`, an automation spec covering queue ordering, the
  drop oldest cap, batch sizing, the 401 re send path, `Retry-After` against
  exponential backoff, the full backoff ladder to its ceiling, and both
  enablement switches.

### Known limitations

* Never compiled by UnrealBuildTool or run in the editor. See the beta notice
  in the README and the version sensitive lines listed in `Tools/README.md`.
* The flush on shutdown is best effort. The engine stops pumping the HTTP
  manager shortly after `Deinitialize`, so a process that exits immediately can
  lose the last batch.
* Feedback is not queued. Unlike an event it is tied to a moment in the
  player's session, so a call made before a session exists fails immediately
  with `no_session` rather than being held.
