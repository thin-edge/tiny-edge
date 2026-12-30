#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
#
# Builds the tiny-edge container (examples/docker) and starts it against a
# tenant, then prints the registration URL to open in Cumulocity.
#
#   ports/linux/examples/docker/run.sh <tenant-host> [<device-id>]
#
# The container is named tiny-edge-<device-id> (default tiny-edge-demo),
# and keeps its key, certificate and application in the volume of the same
# name, so a second run connects at once. Remove both to start over:
#
#   docker rm -f tiny-edge-demo && docker volume rm tiny-edge-demo

set -eu

if [ $# -lt 1 ]; then
	echo "usage: run.sh <tenant-host> [<device-id>]" >&2
	exit 2
fi
tenant=$1
device=${2:-}
name=tiny-edge-${device:-demo}
root=$(cd "$(dirname "$0")/../../../.." && pwd)

docker build -f "$root/ports/linux/examples/docker/Dockerfile" \
	-t tiny-edge-demo "$root"

docker rm -f "$name" >/dev/null 2>&1 || true
docker run -d --name "$name" --hostname "$name" \
	-v "$name:/data" \
	-e C8Y_URL="$tenant" ${device:+-e DEVICE_ID="$device"} \
	tiny-edge-demo >/dev/null

echo "started $name; its log: docker logs -f $name"

# A new device writes its registration URL; a registered one connects.
i=0
while [ $i -lt 30 ]; do
	if url=$(docker exec "$name" cat /data/tiny-edge/registration-url 2>/dev/null); then
		echo
		echo "Register the device in Cumulocity by opening:"
		echo
		echo "  $url"
		exit 0
	fi
	if docker logs "$name" 2>&1 | grep -q 'connected'; then
		echo "the device is registered and connected"
		exit 0
	fi
	if [ "$(docker inspect -f '{{.State.Running}}' "$name")" != true ]; then
		docker logs "$name" >&2
		echo "the container stopped" >&2
		exit 1
	fi
	sleep 1
	i=$((i + 1))
done
echo "no registration URL yet; see docker logs $name" >&2
exit 1
