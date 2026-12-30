# SPDX-License-Identifier: Apache-2.0
TINY_EDGE_STATE_DIR:luckfox-pico-plus-ab = "/data/tiny-edge"
TINY_EDGE_FIRMWARE_HANDLER:luckfox-pico-plus-ab = "rauc"

do_install:append:luckfox-pico-plus-ab() {
    # RAUC streams the bundle: there is no room to store one.
    tiny_edge_set $conf firmware.download proxy
    tiny_edge_set $conf firmware.version_command "cat /etc/tiny-edge/image-version"
}
