#!/usr/bin/env bash
# whale side: copy the lane's code to the pipe box (BBBOX=pipe). Layout on the box: ~/w/{pipe, engine-pipe,
# engine-base (commit 1c03431 as archived), engine/fftp (the leaf kernel header pipe/ includes)}, deps -> ~/deps.
#   pipe/box/push.sh
set -euo pipefail
R=$(cd "$(dirname "$0")/../.." && pwd)            # research/
A=$R/../../../../../aws                             # discoveries repo aws/
export BBBOX=pipe
T=$(mktemp -d /tmp/pipepush.XXXXXX); trap 'rm -rf "$T"' EXIT
git -C "$R/engine" archive --prefix=engine-base/ 1c03431 | tar -x -C "$T"
mkdir -p "$T/engine/fftp"; cp "$R/engine-pipe/fftp/ll_kern2.h" "$T/engine/fftp/"
"$A/bbbox" 'mkdir -p ~/w && cd ~/w && for d in engine-pipe engine-base; do mkdir -p $d; ln -sfn ~/deps $d/deps; done'
"$A/bbsync" -a --exclude bin --exclude deps --exclude .git "$R/pipe/" box:w/pipe/
"$A/bbsync" -a --exclude bin --exclude deps --exclude .git --exclude results "$R/engine-pipe/" box:w/engine-pipe/
"$A/bbsync" -a --exclude results "$T/engine-base/" box:w/engine-base/
"$A/bbsync" -a "$T/engine/" box:w/engine/
"$A/bbbox" "mkdir -p ~/w/breakthrough"
"$A/bbsync" -a --exclude "*.o" "$R/breakthrough/cert/" box:w/breakthrough/cert/   # the engine links the certificate (../breakthrough/cert)
echo pushed
