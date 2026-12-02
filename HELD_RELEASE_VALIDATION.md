# Held combined release, October 17, 2026

Public-build support and typed events have been combined locally. This record
is verification evidence, not a publication or deployment record.

Validated: 128 Unreal Engine automation tests (119 without warnings, 9 with warnings), 103 host checks.

The merge preserves public-key consent and inert-without-key behavior,
stable event IDs, typed event helpers and opt-in performance sampling.
JavaScript now defers performance listeners until consent; Android health
summaries carry the same deduplication IDs as other events.

Physical-device and live-service validation is not implied by these checks.
Publishing, tags, marketplace submission and deployments remain held pending
owner approval. Older README test counts describe their earlier branch runs;
this file records the combined candidate.

## 0.7.0 scrub contract version 8 (November 29, 2026; shipped in 0.7.0 with sampled positions and the upload host check)

Branch `feat/r16-scrub8`. The fixture is version 8 (132 cases, 51 timing cases).
On the version 7 code at least 18 cases failed (URLs after `_` or a digit, nested
userinfo, a query after a URL with no letter scheme, Unicode spaces, IPv6
forms ending in an IPv4 address or after extra colons) and at least 7 timing
cases took over 3 seconds (`a.`, `x@a.1`, `a-`, `a+`, `eyJa.`, `eyJ-`,
`-eyJ`; the run was stopped at 400 s). All pass now and a second scrub of
each changes nothing. `Tools/host-check/run.sh`: 175 cases, 0 failed, on
macOS arm64 with a plain C++17 compiler and one-byte TCHAR. Not run: an
Unreal Editor build or the automation tests inside the editor (UTF-16
TCHAR), Windows, a packaged game. Not tagged, pushed to GitHub or published.

## 0.3.1 remote configuration and experiments

Validated locally with Unreal Engine 5.8.3 and Xcode 27 on October 17, 2026:

- UHT and the Mac Development editor target compiled successfully with warnings treated as errors.
- 134 engine automation cases passed: 125 without warnings and 9 expected-warning cases.
- 106 engine-free host checks passed, including config identifier, ETag and parser nesting guards.
- New subsystem specs cover automatic fetch, typed fallbacks, exact ETag/304 reuse, consent gating, stale identity discard, exposure timing and malformed response fallback.

The existing scratch HostGame harness was refreshed from this candidate. Its SDK HTTP requests use the fake transport; no live Ravensight service was exercised. The compiler's local staging step is not a remote deployment.
Packaged game builds, other engine versions and physical devices were not tested for this patch.
No pushes, tags, marketplace submissions, publishing or remote deployments were performed.

## Player Reports follow-up

- Engine-free host checker: **106 cases passed**, plus **4 portable SHA-256 cases**
  covering empty input, standard vector, one-megabyte vector and embedded NUL bytes.
- Added real Unreal subsystem automation cases for preparation, binary upload, absent
  credentials, processing/finalization, stable retry, identity reset and opt-out.
- Host checker does not compile the subsystem or run UnrealHeaderTool.
- Unreal 5.8.3 Mac Development editor build passed with `-WarningsAsErrors`, including
  UnrealHeaderTool generated Blueprint reflection. Full native automation: **136 passed**
  (127 clean + 9 expected-warning cases), zero failures/not-run, process exit 0. Both new
  prepared-report cases passed. Evidence: sibling `validation/unreal-reports-automation/index.json`
  and `/tmp/unreal-reports-build.log`. This is an editor test, not a packaged device or live storage upload test.
- No remote writes, publication or deployment. Live storage upload, device and game capture checks remain held.

## 0.5.0: delivery, ads and attribution, exposure and device fields (November 6, 2026)

- Release 0.5.0, with the 8 KB check counting a typed error's trail one byte a
  character: Unreal Engine 5.8.3 Mac Development editor target built with
  `-WarningsAsErrors`; full `Ravensight` automation run **193 passed** (180
  clean, 13 with expected warnings), 0 failed, 0 not run; host check **150
  cases passed**. The iOS exclusion is still compiled only by an iOS build.
- After the backup and temporary file hardening (exclusion before the move,
  checked with one retry, temporary file removed on failure and on every delete,
  folder and older files excluded at load): host check **150 cases passed**; full
  `Ravensight` automation run **193 passed** (180 clean, 13 with expected warnings),
  0 failed. The iOS exclusion itself is still compiled only by an iOS build.
- After the iOS do-not-backup attribute on the queue file: host check **145
  cases passed**; full `Ravensight` automation run **188 passed** (174 clean, 14
  with expected warnings), 0 failed. The new `Private/IOS/RavensightIOSBackupExclusion.mm`
  is compiled only for iOS, and this engine install has no iOS target, so it is
  not compiled here: an iOS build must confirm it.
- After the shared error queue rules (order, full queue, no trail on disk):
  host check **145 cases passed**; full `Ravensight` automation run **188 passed**
  (176 clean, 12 with expected warnings), 0 failed.
- After merging the 0.4.0 error capture from main: engine-free host check
  **143 cases passed** and the full `Ravensight` automation run **184 passed**
  (171 clean, 13 with expected warnings), 0 failed, on the same UE 5.8.3 build.
- Before the merge: engine-free host check **124 cases passed**, including every shared delivery
  vector (header and beacon signatures, the 8 KB measure), the error-behind-gameplay
  queue rules and the new response table, plus 4 portable SHA-256 cases.
- Unreal Engine 5.8.3 Mac Development editor target built with `-WarningsAsErrors`
  (UnrealHeaderTool included) in a scratch host project.
- Full `Ravensight` automation run: **159 passed** (149 clean, 10 with expected
  warnings), 0 failed, 0 not run. New subsystem cases cover the queue file read back
  under its original origin, signing over the plain body with gzip, a batch 403 kept
  for the next launch, the session's device fields, ads and attribution, and exposure.
- Requests went through the fake transport; no live Ravensight service, packaged
  build or device was exercised. No push to GitHub, tag or publication.

## 0.6.0: identify players who sign in (November 19, 2026)

- Branch `feat/identify`, built to the platform's identify contract version 2.
- Host check: **167 cases passed** (150 before), plus the 4 report hash cases.
- Unreal Engine 5.8 Mac Development editor target of a scratch host project,
  built with `-WarningsAsErrors` (UnrealHeaderTool included) from commit
  26e6c2a: passed. Full `Ravensight` automation run: **218 passed** (201 clean,
  17 with expected warnings), 0 failed, 0 not run, among them the 17
  engine-free identify cases and 8 subsystem identify cases.
- Fake transport only: no live Ravensight service, packaged game or device
  was used. Nothing was published, tagged or deployed.

### Campaign links (same 0.6.0)

- Branch `feat/campaign-link`, on `feat/identify` at 1abf2e8, built to the
  campaign link contract (the JS SDK is the reference). Native only: Unreal
  has no web build, so the game passes the id with `SetCampaignLink`.
- Host check: **173 cases passed** (170 before), plus the 4 report hash
  cases. The 3 new cases run 36 vectors: the id check and `rs_link` read from
  query strings and whole addresses.
- Unreal Engine 5.8 Mac Development editor target of a scratch host project,
  built with `-WarningsAsErrors` (UnrealHeaderTool included) from commit
  21faa33: passed. Full `Ravensight` automation run: **234 passed** (215
  clean, 19 with expected warnings), 0 failed, 0 not run, among them the 3
  engine-free campaign link cases and 10 subsystem campaign link cases (once
  per session, lower case, kept after a failed or token-less answer, a link
  set while the session is on the wire, opt in, opt out, no key, a Playtest
  run, nothing saved).
- Fake transport only: no live Ravensight service, packaged game or device
  was used. Nothing was published, tagged or deployed.

### Release (November 21, 2026)

- Identify, campaign links, the Mac Shipping network note and the device
  model fix (`device.model` without the make) together on main at ffe9ef1.
- Host check: **174 cases passed**, plus the 4 report hash cases.
- Unreal Engine 5.8 Mac Development editor target of a scratch host project,
  built with `-WarningsAsErrors` (UnrealHeaderTool included) from this
  release tree: passed. Full `Ravensight` automation run: **235 passed** (219
  clean, 16 with expected warnings), 0 failed, 0 not run, the device model
  case among them.
- Fake transport only: no live Ravensight service, packaged game or device
  was used.

## 0.7.0: sampled positions for Level heatmaps (November 29, 2026)

Branch `feat/r16-heat`, on main at a630edd (0.6.1), built to the Level
heatmaps contract, phase 3 (the JS SDK 0.13.0 is the reference, except that
1 second is off here, as the server never answers it). Checked with Unreal
Engine 5.8 and Xcode 27.2 on an Apple silicon Mac, in a scratch host project
with the plugin copied under `Plugins/`:

- `Build.sh HostGameEditor Mac Development` with warnings and shadowed
  variables as errors: UHT and the build passed with no warnings, the
  Blueprint delegate form (`FRavensightPositionDelegate`, out parameters)
  included.
- `UnrealEditor-Cmd ... Automation RunTests Ravensight`: 260 tests, 260
  passed (237 clean, 23 with expected warnings), 0 failed. 25 of them are
  new: 10 in `Ravensight.Positions` (engine free) and 15 in
  `Ravensight.Subsystem.sampled positions` (off by default, on from the
  settings and the session answer, a new interval restarts the timer and 0
  stops it, 1 and every other value is off, the 3,600 cap and its reset in a
  new session, before an Opt In yes, an opt-out, no key, the game's switch,
  tracking off on the server, the app in the background, an unset answer, a
  bad position and a gone Blueprint delegate (each warns once), stop and
  shutdown, and the event name and data exactly).
- The automatic error capture case that still expected `rs_severity`
  `warning` for an `Error` line now expects `error`, the 0.6.1 behaviour; it
  failed on 0.6.1 main before this change.
- `RunUAT.sh BuildPlugin -TargetPlatforms=Mac`: succeeded for the editor and
  the game in Development and Shipping, arm64 and x64.
- `bash Tools/host-check/run.sh`: 184 cases, 0 failed.

Not run: iOS and Android targets (the platforms are not installed), a
packaged game, a device, or any live Ravensight service. A C++ getter cannot
throw in an Unreal build (exceptions are off), so the "throwing getter" case
is the unbound Blueprint delegate instead.
