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
  sync_ok=0
  for try in 1 2 3; do
    clean_stale_locks
    echo "     attempt $try/3 ..."
    if (cd "$root" && gclient sync --nohooks --noprehooks --no-history --shallow \
          --jobs=8 --reset --force -D --revision "src@$revision"); then
      sync_ok=1
      break
    fi
    sleep 2
  done
  [[ "$sync_ok" -eq 1 ]] || die "gclient sync failed 3x; run manually:
     cd $root && gclient sync --nohooks --noprehooks --no-history --shallow --jobs=8 --reset --force -D --revision src@$revision"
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
echo "  2. Configure + build: see scripts/build-159-now.sh (not created yet)."
