#!/usr/bin/env bash
# 159 line: sync our overlay fixes into the WSL source tree (EXCLUDING the
# 26 clobber files), re-apply the 159 incremental patch stack idempotently,
# then incremental build + stage. Called by the Windows wrapper
# (one-click rebuild-159.cmd) through WSL.
#
# Why exclude clobber files: config/clobber-159.txt lists files that exist as
# full-file copies in our (158-era) overlay AND are touched by the upstream
# migration-159/chromium.patch. Those paths must keep the newer 159 version
# produced by the migration patch; copying our stale overlay copies over them
# would revert 159 APIs. prepare-local-159.sh uses the same exclusion.
#
# Why re-apply incremental patches: rsync is idempotent but a re-prepare or a
# git reset can drop the incremental stack; apply_inc below is reverse-check
# idempotent, so already-applied patches are skipped, not double-applied.
#
# The bottom-crop fix (GetOhosReservedHeight returns {0,true}) is a local-only
# patch on a clobber file; it is applied here and ALSO injected idempotently by
# build-159-now.sh, so it survives re-prepare either way.
#
# All text ASCII on purpose: WSL bash under a non-UTF-8 locale has been
# observed to mis-parse multi-byte characters in scripts.
set -uo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO="$(cd "$SCRIPT_DIR/.." && pwd)"
SRC=/home/administrator/chromium-159/src
STAGE="$REPO/build-status/migration-159"
CLOBBER_CFG="$REPO/config/clobber-159.txt"

if [[ ! -d "$SRC" ]]; then
  echo "ERROR: 159 source tree not found: $SRC" >&2
  echo "       Run the one-time prepare .cmd first." >&2
  exit 3
fi
if [[ ! -f "$CLOBBER_CFG" ]]; then
  echo "ERROR: clobber config missing: $CLOBBER_CFG" >&2
  exit 3
fi

# Build the rsync exclude list, stripping comments/blank lines and CR.
mkdir -p "$STAGE/config"
clobber_plain="$STAGE/config/clobber-159.plain.txt"
clobber_excl="$STAGE/config/clobber-159.exclude.txt"
grep -v '^[[:space:]]*#' "$CLOBBER_CFG" | grep -v '^[[:space:]]*$' \
  | tr -d '\r' > "$clobber_plain"
sed 's|^|/|' "$clobber_plain" > "$clobber_excl"
echo "=== [1/4] rsync overlay -> $SRC (excluding $(wc -l < "$clobber_plain") clobber files) ==="
rsync -a --checksum --no-times --exclude-from="$clobber_excl" \
  "$REPO/overlay/" "$SRC/" || {
  echo "ERROR: overlay rsync failed" >&2; exit 1;
}
mkdir -p "$(dirname "$SRC")/deps_code/webview"
if [[ -d "$REPO/external/deps_code/webview" ]]; then
  rsync -a --checksum --no-times "$REPO/external/deps_code/webview/" \
    "$(dirname "$SRC")/deps_code/webview/" || {
    echo "ERROR: deps_code rsync failed" >&2; exit 1;
  }
fi

# Idempotent patch application: skip if already applied, fail if neither
# direction applies (the tree diverged and needs manual attention).
apply_inc() {
  local patch="$1" target="${2:-$SRC}" name
  name="$(basename "$patch")"
  if [[ ! -s "$patch" ]]; then
    echo "     ERROR: patch missing: $patch" >&2
    return 1
  fi
  # git apply reads a patch verbatim: a CRLF copy (Windows checkout) never
  # matches this LF tree, so both directions fail. Normalize a temp copy.
  if ! tr -d '\r' < "$patch" | cmp -s - "$patch"; then
    local clean
    clean="$(mktemp)"
    tr -d '\r' < "$patch" > "$clean"
    patch="$clean"
  fi
  if git -C "$target" apply --reverse --check "$patch" 2>/dev/null; then
    echo "     already applied: $name"
    return 0
  fi
  if git -C "$target" apply --check "$patch" 2>/dev/null; then
    git -C "$target" apply "$patch"
    echo "     applied: $name"
    return 0
  fi
  echo "     ERROR: cannot apply $name (tree differs)" >&2
  return 1
}

echo "=== [2/4] re-apply 159 incremental patches (idempotent) ==="
P="$STAGE/patches"
apply_inc "$P/ohos-device-trust-159.patch" || exit 1
apply_inc "$P/ohos-perf-wave1b2-159.patch" || exit 1
apply_inc "$P/ohos-perf-wave2b-5-159.patch" || exit 1
apply_inc "$P/ohos-perf-wave3-159.patch" || exit 1
apply_inc "$P/ohos-perf-wave3-dawn-159.patch" "$SRC/third_party/dawn" || exit 1
apply_inc "$P/ohos-perf-wave3-angle-159.patch" "$SRC/third_party/angle" || exit 1
apply_inc "$P/ohos-perf-wave4-159.patch" || exit 1
apply_inc "$P/ohos-perf-wave4-dawn-159.patch" "$SRC/third_party/dawn" || exit 1
# Extension Origin: upstream ships the patch file but no script applies it;
# our 158 tree has it. Keep it in the 159 stack (idempotent via apply_inc).
apply_inc "$REPO/patches/ohos-extension-origin.patch" || exit 1
# Allow user extensions on single-process phones (upstream 159 pauses them).
apply_inc "$REPO/patches/ohos-allow-extensions-single-process-159.patch" || exit 1
apply_inc "$REPO/patches/ohos-bottom-crop-159.patch" || exit 1
# Restore the single-process protections 159 upstream dropped (extension page
# commits, bad-message handling, CPSP checks, extension ProcessMap).
apply_inc "$REPO/patches/ohos-single-process-restore-159.patch" || exit 1
# Keep renderer full-screen while bars exist (fixed elements stay put).
apply_inc "$REPO/patches/ohos-shrink-renderer-false-159.patch" || exit 1
# Count inner overflow containers in the scrollable probe.
apply_inc "$REPO/patches/ohos-spa-scrollable-159.patch" || exit 1
# Do not CHECK-crash on WebUI JS template replacement failures; serve the raw
# resource instead (fixes the chrome://settings/ address-bar SIGTRAP).
apply_inc "$REPO/patches/ohos-webui-template-js-fallback-159.patch" || exit 1
# Keep the successfully replaced prefixes when a JS block fails, so WebUI
# strings stay translated instead of showing raw $i18n{...} placeholders.
# Different file from the fallback patch, so both stack cleanly.
apply_inc "$REPO/patches/ohos-webui-template-partial-js-159.patch" || exit 1
# OHOS fingers omit contact dimensions on accurate touchscreens: keep the
# normal tap slop for FINGER while STYLUS keeps expanded slop (PR #16 semantics).
apply_inc "$REPO/patches/ohos-finger-normal-tap-slop-159.patch" || exit 1
# Align appearance-page GRIT <if> conditions with OHOS C++ guards so the Linux
# GTK/Qt/Classic keys are not baked into the JS template on OHOS.
apply_inc "$REPO/patches/ohos-settings-appearance-grit-159.patch" || exit 1
# Give OHOS a placeholder-free proxy hint on the network error page (GRIT
# is_linux matched OHOS while localized_error.cc's IS_LINUX guard did not).
apply_inc "$REPO/patches/ohos-errorpage-proxy-hint-159.patch" || exit 1
# Report Chromium's security_state::SecurityLevel in the browser state snapshot.
apply_inc "$REPO/patches/ohos-security-level-159.patch" || exit 1
apply_inc "$REPO/patches/ohos-force-enable-zoom-159.patch" || exit 1
# OHOS live pages follow the pushed web NativeTheme instead of the unsynced
# WebContents ColorProviderSource (theme switch + navigation first frame).
apply_inc "$REPO/patches/ohos-theme-sync-159.patch" || exit 1
apply_inc "$REPO/patches/ohos-web-contents-bg-159.patch" || exit 1
echo "=== [2/4] incremental patches done ==="

echo "=== [3/4] incremental engine build + stage (.so/paks) ==="
bash "$SCRIPT_DIR/build-stage-159.sh" || {
  echo "ERROR: build/stage failed" >&2
  exit 1;
}

echo
echo "=== [4/4] WSL side DONE. Now run the Windows-side HAP packager. ==="
echo "    scripts\\package-159-hap.cmd [release]"
exit 0
