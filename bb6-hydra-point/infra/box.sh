#!/usr/bin/env bash
# Shared AWS spot research box for the bbchallenge lanes, so heavy compute stays off whale.
#
#   [BOX=run|hunt] box.sh up|status|down   (run: 128-core box, bbrun/bbrunsync; hunt: 64-core box for the BB(6) hunt, bbhunt/bbhuntsync)
#   box.sh up       launch (spot fleet, capacity-optimised), wait for ssh, bootstrap the toolchain
#   box.sh status   what is running, and the bootstrap state
#   box.sh down     terminate everything tagged purpose=bbch-box and delete the fleet, launch
#                   template, security group and key pair; then verify nothing is left
#
# Use it with ./bbbox (ssh) and ./bbsync (rsync -e). The box powers off and terminates itself
# after SAFETY_HOURS no matter what. Spot boxes can be reclaimed: keep results synced to whale.
set -euo pipefail
cd "$(dirname "$0")"
R=eu-north-1; BOX=${BOX:-box}; export BBBOX=$BOX
if [ "$BOX" = hunt ]; then
  TAG=bbch-hunt; NAME=bbch-hunt; S=state-hunt; BOOT=bootstrap.sh       # weeks-long single-thread runs: small box, long safety stop
  TYPES="c7a.4xlarge m7a.4xlarge r7a.4xlarge c6a.4xlarge m6a.4xlarge r6a.4xlarge"
  MAX_PRICE=0.60; SAFETY_HOURS=${SAFETY_HOURS:-336}; DISK_GB=150
elif [ "$BOX" = run ]; then
  TAG=bbch-run; NAME=bbch-run; S=state-run; BOOT=bootstrap.sh      # full Rocq toolchain (kernel runs need it)
  TYPES="c7a.32xlarge m7a.32xlarge r7a.32xlarge"
  MAX_PRICE=1.40; SAFETY_HOURS=${SAFETY_HOURS:-30}; DISK_GB=30
elif [ "$BOX" != box ]; then
  # any other name (hydra speed lanes: BOX=disk, BOX=pipe, ...): its own tags and state-<name>, as bbbox/bbsync expect
  TAG=bbch-$BOX; NAME=bbch-$BOX; S=state-$BOX; BOOT=bootstrap-hydra.sh
  TYPES="i8ge.6xlarge"; MAX_PRICE=1.50; SAFETY_HOURS=${SAFETY_HOURS:-12}; DISK_GB=60
else
  TAG=bbch-box; NAME=bbch-box; S=state; BOOT=bootstrap.sh
  TYPES="c7a.8xlarge m7a.8xlarge r7a.8xlarge"
  MAX_PRICE=1.00; SAFETY_HOURS=${SAFETY_HOURS:-48}; DISK_GB=120
fi
# optional overrides (hydra lane): BOX_TYPES, BOX_DISK_GB, BOX_BOOT, BOX_MAX_PRICE, BOX_ARCH (amd64/arm64)
TYPES=${BOX_TYPES:-$TYPES}; DISK_GB=${BOX_DISK_GB:-$DISK_GB}; BOOT=${BOX_BOOT:-$BOOT}; MAX_PRICE=${BOX_MAX_PRICE:-$MAX_PRICE}
AMI_PARAM=/aws/service/canonical/ubuntu/server/24.04/stable/current/${BOX_ARCH:-amd64}/hvm/ebs-gp3/ami-id   # BOX_ARCH=arm64 for Graviton types
KEY=$HOME/.ssh/id_ed25519
aws_() { timeout 120 aws --region "$R" "$@"; }

up() {
  if [ -s $S/ip ] && aws_ ec2 describe-instances --instance-ids "$(cat $S/id)" --query 'Reservations[0].Instances[0].State.Name' --output text 2>/dev/null | grep -q running; then
    echo "already up: $(cat $S/id) $(cat $S/ip)"; return; fi
  mkdir -p $S
  aws_ ec2 describe-key-pairs --key-names $NAME >/dev/null 2>&1 || aws_ ec2 import-key-pair --key-name $NAME \
    --public-key-material "fileb://$KEY.pub" --tag-specifications "ResourceType=key-pair,Tags=[{Key=purpose,Value=$TAG}]" >/dev/null
  vpc=$(aws_ ec2 describe-vpcs --filters Name=isDefault,Values=true --query 'Vpcs[0].VpcId' --output text)
  sg=$(aws_ ec2 describe-security-groups --filters Name=group-name,Values=$NAME-ssh --query 'SecurityGroups[0].GroupId' --output text)
  if [ "$sg" = None ]; then
    sg=$(aws_ ec2 create-security-group --group-name $NAME-ssh --description "bbch box: ssh from whale" --vpc-id "$vpc" \
      --tag-specifications "ResourceType=security-group,Tags=[{Key=purpose,Value=$TAG}]" --query GroupId --output text)
  fi
  ip=$(curl -s -m 10 https://checkip.amazonaws.com)
  aws_ ec2 authorize-security-group-ingress --group-id "$sg" --protocol tcp --port 22 --cidr "$ip/32" >/dev/null 2>&1 || true
  ami=$(aws_ ssm get-parameter --name $AMI_PARAM --query Parameter.Value --output text)
  ud=$(printf '#!/bin/bash\nshutdown -h +%d "bbch box safety stop"\n' $((SAFETY_HOURS*60)) | base64 -w0)
  lt=$(aws_ ec2 describe-launch-templates --filters Name=launch-template-name,Values=$NAME-lt --query 'LaunchTemplates[0].LaunchTemplateId' --output text 2>/dev/null || echo None)
  if [ "$lt" = None ]; then
    lt=$(aws_ ec2 create-launch-template --launch-template-name $NAME-lt --tag-specifications "ResourceType=launch-template,Tags=[{Key=purpose,Value=$TAG}]" \
      --launch-template-data "{\"ImageId\":\"$ami\",\"KeyName\":\"$NAME\",\"SecurityGroupIds\":[\"$sg\"],\"InstanceInitiatedShutdownBehavior\":\"terminate\",\"UserData\":\"$ud\",
        \"BlockDeviceMappings\":[{\"DeviceName\":\"/dev/sda1\",\"Ebs\":{\"VolumeSize\":$DISK_GB,\"VolumeType\":\"gp3\",\"DeleteOnTermination\":true}}],
        \"TagSpecifications\":[{\"ResourceType\":\"instance\",\"Tags\":[{\"Key\":\"Name\",\"Value\":\"$NAME\"},{\"Key\":\"purpose\",\"Value\":\"$TAG\"}]},{\"ResourceType\":\"volume\",\"Tags\":[{\"Key\":\"purpose\",\"Value\":\"$TAG\"}]}]}" \
      --query 'LaunchTemplate.LaunchTemplateId' --output text)
  fi
  subnets=$(aws_ ec2 describe-subnets --filters Name=vpc-id,Values="$vpc" Name=default-for-az,Values=true --query 'Subnets[].SubnetId' --output text)
  ov=$(python3 -I -c 'import json,sys; t,s=sys.argv[1].split(),sys.argv[2].split(); print(json.dumps([{"InstanceType":a,"SubnetId":b} for a in t for b in s]))' "$TYPES" "$subnets")
  out=$(aws_ ec2 create-fleet --output json --cli-input-json "{\"Type\":\"instant\",\"TargetCapacitySpecification\":{\"TotalTargetCapacity\":1,\"DefaultTargetCapacityType\":\"spot\"},
    \"SpotOptions\":{\"AllocationStrategy\":\"price-capacity-optimized\",\"InstanceInterruptionBehavior\":\"terminate\",\"MaxTotalPrice\":\"$MAX_PRICE\"},
    \"LaunchTemplateConfigs\":[{\"LaunchTemplateSpecification\":{\"LaunchTemplateId\":\"$lt\",\"Version\":\"\$Latest\"},\"Overrides\":$ov}],
    \"TagSpecifications\":[{\"ResourceType\":\"fleet\",\"Tags\":[{\"Key\":\"purpose\",\"Value\":\"$TAG\"}]}]}")
  id=$(echo "$out" | python3 -I -c 'import json,sys; d=json.load(sys.stdin); i=d.get("Instances") or []; print(i[0]["InstanceIds"][0] if i else ""); [print("fleet error:",e.get("ErrorCode"),e.get("ErrorMessage","")[:100],file=sys.stderr) for e in d.get("Errors",[])[:3] if not i]')
  [ -n "$id" ] || { echo "no instance launched"; exit 1; }
  echo "$id" > $S/id
  aws_ ec2 wait instance-running --instance-ids "$id"
  aws_ ec2 describe-instances --instance-ids "$id" --query 'Reservations[0].Instances[0].[PublicIpAddress,InstanceType]' --output text | {
    read -r ip type; echo "$ip" > $S/ip; echo "$type" > $S/type; }
  : > $S/known_hosts
  for _ in $(seq 30); do ./bbbox true 2>/dev/null && break; sleep 10; done
  ./bbbox 'cat > bootstrap.sh' < $BOOT
  ./bbbox 'nohup bash bootstrap.sh > bootstrap.log 2>&1 < /dev/null &'
  echo "up: $id $(cat $S/type) $(cat $S/ip); bootstrap running (box.sh status)"
}

status() {
  aws_ ec2 describe-instances --filters Name=tag:purpose,Values=$TAG Name=instance-state-name,Values=pending,running,stopping \
    --query 'Reservations[].Instances[].[InstanceId,InstanceType,State.Name,PublicIpAddress,LaunchTime]' --output text
  [ -s $S/ip ] && ./bbbox 'uptime; tail -n 2 bootstrap.log; test -f .bootstrap-done && echo BOOTSTRAP DONE' 2>/dev/null || true
}

down() {
  ids=$(aws_ ec2 describe-instances --filters Name=tag:purpose,Values=$TAG Name=instance-state-name,Values=pending,running,stopping,stopped --query 'Reservations[].Instances[].InstanceId' --output text)
  if [ -n "$ids" ]; then aws_ ec2 terminate-instances --instance-ids $ids >/dev/null; aws_ ec2 wait instance-terminated --instance-ids $ids; fi
  for f in $(aws_ ec2 describe-fleets --filters Name=fleet-state,Values=active,modifying --query "Fleets[?Tags[?Key=='purpose'&&Value=='$TAG']].FleetId" --output text); do
    aws_ ec2 delete-fleets --fleet-ids "$f" --terminate-instances >/dev/null; done
  aws_ ec2 delete-launch-template --launch-template-name $NAME-lt >/dev/null 2>&1 || true
  sg=$(aws_ ec2 describe-security-groups --filters Name=group-name,Values=$NAME-ssh --query 'SecurityGroups[0].GroupId' --output text)
  [ "$sg" != None ] && aws_ ec2 delete-security-group --group-id "$sg" || true
  aws_ ec2 delete-key-pair --key-name $NAME >/dev/null 2>&1 || true
  rm -f $S/ip $S/id $S/type
  left=$(aws_ ec2 describe-instances --filters Name=tag:purpose,Values=$TAG Name=instance-state-name,Values=pending,running,stopping,stopped --query 'Reservations[].Instances[].InstanceId' --output text)
  vols=$(aws_ ec2 describe-volumes --filters Name=tag:purpose,Values=$TAG --query 'Volumes[].VolumeId' --output text)
  echo "down. left: instances=[${left}] volumes=[${vols}]"
}

case "${1:-}" in up) up ;; status) status ;; down) down ;; *) sed -n '2,13p' "$0" | sed 's/^# \{0,1\}//'; exit 2 ;; esac
