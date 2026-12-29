# SPDX-License-Identifier: Apache-2.0
FILESEXTRAPATHS:prepend := "${THISDIR}/files:"

SRC_URI:append:luckfox-pico-plus-ab = " \
    file://tiny-edge-ab.cfg \
    file://watchdog.dtsi \
"

# meta-rv110x's own append copies the board's device tree here first.
do_patch:append:luckfox-pico-plus-ab() {
    dts=${S}/arch/arm/boot/dts/rockchip/rv1106-luckfox-pico-plus.dts
    grep -q 'watchdog@ff5a0000' $dts || cat ${UNPACKDIR}/watchdog.dtsi >> $dts
}
