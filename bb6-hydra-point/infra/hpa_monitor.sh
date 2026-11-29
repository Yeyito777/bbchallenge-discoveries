#!/usr/bin/env bash
# Hydra Point full run on BOX=hpa (i8ge.48xlarge, eu-north-1): progress bar in the scratchpad, and a non-zero exit
# (hard wake) when the run finishes, fails, stalls, runs slow, nears RAM, or the box is gone.
#   pace alarm: once the chain has done >= 1 h of subtrees, projected total > HPA_MAX_H (default 60) hours
#   stall alarm: run.log silent for > HPA_STALL_MIN (default 60) minutes after the chain started
set -uo pipefail
cd "$(dirname "$0")"
export BBBOX=hpa
SP=${HPA_STATUS_FILE:-./status.md}
M=114817814715809
MAXH=${HPA_MAX_H:-120}; STALL=${HPA_STALL_MIN:-480}
IID=$(cat state-hpa/id 2>/dev/null || true)
[ -n "$IID" ] || { echo "ESCALATE: no state-hpa/id"; exit 1; }
ST=$(timeout 60 aws --region eu-north-1 ec2 describe-instances --instance-ids "$IID" \
  --query 'Reservations[0].Instances[0].State.Name' --output text 2>/dev/null || echo unknown)
if [ "$ST" != running ]; then
  [ "$ST" = unknown ] && { echo "aws describe failed; retry next round"; exit 0; }
  python3 -I - "$SP" "$ST" <<'EOF'
import sys,re
p,st=sys.argv[1],sys.argv[2]; s=open(p).read()
s=re.sub(r"^# Hydra Point.*$", "# Hydra Point (BOX GONE: %s)" % st, s, count=1, flags=re.M)
open(p,"w").write(s)
EOF
  echo "ESCALATE: instance $IID state=$ST (spot reclaim?): relaunch, pull from S3 hydra-run2, resume -r"; exit 1
fi
INFO=$(timeout 120 ./bbbox '
  pid=$(pgrep -x hydra | head -1)
  echo "ALIVE=$pid"
  echo "RSS=$(ps -o rss= -p "${pid:-0}" 2>/dev/null | awk "{printf \"%.0f\", \$1/1e6}")"
  echo "AVAIL=$(awk "/MemAvailable/{printf \"%.0f\", \$2/1e6}" /proc/meminfo)"
  echo "NOW=$(date +%s)"
  echo "LOGM=$(stat -c %Y ~/run.log 2>/dev/null || echo 0)"
  echo "START=$(awk "\$1+0>0{print \$1; exit}" ~/run.log 2>/dev/null)"
  echo "MPCT=$(bash ~/engine/bench/progress.sh /mnt/d0/manifest 2>/dev/null | awk "/^chain/{sub(\"%\",\"\",\$2); print \$2}")"
  echo "DEADLINE=$(sed -n "s/^USEC=\([0-9]*\)[0-9]\{6\}$/\1/p" /run/systemd/shutdown/scheduled 2>/dev/null)"
  echo "T=$(tail -n 1 ~/run.log 2>/dev/null | awk "{print \$1}")"
  echo "STEPS=$(awk "\$2==\"subtree\" && \$4==\"done\"{s+=\$5} END{printf \"%.0f\", s}" ~/run.log 2>/dev/null)"
  echo "WIN=$(awk "\$2==\"subtree\" && \$4==\"done\"{n++; t[n]=\$1; c[n]=\$5} END{s=0; w=0; for(i=n;i>1 && t[n]-t[i-1]<=2700;i--){g=t[i]-t[i-1]; if(g<=300){s+=c[i]; w+=g}} printf \"%.0f %.1f\", s, w}" ~/run.log 2>/dev/null)"
  echo "DISK=$(df --total -B1T /mnt/d* 2>/dev/null | awk "/^total/{print \$3\"/\"\$2\" TB\"}")"
  echo "CERT=$(grep -a "certificate: OK" ~/run.err 2>/dev/null | tail -1)"
  echo "FAIL=$(tac ~/run.err 2>/dev/null | sed "/^disk product shapes/q" | grep -aE "INTEGRITY FAILURE|PLAN LIMIT|DISK FULL|DRIVE I/O|Segmentation|Aborted|Killed|certificate: FAIL|out of memory" | head -1)"
  echo "LASTERR=$(tail -n 1 ~/run.err 2>/dev/null | cut -c1-160)"
  echo "PUSH=$(pgrep -f "[c]kpt_store.py push" >/dev/null && echo up || echo down)"
  echo "PUSHFAIL=$(grep -c "round failed" ~/push.log 2>/dev/null)"
  echo "PUSHBAD=$(tail -1 ~/push.log 2>/dev/null | grep -c \"round failed\")"
  echo "PUSHLAST=$(grep -a CHAIN ~/push.log 2>/dev/null | tail -1 | cut -c1-80)"
  echo "OOM=$(sudo dmesg 2>/dev/null | grep -ci "killed process")"
' 2>&1) || { echo "ssh failed (box $IID running): retry next round"; exit 0; }
g() { printf '%s\n' "$INFO" | sed -n "s/^$1=//p" | head -1; }
ALIVE=$(g ALIVE); RSS=$(g RSS); AVAIL=$(g AVAIL); NOW=$(g NOW); LOGM=$(g LOGM); START=$(g START); T=$(g T)
STEPS=$(g STEPS); MPCT=$(g MPCT); DEADLINE=$(g DEADLINE); WIN=$(g WIN); DISK=$(g DISK); CERT=$(g CERT); FAIL=$(g FAIL); LASTERR=$(g LASTERR)
PUSH=$(g PUSH); PUSHFAIL=$(g PUSHFAIL); PUSHLAST=$(g PUSHLAST); PUSHBAD=$(g PUSHBAD); OOM=$(g OOM)
RS=$(cat state-hpa/run_start_epoch 2>/dev/null || echo "$NOW")
read -r PCT ETA PACE BAR <<<"$(python3 -I - "$STEPS" "$M" "$NOW" "$RS" "${START:-}" "${T:-}" "${WIN:-0 0}" "${MPCT:-0}" <<'EOF'
import sys
steps,m,now,rs=float(sys.argv[1] or 0),float(sys.argv[2]),float(sys.argv[3]),float(sys.argv[4])
start=float(sys.argv[5]) if sys.argv[5] else None; t=float(sys.argv[6]) if sys.argv[6] else None
pct=float(sys.argv[8] or 0); el=(now-rs)/3600
eta="?"; pace="0"
ws,wt=(float(x) for x in sys.argv[7].split())
if wt>=600 and ws>0:                 # only from a real stretch of recent subtrees: a long product wait is no pace
    rate=ws/wt                             # steps per s over the recent subtrees
    left=m*(1-pct/100)/rate/3600; eta="%.1f"%(el+left); pace="%.2f"%(rate*3600/m*100)
n=12; f=int(round(pct/100*n)); bar="█"*f+"░"*(n-f)
print("%.2f"%pct, eta, pace, bar)
EOF
)"
EL=$(( (NOW - RS) / 3600 ))
STATUS="running"
[ -z "$ALIVE" ] && STATUS="STOPPED"
[ -n "$CERT" ] && STATUS="DONE"
cat > "$SP" <<EOF
# Hydra Point (i8ge.48xl, $STATUS)
[$BAR] $PCT% of steps
- up ${EL} h, est. total ${ETA} h, ${PACE}%/h
- RAM ${RSS:-0} GB used, disk ${DISK}
- S3 copy: ${PUSH}, ${PUSHFAIL:-0} failed rounds
EOF
[ -n "$CERT" ] && { echo "ESCALATE: DONE: $CERT"; exit 1; }
[ -n "$FAIL" ] && { echo "ESCALATE: failure in run.err: $FAIL"; exit 1; }
[ -z "$ALIVE" ] && { echo "ESCALATE: hydra not running. last run.err: $LASTERR"; exit 1; }
# the box's own safety stop terminates it and the drives with it (it did on 2026-11-28): warn 12 h ahead
if [ -n "$DEADLINE" ] && [ $((DEADLINE - NOW)) -lt 43200 ]; then
  echo "ESCALATE: safety stop in $(( (DEADLINE - NOW) / 3600 )) h: on the box run 'sudo shutdown -c; sudo shutdown -h +2880' if the run needs longer"; exit 1; fi
[ "${OOM:-0}" -gt 0 ] && { echo "ESCALATE: kernel OOM kills on box ($OOM)"; exit 1; }
[ "${AVAIL:-9999}" -lt 120 ] && { echo "ESCALATE: MemAvailable ${AVAIL} GB (RSS ${RSS} GB)"; exit 1; }
if [ -n "$START" ] && [ $((NOW - LOGM)) -gt $((STALL * 60)) ]; then echo "ESCALATE: run.log silent $(( (NOW-LOGM)/60 )) min. last run.err: $LASTERR"; exit 1; fi
if [ "$ETA" != "?" ] && python3 -I -c "import sys; sys.exit(0 if float('$ETA')>$MAXH and float('${T:-0}')-float('${START:-0}')>3600 else 1)"; then
  echo "ESCALATE: slow: projected ${ETA} h total (> ${MAXH} h), pace ${PACE}%/h, ${PCT}% done"; exit 1; fi
[ "${PUSHBAD:-0}" -gt 0 ] && [ -n "$ALIVE" ] && { echo "ESCALATE: S3 push rounds failing: $(echo "$INFO" | sed -n s/^PUSHLAST=//p)"; exit 1; }
[ "$PUSH" = down ] && [ -n "$START" ] && { echo "ESCALATE: S3 checkpoint push is not running"; exit 1; }
echo "ok: $PCT% eta ${ETA}h pace ${PACE}%/h rss ${RSS}G avail ${AVAIL}G disk $DISK push $PUSH ($PUSHLAST)"
