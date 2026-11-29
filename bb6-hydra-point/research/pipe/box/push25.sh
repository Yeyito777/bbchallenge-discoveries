#!/usr/bin/env bash
# whale side, session 25: copy next2 and the lane's scripts to the pipe box (BBBOX=pipe). Layout on the box:
# ~/w/{pipe, engine-next2 (+ .commit), engine/fftp, breakthrough/cert}, deps -> ~/deps.
#   pipe/box/push25.sh
set -euo pipefail
R=$(cd "$(dirname "$0")/../.." && pwd)            # research/
A=$R/../../../../../aws                             # discoveries repo aws/
export BBBOX=pipe
T=$(mktemp -d /tmp/pipepush.XXXXXX); trap 'rm -rf "$T"' EXIT

mkdir -p "$T/engine/fftp"; cp "$R/engine-pipe/fftp/ll_kern2.h" "$T/engine/fftp/"
"$A/bbbox" 'mkdir -p ~/w && cd ~/w && for d in engine-next2; do mkdir -p $d; ln -sfn ~/deps $d/deps; done'
"$A/bbsync" -a --exclude bin --exclude deps --exclude .git "$R/pipe/" box:w/pipe/
"$A/bbsync" -a --exclude bin --exclude deps --exclude .git --exclude results "$R/engine-next2/" box:w/engine-next2/

"$A/bbsync" -a "$T/engine/" box:w/engine/
"$A/bbbox" "mkdir -p ~/w/breakthrough"
"$A/bbsync" -a --exclude "*.o" "$R/breakthrough/cert/" box:w/breakthrough/cert/   # the engine links the certificate (../breakthrough/cert)
"$A/bbbox" "echo $(git -C "$R/engine-next2" rev-parse --short HEAD) > ~/w/engine-next2/.commit"
echo pushed
