# SPDX-License-Identifier: Apache-2.0
SUMMARY = "Lightweight Cumulocity device-management agent from thin-edge.io"
HOMEPAGE = "https://github.com/thin-edge/tiny-edge"
SECTION = "net"

# mbedTLS is linked in statically, hence its license.
LICENSE = "Apache-2.0 & (Apache-2.0 | GPL-2.0-or-later)"
LIC_FILES_CHKSUM = "file://LICENSE;md5=86d3f3a95c324c9479bd8986968f4327 \
                    file://mbedtls-${MBEDTLS_VERSION}/LICENSE;md5=379d5819937a6c2f1ef1630d341e026d"

MBEDTLS_VERSION = "4.1.0"
PV = "0.11.0+git"
SRCREV = "e780854cc6f8f8c4a709ad6f3bdcb2030346cecc"
# nobranch: SRCREV may be a commit of a branch that is not merged.
# The release of mbedTLS, and its checksum, are those of
# ports/posix/cmake/mbedtls.cmake: change them together.
SRC_URI = "git://github.com/thin-edge/tiny-edge.git;protocol=https;nobranch=1;destsuffix=${BP} \
           https://github.com/Mbed-TLS/mbedtls/releases/download/mbedtls-${MBEDTLS_VERSION}/mbedtls-${MBEDTLS_VERSION}.tar.bz2;subdir=${BP};name=mbedtls"
SRC_URI[mbedtls.sha256sum] = "377a09cf8eb81b5fb2707045e5522d5489d3309fed5006c9874e60558fc81d10"

inherit cmake systemd update-rc.d

OECMAKE_SOURCEPATH = "${S}/ports/linux"

# Settings for the image's /etc/tiny-edge/tiny-edge.conf. Empty: the agent's
# default. On an A/B system, the state directory must be on a partition that
# both slots mount.
TINY_EDGE_C8Y_URL ?= ""
TINY_EDGE_STATE_DIR ?= ""
# A handler of tiny-edge-handlers (rauc, mender, http, app-dir, openwrt), or
# the path of your own.
TINY_EDGE_FIRMWARE_HANDLER ?= ""

PACKAGECONFIG ??= "firmware shell log-upload remote-access"
PACKAGECONFIG[firmware] = "-DTEDGE_FIRMWARE_UPDATE=ON,-DTEDGE_FIRMWARE_UPDATE=OFF"
PACKAGECONFIG[shell] = "-DTEDGE_SHELL_COMMAND=ON,-DTEDGE_SHELL_COMMAND=OFF"
PACKAGECONFIG[log-upload] = "-DTEDGE_LOG_UPLOAD=ON,-DTEDGE_LOG_UPLOAD=OFF"
PACKAGECONFIG[remote-access] = "-DTEDGE_REMOTE_ACCESS=ON,-DTEDGE_REMOTE_ACCESS=OFF"

# The build strips the binary itself by default; here, packaging does.
EXTRA_OECMAKE = " \
    -DTEDGE_MBEDTLS_FETCH=ON \
    -DFETCHCONTENT_SOURCE_DIR_MBEDTLS=${S}/mbedtls-${MBEDTLS_VERSION} \
    -DTEDGE_LINUX_TESTS=OFF \
    -DTEDGE_LINUX_STRIP=OFF \
    -DTEDGE_LINUX_SYSTEMD_UNIT_DIR=${systemd_system_unitdir} \
    -DTEDGE_LINUX_INSTALL_SYSTEMD=${@bb.utils.contains('DISTRO_FEATURES', 'systemd', 'ON', 'OFF', d)} \
    -DTEDGE_LINUX_INSTALL_SYSV=${@bb.utils.contains('DISTRO_FEATURES', 'sysvinit', 'ON', 'OFF', d)} \
"

do_install:append() {
    conf=${D}${sysconfdir}/tiny-edge/tiny-edge.conf
    handler="${TINY_EDGE_FIRMWARE_HANDLER}"
    case "$handler" in
    "" | /*) ;;
    *) handler=${nonarch_libdir}/tiny-edge/firmware-$handler ;;
    esac
    tiny_edge_set $conf c8y.url "${TINY_EDGE_C8Y_URL}"
    tiny_edge_set $conf agent.state_dir "${TINY_EDGE_STATE_DIR}"
    tiny_edge_set $conf firmware.handler "$handler"
}

# tiny_edge_set <file> <key> <value>: uncomment a setting and set it.
tiny_edge_set() {
    [ -n "$3" ] || return 0
    grep -q "^#$2 =" $1 || bbfatal "tiny-edge.conf has no setting $2"
    sed -i "s|^#$2 =.*|$2 = $3|" $1
}

SYSTEMD_SERVICE:${PN} = "tiny-edge.service"
INITSCRIPT_NAME = "tiny-edge"
INITSCRIPT_PARAMS = "defaults 95 05"

PACKAGES =+ "${PN}-handlers"
SUMMARY:${PN}-handlers = "tiny-edge firmware handlers for RAUC, Mender, and others"
FILES:${PN}-handlers = "${nonarch_libdir}/tiny-edge"
ALLOW_EMPTY:${PN}-handlers = "1"
RDEPENDS:${PN} += "${@'${PN}-handlers' if d.getVar('TINY_EDGE_FIRMWARE_HANDLER') and not d.getVar('TINY_EDGE_FIRMWARE_HANDLER').startswith('/') else ''}"

CONFFILES:${PN} = "${sysconfdir}/tiny-edge/tiny-edge.conf"
