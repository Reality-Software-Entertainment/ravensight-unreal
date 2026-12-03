# Compile checking this plugin

The plugin was written without an Unreal toolchain and first compiled for
0.2.1, on Unreal Engine 5.8.3 on macOS. This file is what to run first, and
what to look at when something does not build on another version.

There is no `compile-check.sh` for the plugin as a whole on purpose. Unreal C++
cannot be compiled outside the engine: the subsystem and settings headers
depend on generated `.generated.h` files that only UnrealHeaderTool produces.
The engine checks below are the real ones.

The one thing that does run without the engine is `host-check/` (see
[Host check](#host-check) below): the queue, the protocol table, the typed
event builders and health sampler, and their specs, which use no UObject at all.

## The fast path

Put the plugin in a project's `Plugins` folder, then:

```bash
# macOS
/Users/Shared/Epic\ Games/UE_5.8/Engine/Build/BatchFiles/Mac/Build.sh \
  YourProjectEditor Mac Development -project="$PWD/YourProject.uproject" -waitmutex

# Linux
"$UE_ROOT/Engine/Build/BatchFiles/Linux/Build.sh" \
  YourProjectEditor Linux Development -project="$PWD/YourProject.uproject" -waitmutex
```

```bat
:: Windows
"C:\Program Files\Epic Games\UE_5.4\Engine\Build\BatchFiles\Build.bat" ^
  YourProjectEditor Win64 Development -project="%CD%\YourProject.uproject" -waitmutex
```

That runs UnrealHeaderTool over the `UCLASS`, `UPROPERTY`, `UFUNCTION` and
`DECLARE_DYNAMIC_MULTICAST_DELEGATE` declarations first, which is where most
first build problems in a plugin like this one show up, and then compiles.

## Building the plugin on its own

To produce a redistributable build and catch anything project specific:

```bash
"$UE_ROOT/Engine/Build/BatchFiles/RunUAT.sh" BuildPlugin \
  -Plugin="$PWD/Ravensight.uplugin" \
  -Package="$PWD/../RavensightPackaged" \
  -TargetPlatforms=Mac+IOS+Android
```

Each platform in `-TargetPlatforms` must be installed in the engine. Without
the iOS target, use `-TargetPlatforms=Mac`; `Private/IOS/` is then skipped.

## Running the specs

`Source/Ravensight/Private/Tests/RavensightSubsystem.spec.cpp` runs the real
subsystem in a game instance with requests recorded by the transport seam in
`RavensightTransport.h` (Unreal Engine 5.8 or newer).
`RavensightQueue.spec.cpp` covers the queue state machine and `RavensightProtocol.spec.cpp` covers the response table,
`ApiUrl` forms, feedback validation, the lifecycle once-guards, the mobile 30
minute rule, the Playtest sources and a fake transport over the queue. None
needs a network.

```bash
UnrealEditor-Cmd YourProject.uproject \
  -ExecCmds="Automation RunTests Ravensight; Quit" \
  -unattended -nopause -nullrhi -ReportExportPath="$PWD/AutomationReport"
```

`AutomationReport/index.json` has the counts. All specs are wrapped in `#if WITH_DEV_AUTOMATION_TESTS`, so they compile out
of a shipping build entirely.

## Host check

```bash
bash Tools/host-check/run.sh
```

Compiles `RavensightQueue.cpp`, `RavensightProtocol.cpp`,
`RavensightTypedEvents.cpp` and their spec files,
unchanged, with any C++17 compiler (`CXX` overrides `c++`) and
`-Wall -Wextra -Wshadow -Werror`, against stand-in headers in
`host-check/include/` for the handful of engine types they use (`FString`,
`TArray`, `FMath`, `TUniquePtr` and the spec macros), then runs every case.
Where Unreal's semantics matter the stand-ins copy them: `FString` equality and
`EndsWith` ignore case.

It also runs `RavensightUploadHost.spec.cpp` against the header-only upload
host check (`Private/RavensightUploadHost.h`) and every case of the platform's
shared `upload-host-vectors.json`, generated into
`RavensightUploadHostVectors.inl` by `Tools/upload-host-vectors/generate.py`
(run it after copying a new fixture; `run.sh` fails when the file is stale).

Last, it runs `host-check/playtest-pipe.cpp` against the local playtest pipe's
request parser (`Source/RavensightPlaytest/Private/RavensightPlaytestPipe.h`):
every request the CLI sends at protocol 3 (frames, the mouse, mouse look, the
wheel, the gamepad, names and locate) and the lines the module must drop.

This proves the logic, not the build. The subsystem, UnrealHeaderTool,
UnrealBuildTool and the engine's real headers are not involved.

## Known version sensitive lines

If the build fails, look at these before anything else. Each is a spot where an
engine API moved between 5.x releases.

| File | What to check |
| --- | --- |
| `Tests/RavensightQueue.spec.cpp` | `EAutomationTestFlags::EditorContext \| ClientContext \| EngineFilter`. In 5.5 these became a scoped enum and the combined masks were renamed to the `EAutomationTestFlags_` prefix form. The individual flags used here kept their names, but if your version disagrees, swap the expression for whatever `Misc/AutomationTest.h` in your engine declares. |
| `RavensightSubsystem.h` | `#include "Engine/TimerHandle.h"`. On an older 5.0 install this may need to be `#include "Engine/EngineTypes.h"`. |
| `RavensightSubsystem.cpp` | `Request->SetTimeout(RequestTimeoutSeconds)`. Present since 4.26. If your HTTP module predates it, delete the line: the module wide timeout still applies. |
| `RavensightSubsystem.cpp` | `TryGetStringField` / `TryGetBoolField` / `TryGetNumberField` take an `FStringView` from 5.4 onward and an `FString` before that. `TEXT("...")` binds to both, so this should be fine either way. |
| `RavensightSubsystem.cpp` | `FGuid::NewGuid().ToString(EGuidFormats::DigitsWithHyphensLower)`. If the enumerator is missing, `EGuidFormats::Digits` is equivalent for our purposes. |
| `RavensightSubsystem.cpp` | `FHttpModule::Get().GetHttpManager().Tick(0.0f)` in `PumpUntilIdle`, the bounded quit flush. `FHttpManager::Tick(float)` is the manager's ticker override; if your version makes it inaccessible, `GetHttpManager().Flush(...)` with your engine's flush reason is the alternative, though it is not bounded by our 1.5 seconds. |
| `RavensightSubsystem.cpp` | `FPlatformMisc::GetEnvironmentVariable(const TCHAR*)` returning `FString` (UE5 form), and `FParse::Value(FCommandLine::Get(), ..., FString&, false)` for the Playtest sources. |
| `RavensightSubsystem.cpp` | `GConfig->SetBool` / `GetBool` / `SetString` / `GetString` / `Flush` against `GGameUserSettingsIni`, for the saved opt-out and the mobile background marker. |
| `RavensightProtocol.cpp` | `TArray::ContainsByPredicate` with `FString::Equals(..., ESearchCase::CaseSensitive)`. |
| `Ravensight.Build.cs` | The `HTTP` module is spelled in caps. `Http` also resolves on some versions but caps is the safe form. |

## What was verified in Unreal

The upload host check (Unreleased), on 2026-11-29, the same way (Unreal
Engine 5.8, a scratch host project with the plugin under `Plugins/`, warnings
and shadowed variables as errors): the editor target built; `Automation
RunTests Ravensight` ran 245 tests, 245 passed (19 with expected warnings),
including every upload host case and three Player Report cases on the fake
transport (refused addresses send nothing, a 3xx and a followed redirect are
`upload_failed`). That run includes the error capture case corrected in a
separate commit to expect severity `error` for a log line at Error, as
0.6.1 sends and as the Godot SDK sends for an engine error line. `bash Tools/host-check/run.sh` ran 182 cases, 0 failed. Real
redirects through each platform's HTTP backend were not exercised.

Automatic error capture (Unreleased), on 2026-11-06, the same way (Unreal
Engine 5.8, a scratch host project with the plugin under `Plugins/`, warnings
and shadowed variables as errors): the editor target built with no warnings;
`Automation RunTests Ravensight` ran 164 tests, 164 passed (13 with expected
warnings), including six subsystem cases that log real lines to `GLog` and
raise a real `ensure`, with requests on the fake transport (no network);
`bash Tools/host-check/run.sh` ran 128 cases, 0 failed, including every case
of the platform's shared scrub fixture. The Blueprint script exception hook
compiled but was not raised in a test. After the review round, `Build.sh
HostGame Mac Shipping` (`NO_LOGGING`) compiled and linked the plugin with
warnings as errors; Xcode's app finalization step then failed, as for
0.2.1, so no Shipping app was launched. The editor suite ran 164 again, 164
passed.


For 0.3.0, on 2026-10-16, the same way (Unreal Engine 5.8, Xcode 27.0, a
scratch host project with the plugin copied under `Plugins/`): the editor
target built with warnings and shadowed variables as errors, with no
warnings; `RunUAT.sh BuildPlugin -TargetPlatforms=Mac` succeeded for the
editor and the game in Development and Shipping; `Automation RunTests
Ravensight` ran 99 tests, 99 passed; `bash Tools/host-check/run.sh` ran 74
cases, 0 failed. The host check's stand-in `FString` gained `operator[]`,
`AppendChar` and `+=`, and `FMath` gained `FRand`, for the new
`RavensightProtocol` helpers and the queue's jitter.

The 0.2.1 record:

For 0.2.1, on 2026-10-10, with Unreal Engine 5.8.3 and Xcode 27.0 on an
Apple silicon Mac, in a scratch C++ host project with the plugin under
`Plugins/`:

* `Build.sh HostGameEditor Mac Development` with `bWarningsAsErrors` and
  shadowed variables as errors (`bOverrideBuildEnvironment`, since an
  installed engine refuses changed warning levels otherwise): no warnings,
  no errors. No line in the table below needed a change on 5.8.3.
* `Build.sh HostGame Mac Development` and `Shipping`: compiled and linked.
  Xcode's `.app` finalization step then failed in the generated scheme's
  "Touch UBT generated tiles" script, an engine and Xcode 27 matter, so no
  `.app` was launched.
* `RunUAT.sh BuildPlugin -TargetPlatforms=Mac`: succeeded, editor and game,
  arm64 and x64.
* `UnrealEditor-Cmd HostGame.uproject -ExecCmds="Automation RunTests
  Ravensight; Quit" -unattended -nopause -nullrhi`: 78 tests, 78 passed.
* The editor needs Xcode's Metal toolchain to start
  (`xcodebuild -downloadComponent MetalToolchain` if
  `xcrun -sdk macosx metal --version` fails).
* `Private/IOS/RavensightIOSBackgroundTask.mm` was not built: the iOS target
  platform was not installed. It was syntax checked with
  `xcrun -sdk iphoneos clang++ -fsyntax-only` against stand-in headers.

## What was verified without a toolchain

For 0.2.0, on 2026-10-10:

* `bash Tools/host-check/run.sh` with Apple clang 21.0.0: the queue, the
  protocol table and both specs compiled with `-Wshadow -Werror` and ran, 66
  cases, 0 failed. It caught one real defect on the way: a parameter that
  shadowed a new queue member, which the engine's own shadowing check would
  also have refused.
* A script check that every member function declared in
  `RavensightSubsystem.h` has a definition in `RavensightSubsystem.cpp`.
* Every request path, header name, status code and JSON field name was read
  against the server's ingest routes.
* No em dashes or en dashes anywhere, per house style.

What that does not cover: UnrealHeaderTool's rules for Blueprint exposed
signatures, the subsystem against the engine's actual headers, and anything at
run time in the editor or a packaged build. Those need a real build.

## 0.3.1 held config candidate

The October 17, 2026 config candidate was built with the installed UE 5.8.3
editor target and Xcode 27, with warnings as errors. UHT and linking passed.
The full editor automation suite passed 134 cases (125 clean, 9 expected-warning
cases); the engine-free check passed 106. Config specs cover the request lifecycle,
strict getters, conditional requests, consent, stale identity responses and exposure
labels at enqueue time. No packaged game or physical device run is implied.
See `HELD_RELEASE_VALIDATION.md`; all publication remains held.
