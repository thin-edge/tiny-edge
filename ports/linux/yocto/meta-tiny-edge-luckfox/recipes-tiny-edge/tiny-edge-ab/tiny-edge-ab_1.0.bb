# SPDX-License-Identifier: Apache-2.0
SUMMARY = "Boot environment access, watchdog, and clock for the A/B image"
LICENSE = "Apache-2.0"
LIC_FILES_CHKSUM = "file://${COMMON_LICENSE_DIR}/Apache-2.0;md5=89aea4e17d99a7cacdbeed46a0096b10"

SRC_URI = "file://fw_env.config file://tiny-edge-ab.init file://tiny-edge.default"
S = "${UNPACKDIR}"

COMPATIBLE_MACHINE = "luckfox-pico-plus-ab"

inherit update-rc.d
INITSCRIPT_NAME = "tiny-edge-ab"
INITSCRIPT_PARAMS = "defaults 20 80"

# Nothing to compile: no toolchain needed.
INHIBIT_DEFAULT_DEPS = "1"
do_configure[noexec] = "1"
do_compile[noexec] = "1"

do_install() {
    install -D -m 0644 ${S}/fw_env.config ${D}${sysconfdir}/fw_env.config
    install -D -m 0755 ${S}/tiny-edge-ab.init ${D}${sysconfdir}/init.d/tiny-edge-ab
    install -D -m 0644 ${S}/tiny-edge.default ${D}${sysconfdir}/default/tiny-edge
}

RDEPENDS:${PN} = "busybox libubootenv-bin"
