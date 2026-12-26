#!/usr/bin/env bash
# End to end: shaders translated in one run are used by the next one, and "prepare" redoes all of
# them without the game. Needs a Vulkan device; Mesa's llvmpipe is enough.
# usage: prepared_shaders_test.sh <shader_recompiler_compute_tests> [mode...]
set -euo pipefail
exe=$(realpath "$1"); shift
(( $# )) || set -- guest-programs dcc-clear zero-stride-binding
modes=("$@")
dir=$(mktemp -d); trap 'rm -rf "$dir"' EXIT
export KYTY_TEST_SOFTWARE_DEVICE=1 KYTY_TEST_PREPARED_SHADERS=$dir
echo '{"titleId":"TEST00001","localizedParameters":{"defaultLanguage":"en-US","en-US":{"titleName":"Test"}}}' > "$dir/param.json"

run() { # <log> <argument>
	(cd "$dir" && "$exe" "$2") > "$dir/$1.log" 2>&1 || { echo "FAILED: $1 $2"; tail -20 "$dir/$1.log"; exit 1; }
}
# "Prepared shaders: N steps read from disk, M translated in this run", summed over the process.
sum() { grep -h 'Prepared shaders:.*steps read' "$dir/$1.log" | awk '{h+=$3; m+=$8} END {print h+0, m+0}'; }

for mode in "${modes[@]}"; do
	rm -rf "$dir/_ShaderCache" "$dir/_PipelineCache"
	run cold "--$mode-only"; read -r _ cold < <(sum cold)
	run warm "--$mode-only"; read -r hits misses < <(sum warm)
	[[ $cold -gt 0 && $hits -gt 0 && $misses -eq 0 ]] || { echo "FAILED: $mode warm: cold=$cold hits=$hits misses=$misses"; exit 1; }
	rm "$dir"/_ShaderCache/*.programs
	run prepare --prepare-shaders
	grep '^prepared=1 .*failed=0$' "$dir/prepare.log" || { echo "FAILED: $mode prepare"; tail -20 "$dir/prepare.log"; exit 1; }
	run again "--$mode-only"; read -r hits misses < <(sum again)
	[[ $hits -gt 0 && $misses -eq 0 ]] || { echo "FAILED: $mode after prepare: hits=$hits misses=$misses"; exit 1; }
	echo "ok $mode: cold=$cold, all $hits read back"
done
