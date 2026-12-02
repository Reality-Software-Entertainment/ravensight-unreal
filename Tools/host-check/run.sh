#!/usr/bin/env bash
# Compiles FRavensightQueue, RavensightProtocol, RavensightTypedEvents,
# RavensightErrorCapture, RavensightIdentify, RavensightCampaignLink,
# RavensightPositions, the header-only upload host check and their automation
# specs with a plain C++17 compiler against the stand-in headers in include/, then runs the specs. This is a host check of the engine-free logic
# only. It is not an Unreal build: the subsystem, UnrealHeaderTool and
# UnrealBuildTool are not involved. See Tools/README.md.
set -euo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
SRC="$ROOT/Source/Ravensight"
OUT="${TMPDIR:-/tmp}/ravensight-host-check"
CXX="${CXX:-c++}"

mkdir -p "$OUT"
python3 "$HERE/../scrub-vectors/generate.py" --check
python3 "$HERE/../identify-vectors/generate.py" --check
python3 "$HERE/../upload-host-vectors/generate.py" --check
"$CXX" -std=c++17 -Wall -Wextra -Wshadow -Werror \
  -I"$HERE/include" -I"$SRC/Public" \
  "$SRC/Private/RavensightQueue.cpp" \
  "$SRC/Private/RavensightProtocol.cpp" \
  "$SRC/Private/RavensightTypedEvents.cpp" \
  "$SRC/Private/RavensightDelivery.cpp" \
  "$SRC/Private/RavensightErrorCapture.cpp" \
  "$SRC/Private/RavensightIdentify.cpp" \
  "$SRC/Private/RavensightCampaignLink.cpp" \
  "$SRC/Private/RavensightPositions.cpp" \
  "$SRC/Private/Tests/RavensightQueue.spec.cpp" \
  "$SRC/Private/Tests/RavensightProtocol.spec.cpp" \
  "$SRC/Private/Tests/RavensightTypedEvents.spec.cpp" \
  "$SRC/Private/Tests/RavensightConfig.spec.cpp" \
  "$SRC/Private/Tests/RavensightDelivery.spec.cpp" \
  "$SRC/Private/Tests/RavensightQueueFile.spec.cpp" \
  "$SRC/Private/Tests/RavensightErrorCapture.spec.cpp" \
  "$SRC/Private/Tests/RavensightIdentify.spec.cpp" \
  "$SRC/Private/Tests/RavensightCampaignLink.spec.cpp" \
  "$SRC/Private/Tests/RavensightUploadHost.spec.cpp" \
  "$SRC/Private/Tests/RavensightPositions.spec.cpp" \
  "$HERE/main.cpp" \
  -o "$OUT/host-check"

"$OUT/host-check"

"$CXX" -std=c++17 -Wall -Wextra -Werror "$HERE/report-hash.cpp" -o "$OUT/report-hash"
"$OUT/report-hash"

# The pause hook core against the shared vectors (std C++ only).
"$CXX" -std=c++17 -Wall -Wextra -Wshadow -Werror "$HERE/pause-hook.cpp" -o "$OUT/pause-hook"
"$OUT/pause-hook" "$ROOT/Source/Ravensight/Private/Tests/Fixtures/pause-hook-vectors.json"

# The local playtest pipe's request parser (RavensightPlaytest module).
"$CXX" -std=c++17 -Wall -Wextra -Wshadow -Werror "$HERE/playtest-pipe.cpp" -o "$OUT/playtest-pipe"
"$OUT/playtest-pipe"
