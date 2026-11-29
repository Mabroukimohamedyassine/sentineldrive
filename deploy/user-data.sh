#!/bin/bash
# EC2 bootstrap (Amazon Linux 2023). __OPERATOR_PASS__/__DEVICE_PASS__/__REPO__ are filled in by aws.sh.
set -eux
fallocate -l 1G /swapfile && chmod 600 /swapfile && mkswap /swapfile && swapon /swapfile   # t3.micro = 1 GB RAM
dnf install -y docker git
mkdir -p /usr/local/lib/docker/cli-plugins
curl -fsSL "https://github.com/docker/compose/releases/latest/download/docker-compose-linux-x86_64" -o /usr/local/lib/docker/cli-plugins/docker-compose
chmod +x /usr/local/lib/docker/cli-plugins/docker-compose
systemctl enable --now docker
git clone --depth 1 __REPO__ /opt/sentineldrive
cd /opt/sentineldrive/deploy
TOKEN=$(curl -sX PUT http://169.254.169.254/latest/api/token -H "X-aws-ec2-metadata-token-ttl-seconds: 300")
IP=$(curl -s -H "X-aws-ec2-metadata-token: $TOKEN" http://169.254.169.254/latest/meta-data/public-ipv4)
printf 'DOMAIN=%s.sslip.io\nOPERATOR_PASS=__OPERATOR_PASS__\nDEVICE_PASS=__DEVICE_PASS__\n' "${IP//./-}" > .env
chmod 600 .env
docker compose up -d --build
