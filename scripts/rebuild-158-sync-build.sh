#!/usr/bin/env bash
# 158 line: sync our overlay fixes into the WSL source tree, re-apply the
# upstream incremental patch stack (idempotent), then incremental build+stage.
# Called by the Windows wrapper (rebuild-158.cmd) through WSL.
#
# Why not just run refresh-158-tree.sh: that script re-applies the migration
# snapshot, whose apply-158-snapshot.py does `git reset --hard` on migration
# repos and wipes already-applied incremental patches. The tree here is
# already healthy, so we only need to (a) rsync overlay, (b) re-apply the
# incremental stack idempotently, (c) build+stage. No snapshot reset.
#
# All text ASCII on purpose: WSL bash under a non-UTF-8 locale has been
# observed to mis-parse multi-byte characters in scripts.
set -uo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO="$(cd "$SCRIPT_DIR/.." && pwd)"
SRC=/home/administrator/chromium-158/src

if [[ ! -d "$SRC" ]]; then
  echo "ERROR: 158 source tree not found: $SRC" >&2
  echo "       Run the one-time prepare .cmd first." >&2
  exit 3
fi

echo "=== [1/3] rsync overlay -> $SRC ==="
rsync -a --checksum --no-times "$REPO/overlay/" "$SRC/" || {
  echo "ERROR: overlay rsync failed" >&2; exit 1;
}
mkdir -p "$(dirname "$SRC")/deps_code/webview"
rsync -a --checksum --no-times "$REPO/external/deps_code/webview/" \
  "$(dirname "$SRC")/deps_code/webview/" || {
  echo "ERROR: deps_code rsync failed" >&2; exit 1;
}

echo "=== [2/3] re-apply upstream 158 incremental patches (idempotent) ==="
bash "$SCRIPT_DIR/apply-158-incremental.sh" "$SRC" || {
  echo "ERROR: incremental patches failed to apply; aborting build" >&2
  exit 1
}

echo "=== [3/3] incremental engine build + stage (.so/paks) ==="
bash "$SCRIPT_DIR/build-stage-158.sh" || {
  echo "ERROR: build/stage failed" >&2; exit 1;
}

echo
echo "=== WSL side DONE. Now run the Windows-side HAP packager. ==="
exit 0
