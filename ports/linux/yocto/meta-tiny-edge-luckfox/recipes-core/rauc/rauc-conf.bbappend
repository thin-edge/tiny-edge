# SPDX-License-Identifier: Apache-2.0
FILESEXTRAPATHS:prepend:luckfox-pico-plus-ab := "${THISDIR}/files:"

python () {
    if d.getVar('MACHINE') == 'luckfox-pico-plus-ab' and not d.getVar('TINY_EDGE_RAUC_KEYS'):
        raise bb.parse.SkipRecipe('set TINY_EDGE_RAUC_KEYS to the directory with key.pem and cert.pem')
}

do_install:append:luckfox-pico-plus-ab() {
    sed -i 's|@KEYRING@|${nonarch_libdir}/rauc/${RAUC_KEYRING_FILE}|' ${D}${nonarch_libdir}/rauc/system.conf
}
