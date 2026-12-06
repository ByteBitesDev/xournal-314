#!/bin/sh
# Regenerate the "Fresh" icon sets (fork) from the Lucide icons:
#   iconsLucide-light -> iconsFresh-light (slate strokes -> deep teal #0B4A4A)
#   iconsLucide-dark  -> iconsFresh-dark  (grey strokes  -> lime      #D8EE8A)
# Semantic colours (red record dot, white/grey fills) are left alone.
# Usage: sh ui/tools/gen-fresh-icons.sh   (from the repository root)
set -e
cd "$(dirname "$0")/.."

gen() {
    src=$1 dst=$2 sed_expr=$3
    rm -rf "$dst"
    cp -r "$src" "$dst"
    find "$dst" -name '*.svg' -exec sed -i -E "$sed_expr" {} +
}

gen iconsLucide-light iconsFresh-light \
    's/#566d86|#556e87|#4d6e87|currentColor/#0B4A4A/gI'
gen iconsLucide-dark iconsFresh-dark \
    's/#bdbdbd|currentColor/#D8EE8A/gI'

echo "Fresh icons regenerated."
