#!/bin/bash
set -euo pipefail
repo_root="$(cd "$(dirname "$0")/.." && pwd)"
args=(--dry-run --Werror --style=file)
case "${1:-}" in
    --fix) args=(-i --style=file) ;;
    '') ;;
    *) echo 'Usage: check-cpp-format.sh [--fix]' >&2; exit 2 ;;
esac
cd "$repo_root"
for project in ant_design_qt snow-crates snow-draw-engine snow_draw_qt snow_image snow_shot; do
    git -C "$project" ls-files -z --cached --others --exclude-standard -- . |
    while IFS= read -r -d '' file; do
        case "$file" in
            *.c|*.cc|*.cpp|*.cxx|*.h|*.hh|*.hpp|*.hxx|*.mm)
                clang-format "${args[@]}" "$project/$file" ;;
        esac
    done
done
