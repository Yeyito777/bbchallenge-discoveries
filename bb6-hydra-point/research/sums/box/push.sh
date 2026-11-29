#!/usr/bin/env bash
# whale side: copy the lane's code to the sums box (BBBOX=sums). Layout on the box: ~/w/{engine-sums, breakthrough/cert,
# sbox (these scripts)}, engine-sums/deps -> ~/deps (FLINT, built by the bootstrap from ~/flint.tar.gz).
#   sums/box/push.sh            (first push also uploads the FLINT tarball)
set -euo pipefail
R=$(cd "$(dirname "$0")/../.." && pwd)            # research/
A=$R/../../../../../aws                             # discoveries repo aws/
export BBBOX=sums
E=${ENGINE:-engine-sums}                           # ENGINE=engine-next: push the merge branch
"$A/bbbox" 'test -s ~/flint.tar.gz' || "$A/bbsync" -a "$R/engine/deps/src/flint.tar.gz" box:flint.tar.gz
"$A/bbbox" 'mkdir -p ~/w/engine-sums ~/w/breakthrough ~/w/results && ln -sfn ~/deps ~/w/engine-sums/deps; mkdir -p ~/w/engine-next; ln -sfn ~/deps ~/w/engine-next/deps'
"$A/bbsync" -a --exclude bin --exclude deps --exclude .git --exclude results "$R/$E/" box:w/$E/
"$A/bbsync" -a --exclude "*.o" "$R/breakthrough/cert/" box:w/breakthrough/cert/   # the engine links ../breakthrough/cert
"$A/bbsync" -a "$R/sums/box/" box:w/sbox/
echo "pushed $E $(git -C "$R/$E" log --oneline -1 | cut -c1-7)$(git -C "$R/$E" diff --quiet HEAD -- . ':!deps' || echo ' +uncommitted')"
