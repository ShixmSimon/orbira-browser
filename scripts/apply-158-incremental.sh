#!/usr/bin/env bash
# Apply the upstream 158 incremental patch stack to the WSL source tree.
#
# Why this exists: the 158 adaptation has two layers.
#   1) patches/migration-158/*        -- the rebased native snapshot (applied by
#                                        apply-158-snapshot.py during prepare)
#   2) patches/ohos-*-158.patch (29)  -- incremental patches the upstream CI
#                                        applies AFTER the snapshot
# Layer 2 was missing on the first local bootstrap, so the tree had upstream's
# 158 overlay files (which call e.g. VulkanSurface::SetOhosNativeWindow) without
# the patch that declares those methods -> gn/ninja compile errors.
#
# Order matters: some patches layer over earlier ones (dawn-backend over
# dawn-fixes, media-zerocopy over vulkan-gl-zero-copy, ...). The sequence below
# mirrors scripts/ci-incremental-build.sh in the upstream adapter branch.
#
# Idempotent: a patch already present is detected with `apply --reverse --check`
# and skipped, so re-running prepare never double-applies.
#
# Usage: bash scripts/apply-158-incremental.sh [SRC_DIR]
#   SRC_DIR defaults to /home/administrator/chromium-158/src
set -uo pipefail

repo_root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
src="${1:-/home/administrator/chromium-158/src}"

if [[ ! -d "$src" ]]; then
  echo "ERROR: source tree not found: $src" >&2
  exit 1
fi

P="$repo_root/patches"

# Upstream CI order. Each entry is "patch|subrepo-relative-root" (empty = src).
ORDER=(
  "ohos-lumie-shell-action-158.patch|"
  "ohos-audio-device-routing-158.patch|"
  "ohos-remote-debugging-158.patch|"
  "ohos-video-perf-158.patch|"
  "ohos-dav1d-qos-158.patch|third_party/dav1d/libdav1d"
  "ohos-libvpx-qos-158.patch|third_party/libvpx/source/libvpx"
  "ohos-ffmpeg-qos-158.patch|third_party/ffmpeg"
  "ohos-ffmpeg-thinlto-158.patch|third_party/ffmpeg"
  "ohos-angle-fixes-158.patch|third_party/angle"
  "ohos-vulkan-gl-zero-copy-158.patch|"
  "ohos-skia-fixes-158.patch|third_party/skia"
  "ohos-skia-backend-fixes-158.patch|"
  "ohos-dawn-fixes-158.patch|third_party/dawn"
  "ohos-dawn-backend-fixes-158.patch|"
  "ohos-media-zerocopy-fixes-158.patch|"
  "ohos-media-codec-fixes-158.patch|"
  "ohos-media-audio-fixes-158.patch|"
  "ohos-media-capture-fixes-158.patch|"
  "ohos-video-capture-in-process-158.patch|"
  "ohos-media-system-permission-158.patch|"
  "ohos-media-facing-mode-158.patch|"
  "ohos-display-compositing-gpu-158.patch|"
  "ohos-display-vsync-color-158.patch|"
  # Skipped on purpose -- see note below.
  "ohos-display-shell-158.patch|SKIP"
  "ohos-webrtc-capture-fixes-158.patch|third_party/webrtc"
  "ohos-runtime-memory-158.patch|"
  "ohos-runtime-v8-158.patch|"
  "ohos-runtime-v8-subrepo-158.patch|v8"
  "ohos-runtime-process-158.patch|"
)

applied=0
already=0
failed=0

# Patches stack: a later patch rewrites context an earlier one added, so after a
# full stack is applied BOTH `apply --check` and `apply --reverse --check` fail
# for the middle layers (this is why upstream CI retires then re-applies them).
# The marker below makes the "already applied" decision deterministic: it is
# written only after a run where every patch reached a known-good state, and it
# records the revision so a re-pin invalidates it.
marker="$src/.git/ohos-158-incremental"
marker_value="$(cd "$repo_root" && git rev-parse HEAD 2>/dev/null || echo unknown)"
if [[ -f "$marker" ]] && [[ "$(cat "$marker" 2>/dev/null)" == "$marker_value" ]]; then
  echo "  158 incremental stack already applied (marker $marker_value); skipping"
  exit 0
fi

for entry in "${ORDER[@]}"; do
  name="${entry%%|*}"
  sub="${entry#*|}"
  patch="$P/$name"

  if [[ ! -f "$patch" ]]; then
    echo "  [missing file] $name"
    failed=$((failed + 1))
    continue
  fi

  # ohos-display-shell-158.patch is deliberately NOT applied: its hunk wants
  # BrowserWebContentsDelegate::DoBrowserControlsShrinkRendererSize() to shrink
  # the renderer while controls are visible. Our 155/157 line pins that to
  # constant false on purpose (the bars are overlays, not layout) -- applying it
  # would reintroduce the bottom-strip jump. Its other hunk only adds an explicit
  # window argument to a function that already defaults to nullptr, so skipping
  # costs no buildability.
  if [[ "$sub" == "SKIP" ]]; then
    echo "  [skip by design] $name"
    continue
  fi

  root="$src"
  [[ -n "$sub" ]] && root="$src/$sub"

  if [[ ! -d "$root" ]]; then
    echo "  [missing subrepo] $name -> $root"
    failed=$((failed + 1))
    continue
  fi

  if git -C "$root" apply --reverse --check "$patch" >/dev/null 2>&1; then
    echo "  [already] $name"
    already=$((already + 1))
  elif git -C "$root" apply "$patch" >/dev/null 2>&1; then
    echo "  [applied] $name"
    applied=$((applied + 1))
  elif git -C "$root" apply --check "$patch" >/dev/null 2>&1; then
    # Applies in principle but the real run failed (usually a transient index
    # lock). Do not claim success.
    echo "  [FAILED ] $name"
    git -C "$root" apply --check "$patch" 2>&1 | head -5 | sed 's/^/      /'
    failed=$((failed + 1))
  else
    # Neither forward nor reverse applies: this is the stacked-layer case for an
    # already-applied middle patch. Treat as applied only when the patch's own
    # added marker text is really present in the tree.
    first_target="$(grep -m1 -E '^\+\+\+ b/' "$patch" | sed 's|^+++ b/||')"
    marker_line="$(grep -m1 -E '^\+[^+]' "$patch" | sed 's|^+||')"
    if [[ -n "$first_target" && -n "$marker_line" ]] && \
       [[ -f "$root/$first_target" ]] && \
       grep -qF -- "$marker_line" "$root/$first_target" 2>/dev/null; then
      echo "  [already/stacked] $name"
      already=$((already + 1))
    else
      echo "  [FAILED ] $name"
      git -C "$root" apply --check "$patch" 2>&1 | head -5 | sed 's/^/      /'
      failed=$((failed + 1))
    fi
  fi
done

echo
echo "158 incremental patches: applied=$applied already=$already failed=$failed"
if (( failed == 0 )); then
  printf '%s\n' "$marker_value" > "$marker"
  echo "  marker written: $marker"
  exit 0
fi
exit 1
