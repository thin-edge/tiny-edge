# SPDX-License-Identifier: Apache-2.0
# The script of meta-rauc-raspberrypi counts every boot and relies on
# rauc-mark-good.service to reset the count. Here, tiny-edge confirms an image.
FILESEXTRAPATHS:prepend := "${THISDIR}/files:"
SRC_URI += "file://tiny-edge-boot.cmd.in"

do_compile:prepend() {
    cp ${UNPACKDIR}/tiny-edge-boot.cmd.in ${UNPACKDIR}/boot.cmd.in
}
