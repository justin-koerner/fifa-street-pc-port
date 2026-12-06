#!/usr/bin/env bash
# Run a Ghidra script headless against a COPY of the GUI-saved project.
# Usage: GHIDRA_INSTALL_DIR=... JAVA_HOME=... scripts/ghidra-headless.sh <project_dir> <project_name> <Script.java> [args...]
# Why a copy: the project must not be locked by a running GUI, and the project
# owner name must match the creator (-Duser.name). Edit OWNER below if needed.
set -euo pipefail
OWNER="${GHIDRA_PROJECT_OWNER:-${USERNAME:-$USER}}"
SRC="$1"; NAME="$2"; SCRIPT="$3"; shift 3
WORK="$(mktemp -d)"; cp -r "$SRC/$NAME.rep" "$SRC/$NAME.gpr" "$WORK/"
export JAVA_TOOL_OPTIONS="-Duser.name=$OWNER"
"$GHIDRA_INSTALL_DIR/support/analyzeHeadless" "$WORK" "$NAME" -process default.xbe -noanalysis \
  -scriptPath "$(dirname "$0")/../tools/ghidra" -postScript "$SCRIPT" "$@"
