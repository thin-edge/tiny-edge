# SPDX-License-Identifier: Apache-2.0
SUMMARY = "Small image with tiny-edge and A/B updates through RAUC"
LICENSE = "Apache-2.0"

COMPATIBLE_MACHINE = "luckfox-pico-plus-ab"

inherit core-image

IMAGE_FEATURES ?= ""
IMAGE_INSTALL = "packagegroup-core-boot rauc tiny-edge tiny-edge-ab ${CORE_IMAGE_EXTRA_INSTALL}"

# tiny-edge confirms a new image once it reaches Cumulocity. This service
# would confirm it at every boot.
BAD_RECOMMENDATIONS += "rauc-mark-good"

# The boot loader is not in the image, but the board needs both.
do_build[depends] += "virtual/bootloader:do_deploy"

tiny_edge_image_version() {
    echo "${TINY_EDGE_IMAGE_VERSION}" > ${IMAGE_ROOTFS}${sysconfdir}/tiny-edge/image-version
}
ROOTFS_POSTPROCESS_COMMAND += "tiny_edge_image_version"
do_rootfs[vardeps] += "TINY_EDGE_IMAGE_VERSION"
