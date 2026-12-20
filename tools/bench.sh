#!/bin/zsh
# Benchmark real vocals in parallel: tools/bench.sh <folder> [list-of-file-names]
# Without a list, every file in the folder whose name mentions vocals is measured.
cd "${0:A:h}/.."
cli="$PWD/build/cantor_cli_artefacts/Release/cantor_cli"
"$cli" bench /nonexistent
{ if [[ -n "$2" ]]; then cat "$2"; else ls "$1" | grep -iE 'voc|vox|acap' | grep -E '\.wav$'; fi } \
    | tr '\n' '\0' | xargs -0 -P 6 -I{} "$cli" bench "$1/{}" | grep -v '^file' | sort
