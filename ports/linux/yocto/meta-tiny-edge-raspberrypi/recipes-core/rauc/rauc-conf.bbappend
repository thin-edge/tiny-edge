# SPDX-License-Identifier: Apache-2.0
FILESEXTRAPATHS:prepend := "${THISDIR}/files:"
SRC_URI += "file://tiny-edge-system.conf"

# The keyring is RAUC_KEYRING_FILE. By default, meta-rauc-raspberrypi sets it
# to a public example, with a ".." in its path that does not exist where the
# file is unpacked.
RAUC_KEYRING_FILE := "${@os.path.normpath(d.getVar('RAUC_KEYRING_FILE'))}"

do_install:append() {
    keyring=${nonarch_libdir}/rauc/$(basename ${RAUC_KEYRING_FILE})
    install -m 0644 ${UNPACKDIR}/tiny-edge-system.conf ${D}${nonarch_libdir}/rauc/system.conf
    sed -i "s|@KEYRING@|$keyring|; s|@MACHINE@|${MACHINE}|" ${D}${nonarch_libdir}/rauc/system.conf
    [ -s ${D}$keyring ] || bbfatal "no keyring at $keyring"
}

PACKAGE_ARCH = "${MACHINE_ARCH}"
