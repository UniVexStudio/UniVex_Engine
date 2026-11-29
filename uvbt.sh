#!/usr/bin/env bash
# Legacy launcher: the build tool is AEBT now. Kept for one release so existing scripts keep working.
exec "$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)/aebt.sh" "$@"
