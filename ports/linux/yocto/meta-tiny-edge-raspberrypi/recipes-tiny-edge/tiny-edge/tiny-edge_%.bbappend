# SPDX-License-Identifier: Apache-2.0
TINY_EDGE_STATE_DIR:rpi = "/data/tiny-edge"
TINY_EDGE_FIRMWARE_HANDLER:rpi = "rauc"

do_install:append:rpi() {
    # RAUC streams the bundle: nothing is stored on the device.
    tiny_edge_set $conf firmware.download proxy
    tiny_edge_set $conf firmware.version_command "cat /etc/tiny-edge/image-version"
    # systemd's journal instead of /var/log/messages
    sed -i '/^log\.messages =/d' $conf
    tiny_edge_set $conf log.journal "!journalctl -n 2000 --no-pager"
}
