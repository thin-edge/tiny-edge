# SPDX-License-Identifier: Apache-2.0
SUMMARY = "systemd settings for the Raspberry Pi A/B image with tiny-edge"
LICENSE = "Apache-2.0"
LIC_FILES_CHKSUM = "file://${COMMON_LICENSE_DIR}/Apache-2.0;md5=89aea4e17d99a7cacdbeed46a0096b10"

SRC_URI = "file://tiny-edge-start file://tiny-edge-ab.conf file://watchdog.conf file://dropbear.conf"
S = "${UNPACKDIR}"

COMPATIBLE_MACHINE = "^rpi$"

inherit features_check
REQUIRED_DISTRO_FEATURES = "systemd"

# Nothing to compile: no toolchain needed.
INHIBIT_DEFAULT_DEPS = "1"
do_configure[noexec] = "1"
do_compile[noexec] = "1"

do_install() {
    install -D -m 0755 ${S}/tiny-edge-start ${D}${libexecdir}/tiny-edge-start
    install -D -m 0644 ${S}/tiny-edge-ab.conf ${D}${systemd_system_unitdir}/tiny-edge.service.d/ab.conf
    install -D -m 0644 ${S}/watchdog.conf ${D}${systemd_unitdir}/system.conf.d/50-tiny-edge-watchdog.conf
    install -D -m 0644 ${S}/dropbear.conf ${D}${systemd_system_unitdir}/dropbearkey.service.d/tiny-edge.conf
    install -D -m 0644 ${S}/dropbear.conf ${D}${systemd_system_unitdir}/dropbear@.service.d/tiny-edge.conf
    # Only the key's service has the condition.
    sed -i '/^ConditionPathExists/d' ${D}${systemd_system_unitdir}/dropbear@.service.d/tiny-edge.conf
}

FILES:${PN} = "${libexecdir} ${systemd_unitdir}"
RDEPENDS:${PN} = "tiny-edge"
