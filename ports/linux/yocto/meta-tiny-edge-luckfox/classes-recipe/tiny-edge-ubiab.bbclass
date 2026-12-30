# SPDX-License-Identifier: Apache-2.0
#
# Image type "ubiab": one UBI image with the U-Boot environment (twice), two
# root volumes, and a data volume. Both root volumes get this image, so the
# device has something to fall back to from the start.
#
# The volume ids are fixed: RAUC's system.conf names /dev/ubi0_2 and
# /dev/ubi0_3.

IMAGE_TYPEDEP:ubiab = "ubifs"
do_image_ubiab[depends] += "mtd-utils-native:do_populate_sysroot"

ubiab_volume() {
    printf '[%s]\nmode=ubi\nvol_id=%s\nvol_type=dynamic\nvol_name=%s\nvol_size=%s\n' "$2" "$1" "$2" "$3"
    [ -z "$4" ] || echo "$4"
}

IMAGE_CMD:ubiab () {
    root=${IMGDEPLOYDIR}/${IMAGE_NAME}.ubifs
    cfg=${WORKDIR}/ubiab.cfg
    {
        ubiab_volume 0 uboot_env 124KiB
        ubiab_volume 1 uboot_env_r 124KiB
        ubiab_volume 2 rootfs_a ${TINY_EDGE_SLOT_MIB}MiB "image=$root"
        ubiab_volume 3 rootfs_b ${TINY_EDGE_SLOT_MIB}MiB "image=$root"
        # Empty: the kernel formats it at the first mount.
        ubiab_volume 4 data 4MiB "vol_flags=autoresize"
    } > $cfg
    ubinize -o ${IMGDEPLOYDIR}/${IMAGE_NAME}.ubiab ${UBINIZE_ARGS} $cfg
}
