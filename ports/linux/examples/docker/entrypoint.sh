#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
#
# Starts tiny-edge in the container (examples/docker), with the tenant from
# C8Y_URL and, optionally, the external ID from DEVICE_ID and a one-time
# password from TINY_EDGE_OTP. Any arguments go to tiny-edge, so
# "docker run ... tiny-edge --check" prints the settings.

set -eu

if [ -z "${C8Y_URL:-}" ]; then
	echo "entrypoint: set C8Y_URL to the tenant's host" >&2
	exit 78
fi

set -- -t "$C8Y_URL" ${DEVICE_ID:+-d "$DEVICE_ID"} "$@"
exec /usr/bin/tiny-edge "$@"
