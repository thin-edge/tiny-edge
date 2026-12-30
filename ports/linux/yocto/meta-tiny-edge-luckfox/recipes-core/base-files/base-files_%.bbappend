# SPDX-License-Identifier: Apache-2.0
do_install:append:luckfox-pico-plus-ab() {
    install -d ${D}/data
    echo 'ubi0:data /data ubifs defaults,noatime 0 0' >> ${D}${sysconfdir}/fstab
}
FILES:${PN}:append:luckfox-pico-plus-ab = " /data"
