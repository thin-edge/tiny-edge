# SPDX-License-Identifier: Apache-2.0
SUMMARY = "RAUC bundle of tiny-edge-image-rpi"
LICENSE = "Apache-2.0"

COMPATIBLE_MACHINE = "^rpi$"

inherit bundle

TINY_EDGE_IMAGE_VERSION ?= "1.0.0"

RAUC_BUNDLE_COMPATIBLE = "tiny-edge-${MACHINE}"
RAUC_BUNDLE_VERSION = "${TINY_EDGE_IMAGE_VERSION}"
RAUC_BUNDLE_FORMAT = "verity"
RAUC_BUNDLE_SLOTS = "rootfs"
RAUC_SLOT_rootfs = "tiny-edge-image-rpi"
RAUC_SLOT_rootfs[fstype] = "ext4"
RAUC_SLOT_rootfs[adaptive] = "block-hash-index"
