#!/usr/bin/env bash
# Compatibility wrapper: the supported build is the standalone NDK 27 build.
#
# The old build.sh stripped @VintfStability from generated AIDL and rewrote
# reserved transaction codes.  That is no longer needed or safe: the V2
# interface is generated VINTF-stable from aidl/ as-is.
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
exec "$HERE/standalone/build.sh" "$@"
