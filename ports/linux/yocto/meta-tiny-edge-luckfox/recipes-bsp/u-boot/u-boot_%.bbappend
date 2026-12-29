# SPDX-License-Identifier: Apache-2.0
FILESEXTRAPATHS:prepend := "${THISDIR}/files:"

SRC_URI:append:luckfox-pico-plus-ab = " \
    file://tiny-edge-ab.cfg \
    file://tiny-edge-ab.env \
    file://rv1106-luckfox-pico-plus-u-boot.dtsi \
    file://0100-rockchip-rv1106-usb-download-mode.patch \
"

do_configure:prepend:luckfox-pico-plus-ab() {
    install -m 0644 ${UNPACKDIR}/tiny-edge-ab.env ${S}/board/rockchip/evb_rv1106/
    install -m 0644 ${UNPACKDIR}/rv1106-luckfox-pico-plus-u-boot.dtsi ${S}/arch/arm/dts/
}

# Without the flash in its device tree, the first-stage loader stops silently.
do_compile:append:luckfox-pico-plus-ab() {
    for dtb in $(find ${B} -path '*/spl/u-boot-spl.dtb'); do
        fdtget $dtb /soc/spi@ffac0000/flash@0 compatible || bbfatal "no flash in $dtb"
    done
}
