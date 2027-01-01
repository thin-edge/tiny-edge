# A/B updates on a Raspberry Pi

The layer `meta-tiny-edge-raspberrypi` builds an image with tiny-edge and two
root file systems. Cumulocity sends an update, RAUC writes it to the slot that
is not running, and U-Boot goes back to the old slot when the new one does not
reach Cumulocity.

The partitions, U-Boot, and the kernel settings come from RAUC's own Raspberry
Pi layer, `meta-rauc-raspberrypi`. This layer changes what tiny-edge needs:

| File | What it does |
|---|---|
| [tiny-edge-boot.cmd.in](meta-tiny-edge-raspberrypi/recipes-bsp/rpi-u-boot-scr/files/tiny-edge-boot.cmd.in) | Picks the slot. It counts only the boots of an unconfirmed image; RAUC's example counts every boot |
| [tiny-edge-system.conf](meta-tiny-edge-raspberrypi/recipes-core/rauc/files/tiny-edge-system.conf) | RAUC's slots and the boots a new image gets |
| [tiny-edge_%.bbappend](meta-tiny-edge-raspberrypi/recipes-tiny-edge/tiny-edge/tiny-edge_%25.bbappend) | Sets the agent's `rauc` handler, streaming, and the state directory on `/data` |
| [tiny-edge-image-rpi.bb](meta-tiny-edge-raspberrypi/recipes-tiny-edge/images/tiny-edge-image-rpi.bb) | The image, without `rauc-mark-good.service`: tiny-edge confirms an update |

**Updated through Cumulocity on a Raspberry Pi 4.** The rollback ran only in an
emulator. See [What was tested](#what-was-tested).

## SD card layout

| Partition | Holds |
|---|---|
| `mmcblk0p1` | `/boot`: the firmware, device trees, U-Boot, and its environment. An update does not touch it |
| `mmcblk0p2`, `mmcblk0p3` | A root file system with its kernel, 1 GiB each (`TINY_EDGE_SLOT_MIB`) |
| `mmcblk0p5` | `/data`, 100 MB: the device's key and certificate, the SSH host key, and RAUC's status |
| `mmcblk0p6` | `/home`: the rest of the card |

## Build

[meta-tedge](https://github.com/thin-edge/meta-tedge) has a
[kas](https://kas.readthedocs.io) project for it. On a Linux machine with
about 100 GB of free disk, `kas`, and `just`:

```sh
git clone -b wrynose https://github.com/thin-edge/meta-tedge.git
cd meta-tedge/kas
export TINY_EDGE_C8Y_URL=example.cumulocity.com
IMAGE_VERSION=1.0.0 just build-project projects/tiny-edge-raspberrypi.yaml
```

The machine is `raspberrypi-armv8`: one image for the Raspberry Pi 3, 4, 5,
and Zero 2 W. The files are in `build/tmp/deploy/images/raspberrypi-armv8`:

| File | Use |
|---|---|
| `tiny-edge-image-rpi-raspberrypi-armv8.rootfs.wic.bz2` | The first image, for the SD card |
| `tiny-edge-bundle-rpi-raspberrypi-armv8.raucb` | An update |

**For development only:** root has no password, and the bundles are signed
with a public example key, so anyone can sign an update. For your own key, set
`RAUC_KEY_FILE`, `RAUC_CERT_FILE`, and `RAUC_KEYRING_FILE` as [meta-tedge's
guide](https://github.com/thin-edge/meta-tedge/blob/wrynose/kas/README.md)
shows. For another login, change `EXTRA_IMAGE_FEATURES` in the project.

## First boot

Write the `.wic.bz2` file to an SD card, for example with Raspberry Pi Imager
("Use custom"). Connect Ethernet: the image has no firmware for Wi-Fi and
Bluetooth.

If the image has no Cumulocity domain, or the device needs another one, write
it to the data partition. Updates keep it:

```sh
echo example.cumulocity.com > /data/c8y-url
systemctl restart tiny-edge
cat /data/tiny-edge/registration-url    # open it to register the device
```

## Update

1. Build again with a higher version, such as `IMAGE_VERSION=1.1.0`.
2. Add the `.raucb` file to Cumulocity's firmware repository, with exactly
   that version.
3. Install it on the device from Device management.

What happens on the device:

1. tiny-edge runs `/usr/lib/tiny-edge/firmware-rauc install` with a local
   address. RAUC checks the signature and streams the bundle into the other
   slot, so the bundle is never stored on the device.
2. RAUC gives the new slot 3 boots and puts it first. The device reboots.
3. Once the new image reaches Cumulocity, tiny-edge runs `rauc status
   mark-good`, and Cumulocity shows the new version.
4. If it does not get there within 15 minutes, the device reboots, and
   tiny-edge marks the new slot bad and returns to the old one. If the image
   does not even start tiny-edge, U-Boot returns after 3 boots. Either way,
   the update shows as failed.

To watch it:

```sh
rauc status
fw_printenv BOOT_ORDER BOOT_A_LEFT BOOT_B_LEFT
journalctl -u tiny-edge -u rauc -f
```

| `BOOT_x_LEFT` | Meaning |
|---|---|
| 9 | Confirmed. Reboots do not lower it |
| 3 to 1 | On trial: each boot takes one |
| 0 | Not used |

To try an update without Cumulocity, copy a bundle to the device:

```sh
rauc install /home/root/update.raucb && reboot
rauc status mark-good    # after the reboot; without it, the old slot returns
```

## Limits

- **`/boot` is not updated**, and is not redundant: the firmware, the device
  trees, and U-Boot stay those of the first image.
- **A new image without a working agent.** When Linux runs but tiny-edge does
  not, nothing reboots the device. Each power cycle uses up one of the 3
  boots, and then the old image is back.
- **Files outside `/data` and `/home`** do not survive an update.
- **An image must fit its slot.** `TINY_EDGE_SLOT_MIB` in the first image sets
  the size, and an update cannot change it.
- **Logs are kept in memory**, so a restart loses them, including those of an
  update.

## What was tested

On a Raspberry Pi 4 Model B:

- The first boot, the registration, and an update from 1.0.0 to 1.1.0 requested
  through Cumulocity. The operation was successful, the new slot was confirmed
  and stayed after another restart, and `/data` was kept.
- The watchdog runs, and did not reset the healthy system.

In an emulator:

- The boot script ran in U-Boot 2026.01, with the board's configuration, on
  QEMU's Raspberry Pi 3 with a stand-in kernel: first boot, repeated reboots of
  a confirmed slot, a trial that runs out, a slot without a kernel, and no
  slot left.
- The image and two versions of the bundle built on meta-tedge's runner.
- That image ran on QEMU's Raspberry Pi 3, with its own U-Boot and kernel. The
  handler's steps were run by hand, with the bundles streamed from a local web
  server:
  - an update, its confirmation, and more reboots; `/data` stayed
  - `rollback`, and the return to the old slot after three starts without a
    confirmation
  - a power cut during an update, and the same update again
  - a bundle with damaged data, and one with a damaged signature: both refused
- An adaptive update between two images that differ only in their version
  downloaded 30% of the bundle.

Not tested: a rollback on a real board, the watchdog resetting a system that
hangs (it is off in QEMU, which resets at once when it starts), and the other
Raspberry Pi models.
