#!/usr/bin/env bash
# Chain progress of a running disk-mode hydra, from its checkpoint manifest: a finished node at tree path b1..bd
# (A or B entry) means the chain is done up to sum b_i 2^-i + 2^-d (halves taken as equal; exact enough to watch).
#   bench/progress.sh /mnt/d0/manifest [log]
M=${1:-/mnt/d0/manifest}
awk '$1=="E" && ($2 ~ /^[AB]r/) { p = substr($2, 3); f = 0; w = 1
       for (i = 1; i <= length(p); i++) { w /= 2; if (substr(p, i, 1) == "1") f += w }
       f += w; if (f > m) { m = f; k = $2 } }
     $1=="CHAIN" { c = $0 }
     END { printf "chain %.2f%% done (deepest finished node %s); %s\n", 100 * m, k, c }' "$M"
[ -n "${2:-}" ] && tail -1 "$2"
