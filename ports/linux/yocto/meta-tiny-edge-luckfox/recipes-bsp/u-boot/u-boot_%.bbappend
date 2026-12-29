# SPDX-License-Identifier: Apache-2.0
FILESEXTRAPATHS:prepend := "${THISDIR}/files:"

SRC_URI:append:luckfox-pico-plus-ab = " \
    file://tiny-edge-ab.cfg \
    file://tiny-edge-ab.env \
"

do_configure:prepend:luckfox-pico-plus-ab() {
    install -m 0644 ${UNPACKDIR}/tiny-edge-ab.env ${S}/board/rockchip/evb_rv1106/
}
