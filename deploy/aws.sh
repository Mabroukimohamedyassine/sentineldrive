#!/usr/bin/env bash
# Deploy / destroy the SentinelDrive cloud stack on one EC2 t3.micro (AWS CLI v2, configured credentials).
#   ./aws.sh up        → prints dashboard URL + generated MQTT passwords (saved to deploy/.env.cloud, git-ignored)
#   ./aws.sh down      → terminates the instance and deletes the security group + key pair
set -euo pipefail
export MSYS_NO_PATHCONV=1   # Git Bash on Windows: do not rewrite /aws/... paths
REGION=${REGION:-eu-north-1}; NAME=sentineldrive; REPO=${REPO:-https://github.com/Mabroukimohamedyassine/sentineldrive.git}
cd "$(dirname "$0")"
aws() { command aws --region "$REGION" "$@"; }
if [ "${1:-}" = "down" ]; then
  ID=$(aws ec2 describe-instances --filters Name=tag:Name,Values=$NAME Name=instance-state-name,Values=pending,running,stopped --query 'Reservations[].Instances[].InstanceId' --output text)
  [ -n "$ID" ] && aws ec2 terminate-instances --instance-ids $ID >/dev/null && aws ec2 wait instance-terminated --instance-ids $ID
  aws ec2 delete-security-group --group-name $NAME 2>/dev/null || true
  aws ec2 delete-key-pair --key-name $NAME 2>/dev/null || true
  echo "destroyed"; exit 0
fi
OP=$(openssl rand -hex 10); DEV=$(openssl rand -hex 10)
AMI=$(aws ssm get-parameter --name /aws/service/ami-amazon-linux-latest/al2023-ami-kernel-default-x86_64 --query Parameter.Value --output text)
SG=$(aws ec2 create-security-group --group-name $NAME --description "SentinelDrive web+mqtt" --query GroupId --output text)
for p in 80 443 1883; do aws ec2 authorize-security-group-ingress --group-id $SG --protocol tcp --port $p --cidr 0.0.0.0/0 >/dev/null; done
MYIP=$(curl -s https://checkip.amazonaws.com)
aws ec2 authorize-security-group-ingress --group-id $SG --protocol tcp --port 22 --cidr "$MYIP/32" >/dev/null
aws ec2 create-key-pair --key-name $NAME --query KeyMaterial --output text > $NAME.pem; chmod 600 $NAME.pem
sed -e "s|__OPERATOR_PASS__|$OP|; s|__DEVICE_PASS__|$DEV|; s|__REPO__|$REPO|" user-data.sh > .userdata.rendered
ID=$(aws ec2 run-instances --image-id $AMI --instance-type t3.micro --key-name $NAME --security-group-ids $SG \
  --user-data file://.userdata.rendered --metadata-options HttpTokens=required \
  --block-device-mappings 'DeviceName=/dev/xvda,Ebs={VolumeSize=12,VolumeType=gp3}' \
  --tag-specifications "ResourceType=instance,Tags=[{Key=Name,Value=$NAME}]" --query 'Instances[0].InstanceId' --output text)
rm -f .userdata.rendered
aws ec2 wait instance-running --instance-ids $ID
IP=$(aws ec2 describe-instances --instance-ids $ID --query 'Reservations[0].Instances[0].PublicIpAddress' --output text)
HOST="${IP//./-}.sslip.io"
printf 'INSTANCE=%s\nHOST=%s\nOPERATOR_PASS=%s\nDEVICE_PASS=%s\n' "$ID" "$HOST" "$OP" "$DEV" > .env.cloud
echo "instance $ID  ip $IP"
echo "dashboard : https://$HOST/?device=sd-cloud   (user operator / see .env.cloud to send commands)"
echo "mqtt      : $HOST:1883 (device / operator)   wss://$HOST/mqtt"
echo "ready in ~3-5 min (docker build on first boot)"
