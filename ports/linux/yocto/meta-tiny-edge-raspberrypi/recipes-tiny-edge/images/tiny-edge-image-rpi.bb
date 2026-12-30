# SPDX-License-Identifier: Apache-2.0
SUMMARY = "Raspberry Pi image with tiny-edge and A/B updates through RAUC"
LICENSE = "Apache-2.0"

COMPATIBLE_MACHINE = "^rpi$"

inherit core-image

TINY_EDGE_IMAGE_VERSION ?= "1.0.0"

IMAGE_INSTALL = " \
    packagegroup-core-boot \
    kernel-image kernel-modules kernel-devicetree \
    rauc rauc-grow-data-part \
    tiny-edge tiny-edge-rpi-ab \
    ${CORE_IMAGE_EXTRA_INSTALL} \
"

# tiny-edge confirms a new image once it reaches Cumulocity. This service
# would confirm it at every boot.
BAD_RECOMMENDATIONS += "rauc-mark-good"

# U-Boot loads the kernel from the slot, not from /boot.
RPI_EXTRA_IMAGE_BOOT_FILES:remove = "${KERNEL_IMAGETYPE}"

# The size of each root file system's partition, and so the largest update.
TINY_EDGE_SLOT_MIB ?= "1024"
WKS_FILE = "tiny-edge-rpi-ab.wks.in"

# The fstab of meta-rauc-raspberrypi has the partitions already.
WIC_CREATE_EXTRA_ARGS += "--no-fstab-update"

# For RAUC's adaptive updates, which download only the changed blocks: blocks
# of 4 KiB, and the same layout in every build.
EXTRA_IMAGECMD:ext4 = "-i 4096 -b 4096 -E hash_seed=86ca73ff-7379-40bd-a098-fcb03a6e719d"

tiny_edge_image_version() {
    echo "${TINY_EDGE_IMAGE_VERSION}" > ${IMAGE_ROOTFS}${sysconfdir}/tiny-edge/image-version
}
ROOTFS_POSTPROCESS_COMMAND += "tiny_edge_image_version"
do_rootfs[vardeps] += "TINY_EDGE_IMAGE_VERSION"
