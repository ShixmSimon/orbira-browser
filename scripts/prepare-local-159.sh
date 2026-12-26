#!/usr/bin/env bash
# prepare-local-159.sh - bootstrap /home/administrator/chromium-159/src at the
# Chromium 159 pin (159.0.8154.102 / ae6123d9) from the existing 158 tree.
#
# Run from the chromium-hmos-158 repo root, after fetching the upstream branch:
#   git -c http.proxy=http://127.0.0.1:7890 fetch upstream hmos-159-adapter
#   bash scripts/prepare-local-159.sh
#
# Why not upstream's own scripts:
#   * scripts/prepare-chromium-159.sh is a CI shim: it hard-checks
#     GITHUB_REF_NAME, hard-requires /root/chromium-159/src, requires /root to
#     be a separate mount, and contains no download logic at all.
#   * scripts/apply-159-snapshot.py -> pinned_snapshot.py:12 hard-rejects any
#     tree that is not literally /root/chromium-159/src.
#   * scripts/ci-incremental-build.sh:46 repeats the same /root guard.
#   So this script reimplements the same steps for a /home/administrator tree
#   and keeps the checksum/revision validation that matters.
#
# Difference from prepare-local-158.sh: the overlay rsync here EXCLUDES the 26
# full-file copies listed in config/clobber-159.txt. Those files are touched by
# patches/migration-159/chromium.patch, so copying our 158-era versions over
# them would silently revert the 159 adaptation. They are reported at the end
# and must be re-anchored by hand.
set -euo pipefail

readonly repo_root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
readonly root="${CHROMIUM_159_ROOT:-/home/administrator/chromium-159}"
readonly src="${root}/src"
readonly seed_src="${CHROMIUM_158_SRC:-/home/administrator/chromium-158/src}"
readonly seed_root="$(dirname "$seed_src")"
readonly revision="${CHROMIUM_REVISION:-ae6123d9913418135bb46a44cb8ceaea1f626601}"
readonly upstream_ref="${CHROMIUM_159_REF:-upstream/hmos-159-adapter}"
readonly stage="${repo_root}/build-status/migration-159"

die() { echo "ERROR: $*" >&2; exit 1; }

# Non-interactive WSL shells do not read ~/.bashrc, so git/gclient would hit
# GitHub without a proxy and time out. Only inject when nothing is set.
if [[ -z "${http_proxy:-}" && -z "${https_proxy:-}" ]]; then
  if (exec 3<>/dev/tcp/127.0.0.1/7890) 2>/dev/null; then
    exec 3>&- 2>/dev/null || true
    export http_proxy=http://127.0.0.1:7890
    export https_proxy=http://127.0.0.1:7890
    export no_proxy=localhost,127.0.0.1,::1,mirrored
    echo "     proxy auto-enabled: http://127.0.0.1:7890"
  else
    echo "WARNING: no http_proxy and 127.0.0.1:7890 unreachable." >&2
    echo "         git/gclient may time out; start Clash first." >&2
  fi
fi

# gclient's own stall detector only prints warnings and never exits. A dead
# proxy is therefore indistinguishable from a slow sync and can hang attempt 1
# forever. Probe GitHub once so the log records which case it is.
probe_github() {
  local code=""
  if command -v curl >/dev/null 2>&1; then
    code=$(curl -sS --max-time 25 -o /dev/null -w '%{http_code}' \
      'https://github.com/chromium/chromium.git/info/refs?service=git-upload-pack' \
      2>/dev/null || true)
  fi
  echo "${code:-000}"
}

# ---------------------------------------------------------------- stage 0
[[ -d "$seed_src/.git" && -f "$seed_root/.gclient" ]] || die \
  "158 seed tree not found: $seed_src (need .git there and .gclient in its parent)"
git -C "$repo_root" rev-parse --verify "$upstream_ref" >/dev/null 2>&1 || die \
  "ref $upstream_ref not found; run: git -C $repo_root fetch upstream hmos-159-adapter"

mkdir -p "$root" "$stage" "$repo_root/build-status"
exec > >(tee -a "$repo_root/build-status/preparation-159-local.log") 2>&1

echo "=== prepare-local-159.sh @ $(date '+%Y-%m-%d %H:%M:%S') ==="
echo "    seed : $seed_src"
echo "    dest : $src"
echo "    pin  : $revision"
echo

# ---------------------------------------------------------------- stage 1
# Export the 159 migration assets straight from the fetched upstream branch so
# the 158 working tree stays untouched.
if [[ ! -f "$stage/config/engines/159.json" ]]; then
  echo "[1/9] exporting migration assets from $upstream_ref"
  git -C "$repo_root" archive "$upstream_ref" \
    patches/migration-159 \
    patches/ohos-device-trust-159.patch \
    patches/ohos-perf-wave1b2-159.patch \
    patches/ohos-perf-wave2b-5-159.patch \
    patches/ohos-perf-wave3-159.patch \
    patches/ohos-perf-wave3-dawn-159.patch \
    patches/ohos-perf-wave3-angle-159.patch \
    patches/ohos-perf-wave4-159.patch \
    patches/ohos-perf-wave4-dawn-159.patch \
    scripts/setup-adblock-rust.sh \
    config/engines/159.json \
    config/args.plan_kirin_pc.gn | tar -x -C "$stage"
  echo "[1/9] migration assets exported to $stage"
else
  echo "[1/9] migration assets already exported (skip)"
fi

# Build the rsync exclude list from config/clobber-159.txt (drop comments).
# tr -d '\r' matters: git may check this file out with CRLF, and a trailing \r
# would make every rsync exclude pattern miss.
grep -v '^[[:space:]]*#' "$repo_root/config/clobber-159.txt" | grep -v '^[[:space:]]*$' \
  | tr -d '\r' > "$stage/clobber-list.txt"
sed 's|^|/|' "$stage/clobber-list.txt" > "$stage/clobber-exclude.txt"

# ---------------------------------------------------------------- stage 2
if [[ ! -f "$root/.seed-complete" ]]; then
  echo "[2/9] seeding 159 tree from 158 (excluding out/ and .git)"
  mkdir -p "$src"
  rsync -a --info=progress2 --exclude='/out/' --exclude='/.git/' "$seed_src/" "$src/"
  if [[ ! -d "$src/.git" ]]; then
    rm -rf "$root/git-seed"
    git clone --no-hardlinks --no-checkout "$seed_src" "$root/git-seed"
    mv "$root/git-seed/.git" "$src/.git"
    rmdir "$root/git-seed"
  fi
  cp "$seed_root/.gclient" "$root/.gclient"
  git -C "$src" remote set-url origin https://github.com/chromium/chromium.git
  touch "$root/.seed-complete"
  echo "[2/9] seed done"
else
  echo "[2/9] seed already done (skip)"
fi

# ---------------------------------------------------------------- stage 3
if [[ ! -f "$root/.deps-$revision" ]]; then
  readonly tools="$root/depot_tools"
  if [[ ! -f "$tools/.ohos-bootstrap-ready" ]]; then
    mkdir -p "$tools"
    rsync -a "$seed_src/third_party/depot_tools/" "$tools/"
    tools_revision=$(python3 - "$src/DEPS" <<'PY'
import re, sys
from pathlib import Path
s = Path(sys.argv[1]).read_text()
s = s[s.index("'src/third_party/depot_tools':"):]
print(re.search(r'[0-9a-f]{40}', s).group())
PY
    )
    git -C "$tools" -c gc.auto=0 fetch --depth=1 origin "$tools_revision"
    git -C "$tools" reset --hard "$tools_revision"
    touch "$tools/.ohos-bootstrap-ready"
  fi
  export PATH="$tools:$PATH"
  export DEPOT_TOOLS_UPDATE=0
  export DEPOT_TOOLS_METRICS=0

  clean_stale_locks() {
    find "$root/depot_tools" -name '*.locked' -delete 2>/dev/null || true
  }

  rm -f "$src/.git/index.lock" 2>/dev/null || true
  if [[ "$(git -C "$src" rev-parse HEAD 2>/dev/null)" != "$revision" ]]; then
    echo "     pre-sync src: fetch --depth=1 origin $revision"
    git -C "$src" -c gc.auto=0 fetch --depth=1 origin "$revision"
    git -C "$src" reset --hard "$revision"
  fi
  sed -i 's#https://chromium.googlesource.com/chromium/src.git#https://github.com/chromium/chromium.git#' "$root/.gclient"

  echo "[3/9] gclient sync to 159 pin ($revision)"
  gh_code=$(probe_github)
  echo "     github probe: HTTP $gh_code"
  [[ "$gh_code" == "200" ]] || echo "WARNING: github probe returned HTTP $gh_code; sync will likely stall" >&2

  sync_ok=0
  readonly sync_limit="${SYNC_TIMEOUT_SECONDS:-2700}"
  readonly logfile="$repo_root/build-status/preparation-159-local.log"
  for try in 1 2 3; do
    clean_stale_locks
    extra=""
    [[ "$try" -ge 2 ]] && extra="--verbose"
    stalls_before=$(grep -ac 'STALL DETECTED' "$logfile" 2>/dev/null || echo 0)
    stalls_before=${stalls_before:-0}
    echo "     attempt $try/3 (timeout ${sync_limit}s, verbose=${extra:+yes}) ..."

    # timeout runs gclient in its own process group, so TERM reaches all workers.
    timeout --signal=TERM --kill-after=60s "$sync_limit" \
      bash -c 'cd "$1"; shift; exec gclient sync "$@"' _ "$root" \
      --nohooks --noprehooks --no-history --shallow --jobs=8 --reset --force -D \
      --revision "src@$revision" $extra &
    tpid=$!

    # gclient prints STALL DETECTED every 5 silent minutes but never exits.
    # Three consecutive stalls means 15 min with no progress: kill this attempt
    # so the retry loop actually advances instead of hanging forever.
    (
      while kill -0 "$tpid" 2>/dev/null; do
        sleep 20
        stalls_now=$(grep -ac 'STALL DETECTED' "$logfile" 2>/dev/null || echo 0)
        stalls_now=${stalls_now:-0}
        if (( stalls_now - stalls_before >= 3 )); then
          echo "     WATCHDOG: 3 stalls in this attempt, killing sync (pid $tpid)" >&2
          kill -TERM "$tpid" 2>/dev/null || true
          break
        fi
      done
    ) &
    wpid=$!

    rc=0
    wait "$tpid" || rc=$?
    kill "$wpid" 2>/dev/null || true
    wait "$wpid" 2>/dev/null || true
    if [[ "$rc" -eq 0 ]]; then
      sync_ok=1
      break
    fi
    echo "     attempt $try/3 exited with rc=$rc"
    sleep 3
  done
  [[ "$sync_ok" -eq 1 ]] || die "gclient sync failed 3x (last stall/timeout). Diagnose manually:
     cd $root && gclient sync --nohooks --noprehooks --no-history --shallow --jobs=8 --reset --force -D --revision src@$revision --verbose
     Override per-attempt limit with SYNC_TIMEOUT_SECONDS=<seconds> (default 2700)."
  touch "$root/.deps-$revision"
  echo "[3/9] DEPS synced @ $revision"
else
  echo "[3/9] DEPS already synced (skip)"
fi

# ---------------------------------------------------------------- stage 4
mkdir -p "$src/ohos_sdk"
rsync -a "$seed_src/ohos_sdk/" "$src/ohos_sdk/"
echo "[4/9] private SDK links restored"

# ---------------------------------------------------------------- stage 5
# Same logic as upstream pinned_snapshot.apply(), minus the /root path guard.
python3 - "$src" "$stage" <<'PY'
import hashlib, json, subprocess, sys
from pathlib import Path

src = Path(sys.argv[1]).resolve()
stage = Path(sys.argv[2]).resolve()
patches = stage / "patches" / "migration-159"
manifest = json.loads((patches / "manifest.json").read_text())
pin = json.loads((stage / "config" / "engines" / "159.json").read_text())

if manifest["target_revision"] != pin["revision"]:
    sys.exit("patch manifest does not match config/engines/159.json")

pending = []
for entry in manifest["repositories"]:
    target = src / entry["path"]
    git = ["git", "-C", str(target)]
    revision = subprocess.check_output(git + ["rev-parse", "HEAD"], text=True).strip()
    if revision != entry["source_base"]:
        sys.exit(f"dependency revision mismatch in {target}: {revision} != {entry['source_base']}")
    patch = patches / entry["patch"]
    if hashlib.sha256(patch.read_bytes()).hexdigest() != entry["sha256"]:
        sys.exit(f"patch checksum mismatch: {patch}")
    already = subprocess.run(
        git + ["apply", "--cached", "--reverse", "--check", str(patch)],
        capture_output=True)
    if already.returncode == 0:
        print(f"     already applied: {entry['patch']}")
        continue
    subprocess.run(git + ["apply", "--index", "--check", str(patch)], check=True)
    pending.append((git, patch))

for git, patch in pending:
    subprocess.run(git + ["apply", "--index", "--whitespace=nowarn", str(patch)], check=True)
    print(f"     applied: {patch.name}")
PY
echo "[5/9] migration-159 snapshot applied"

# ---------------------------------------------------------------- stage 6
echo "[6/9] syncing overlay (clobber files excluded)"
rsync -a --checksum --no-times --exclude-from="$stage/clobber-exclude.txt" \
  "$repo_root/overlay/" "$src/"
mkdir -p "$root/deps_code/webview"
if [[ -d "$repo_root/external/deps_code/webview" ]]; then
  rsync -a --checksum --no-times "$repo_root/external/deps_code/webview/" "$root/deps_code/webview/"
fi

# Report which clobber files actually exist in our overlay (the ones skipped).
: > "$stage/clobber-skipped.txt"
while IFS= read -r f; do
  [[ -f "$repo_root/overlay/$f" ]] && echo "$f" >> "$stage/clobber-skipped.txt"
done < "$stage/clobber-list.txt"
echo "[6/9] overlay synced; $(wc -l < "$stage/clobber-skipped.txt") clobber files skipped"

# ---------------------------------------------------------------- stage 7
# 159 incremental patches, same order as upstream ci-incremental-build.sh:303.
apply_inc() {
  local patch="$1" target="${2:-$src}" name
  name="$(basename "$patch")"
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

P="$stage/patches"
echo "[7/9] applying 159 incremental patches"
apply_inc "$P/ohos-device-trust-159.patch"
apply_inc "$P/ohos-perf-wave1b2-159.patch"
apply_inc "$P/ohos-perf-wave2b-5-159.patch"
apply_inc "$P/ohos-perf-wave3-159.patch"
apply_inc "$P/ohos-perf-wave3-dawn-159.patch" "$src/third_party/dawn"
apply_inc "$P/ohos-perf-wave3-angle-159.patch" "$src/third_party/angle"
apply_inc "$P/ohos-perf-wave4-159.patch"
apply_inc "$P/ohos-perf-wave4-dawn-159.patch" "$src/third_party/dawn"
# Extension Origin: upstream 159 ships this patch file in its repo but neither
# the archive export above nor the incremental stack applies it. Our 158 tree
# has it applied (reverse-check rc=0), so carry it forward explicitly. It is
# idempotent via apply_inc; applying twice is a no-op.
apply_inc "$repo_root/patches/ohos-extension-origin.patch"
# Allow user/unpacked extensions on phones. Upstream 159 pauses all user
# extensions in single-process mode (AreUserExtensionsPaused()); HarmonyOS
# phones always run single-process, so that would disable extensions entirely.
# Our 158 line had no such gate. Force the gate off (idempotent via apply_inc).
apply_inc "$repo_root/patches/ohos-allow-extensions-single-process-159.patch"
# Local-only patch (not shipped upstream, so not in the archive above): our
# bottom-crop fix returns {0,true} from GetOhosReservedHeight instead of the
# upstream shrink-dependent value. render_widget_host_view_aura.cc is a clobber
# file, so the overlay copy is skipped and this is the only way the fix lands.
# Fails loudly: a tree silently missing this would ship a bottom strip again.
apply_inc "$repo_root/patches/ohos-bottom-crop-159.patch"
# Restore single-process protections that 159 upstream dropped when it chose to
# pause extensions in single-process mode: extension page commits, bad-message
# handling, CPSP URL/origin checks and the extension ProcessMap. Without these
# an extension options page is refused (and in single-process mode kills the
# browser). Re-anchored from the 158 migration patch for the 159 tree.
apply_inc "$repo_root/patches/ohos-single-process-restore-159.patch"
# Do not CHECK-crash when WebUI JS template replacement fails (e.g. an
# unresolved $i18n key); serve the raw resource instead.
apply_inc "$repo_root/patches/ohos-webui-template-js-fallback-159.patch"
# Keep already-replaced JS prefixes on a failed block so WebUI strings stay
# translated instead of showing raw $i18n{...} placeholders. Different file
# from the fallback patch, so both stack cleanly.
apply_inc "$repo_root/patches/ohos-webui-template-partial-js-159.patch"
# OHOS fingers omit contact dimensions on accurate touchscreens: keep the
# normal tap slop for FINGER while STYLUS keeps expanded slop (PR #16 semantics).
apply_inc "$repo_root/patches/ohos-finger-normal-tap-slop-159.patch"
# Align appearance-page GRIT <if> conditions with OHOS C++ guards.
apply_inc "$repo_root/patches/ohos-settings-appearance-grit-159.patch"
# Give OHOS a placeholder-free proxy hint on the network error page.
apply_inc "$repo_root/patches/ohos-errorpage-proxy-hint-159.patch"
# Report Chromium's security_state::SecurityLevel in the browser state snapshot.
apply_inc "$repo_root/patches/ohos-security-level-159.patch"
# Expose a shell-controlled force-enable-zoom pref on OHOS.
apply_inc "$repo_root/patches/ohos-force-enable-zoom-159.patch"
echo "[7/9] incremental patches done"

if [[ -f "$stage/scripts/setup-adblock-rust.sh" ]]; then
  echo "[7b/9] setting up adblock rust toolchain"
  bash "$stage/scripts/setup-adblock-rust.sh" || echo "WARNING: setup-adblock-rust.sh failed; build may miss libadblock.so" >&2
fi

# ---------------------------------------------------------------- stage 8
readonly out_dir="$src/out/plan_kirin_pc"
mkdir -p "$out_dir"
if [[ ! -f "$out_dir/args.gn" ]]; then
  cp "$stage/config/args.plan_kirin_pc.gn" "$out_dir/args.gn"
fi
echo "[8/9] args.gn ready ($out_dir)"

# ---------------------------------------------------------------- stage 9
echo "[9/9] done"
echo
echo "159 source tree ready: $src @ $revision"
echo
if [[ -s "$stage/clobber-skipped.txt" ]]; then
  echo "WARNING: $(wc -l < "$stage/clobber-skipped.txt") files were NOT copied from overlay"
  echo "         (they are touched by chromium.patch; copying them would revert the"
  echo "         159 adaptation). Re-anchor each one by hand:"
  sed 's/^/           /' "$stage/clobber-skipped.txt"
  echo
  echo "         List: $stage/clobber-skipped.txt"
  echo
fi
echo "Next:"
echo "  1. Re-anchor the clobber files above (3-way merge against this tree)."
echo "     Exception: the bottom-crop fix already landed via"
echo "     patches/ohos-bottom-crop-159.patch (stage 7); no action needed for it."
echo "  2. Configure + build: see scripts/build-159-now.sh (not created yet)."
