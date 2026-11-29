#!/bin/sh
# Builds the proof in a temporary directory, so no build artifacts land in the source folders.
# Needs Rocq/Coq 8.20.1 (coqc on PATH).  Prints the Print Assumptions output at the end.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
busy="$here/../../../bb6-holdout/rocq/bb6/busycoq"   # busycoq subset already in this repository
cert="$here/../breakthrough/rocq/Certificate.v"
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
mkdir "$tmp/busycoq" "$tmp/hp"
BUSY="LibTactics Helper Eqb HashTable TM Compute Flip Permute Pigeonhole Enumerate Individual BB62 Individual62"
for f in $BUSY; do cp "$busy/$f.v" "$tmp/busycoq/"; done
cp "$cert" "$here/rocq/Machine.v" "$here/rocq/HydraPoint.v" "$here/rocq/Run.v" "$tmp/hp/"
cd "$tmp/busycoq"
for f in $BUSY; do coqc -w -all -Q . BusyCoq "$f.v"; done
cd "$tmp/hp"
coqc -Q . Hydra Certificate.v > /dev/null
coqc -Q ../busycoq BusyCoq -Q . Hydra Machine.v
coqc -Q ../busycoq BusyCoq -Q . Hydra HydraPoint.v
coqc -Q ../busycoq BusyCoq -Q . Hydra Run.v
