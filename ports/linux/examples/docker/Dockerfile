# SPDX-License-Identifier: Apache-2.0
#
# tiny-edge in a container, to try the Linux agent against a tenant from a
# laptop. Firmware update works too: it installs an application directory
# with tiny-edge-ab (examples/firmware/ab-dir), with no reboot.
#
# Build from the repository's root:
#
#   docker build -f ports/linux/examples/docker/Dockerfile -t tiny-edge .
#
# or use run.sh next to this file.

FROM alpine:3.20 AS build
RUN apk add --no-cache build-base cmake linux-headers python3
COPY . /src
RUN cmake -S /src/ports/linux -B /build -DCMAKE_BUILD_TYPE=MinSizeRel \
		-DTEDGE_LINUX_STATIC=ON -DTEDGE_LINUX_TESTS=OFF \
	&& cmake --build /build -j"$(nproc)" \
	&& ls -l /build/tiny-edge

FROM alpine:3.20
COPY --from=build /build/tiny-edge /usr/bin/tiny-edge
COPY ports/linux/examples/firmware/ab-dir/tiny-edge-ab /usr/bin/tiny-edge-ab
COPY ports/linux/examples/firmware/ab-dir/make-image.sh /usr/bin/make-image.sh
COPY ports/linux/examples/docker/tiny-edge.conf /etc/tiny-edge/tiny-edge.conf
COPY ports/linux/examples/docker/entrypoint.sh /usr/bin/entrypoint.sh
RUN chmod 600 /etc/tiny-edge/tiny-edge.conf \
	&& addgroup -S tiny-edge \
	&& mkdir -p /run/tiny-edge

# The device key, certificate, device ID and the application's slots.
VOLUME /data
ENV TINY_EDGE_AB_DIR=/data/app
ENTRYPOINT ["/usr/bin/entrypoint.sh"]
