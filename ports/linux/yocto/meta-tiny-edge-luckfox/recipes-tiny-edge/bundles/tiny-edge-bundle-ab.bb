# SPDX-License-Identifier: Apache-2.0
SUMMARY = "RAUC bundle of tiny-edge-image-ab"
LICENSE = "Apache-2.0"

COMPATIBLE_MACHINE = "luckfox-pico-plus-ab"

inherit bundle

RAUC_BUNDLE_COMPATIBLE = "tiny-edge-luckfox-pico-plus"
RAUC_BUNDLE_VERSION = "${TINY_EDGE_IMAGE_VERSION}"
RAUC_BUNDLE_FORMAT = "verity"
RAUC_BUNDLE_SLOTS = "rootfs"
RAUC_SLOT_rootfs = "tiny-edge-image-ab"
RAUC_SLOT_rootfs[fstype] = "ubifs"
