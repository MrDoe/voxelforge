#!/usr/bin/env bash
# Pack the binary release of Castaway (Linux x86_64) from a Release build.
#
#   tools/package_castaway.sh [build-dir]         (default: build-release)
#
# Run it in the Castaway repository after
#   cmake -S . -B build-release -G Ninja -DCMAKE_BUILD_TYPE=Release
#   ninja -C build-release voxelforge vf_shaders
# It writes dist/castaway-linux-x86_64.tar.gz with the launcher, the binary, the compiled
# shaders, the committed assets and scenery, the licences and the README. Nothing that is
# not committed travels (no saves, no scratch files). The staging folder stays in dist/
# (it is ignored by git); delete it yourself when you no longer want it.
set -euo pipefail
cd "$(dirname "$0")/.."
build="${1:-build-release}"
name=castaway-linux-x86_64
[[ -x "$build/voxelforge" ]] || { echo "no $build/voxelforge: build first" >&2; exit 1; }
# only committed files travel, so a file that is new and not committed would be
# missing from the game without a word (voices, models, grass cards)
loose="$(git status --porcelain --untracked-files=all -- assets scenery)"
if [[ -n "$loose" ]]; then
  echo "commit these first, they would be left out or stale:" >&2
  echo "$loose" | head -10 >&2
  exit 1
fi
mkdir -p dist
stage="$(mktemp -d "dist/stage.XXXXXX")"
root="$stage/$name"
mkdir -p "$root/shaders" "$root/licenses"
cp "$build/voxelforge" "$root/voxelforge"
cp "$build"/shaders/*.spv "$root/shaders/"
cat > "$root/castaway.sh" <<'LAUNCHER'
#!/usr/bin/env bash
# Play Castaway. Extra arguments go to the game (--new-game, --windowed).
cd "$(dirname "$(readlink -f "$0")")" || exit 1
exec ./voxelforge --game --scenery LighthouseIsle "$@"
LAUNCHER
chmod +x "$root/castaway.sh" "$root/voxelforge"
# the committed assets and scenery (git ls-files: no saves, no overlays, no scratch)
git ls-files -z assets scenery | tar --null -T - -cf - | tar -xf - -C "$root"
cp README.md "$root/README.md"
for pair in spdlog:LICENSE glfw:LICENSE.md glm:copying.txt imgui:LICENSE.txt miniaudio:LICENSE \
            saf:LICENSE.md vma:LICENSE.txt meshoptimizer:LICENSE.md; do
  dep="${pair%%:*}"; file="${pair#*:}"
  src="$build/_deps/$dep-src/$file"
  [[ -f "$src" ]] || src="$(ls "$build/_deps/$dep-src"/LICENSE* "$build/_deps/$dep-src"/license* 2>/dev/null | head -1)"
  [[ -f "$src" ]] && cp "$src" "$root/licenses/$dep.txt" || echo "warning: no licence file for $dep" >&2
done
tar -C "$stage" -czf "dist/$name.tar.gz" "$name"
echo "dist/$name.tar.gz  $(du -h "dist/$name.tar.gz" | cut -f1)  (staged in $stage)"
