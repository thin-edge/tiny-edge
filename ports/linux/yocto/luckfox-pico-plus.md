# A/B updates on the Luckfox Pico Plus

The layer `meta-tiny-edge-luckfox` builds an image for the Luckfox Pico Plus
(RV1103, 128 MB of SPI NAND) with two root file systems. Cumulocity sends an
update, RAUC writes it to the slot that is not running, and U-Boot goes back
to the old slot when the new one does not reach Cumulocity.

**Not run on a board yet.** See [What was tested](#what-was-tested), and
[Before you flash](#before-you-flash).

## Flash layout

| MTD partition | Size | Holds |
|---|---|---|
| `spl` | 128 KiB | The first-stage loader |
| `uboot` | 1 MiB | U-Boot. An update does not touch it |
| `ubi` | The rest | The UBI volumes below |

| UBI volume | Size | Holds |
|---|---|---|
| `uboot_env`, `uboot_env_r` | 124 KiB each | U-Boot's environment, twice |
| `rootfs_a`, `rootfs_b` | 48 MiB each | A root file system with its kernel (`TINY_EDGE_SLOT_MIB`) |
| `data` | What is left, about 20 MiB | `/data`: the device's key and certificate, and RAUC's status |

An image larger than a slot fails the build.

## Build

You need a Linux machine with about 100 GB of free disk. The layers, all on
their `wrynose` branch (BitBake on `2.18`):

```sh
git clone -b 2.18 https://git.openembedded.org/bitbake
for u in https://git.openembedded.org/openembedded-core \
	https://git.openembedded.org/meta-openembedded \
	https://git.yoctoproject.org/meta-arm \
	https://git.yoctoproject.org/meta-rockchip \
	https://github.com/rauc/meta-rauc \
	https://github.com/rzeldent/meta-rv110x; do
	git clone -b wrynose "$u"
done
git clone https://github.com/thin-edge/tiny-edge.git
ln -s ../bitbake openembedded-core/bitbake

. openembedded-core/oe-init-build-env build
for l in meta-openembedded/meta-oe meta-arm/meta-arm-toolchain \
	meta-arm/meta-arm meta-rockchip meta-rv110x meta-rauc \
	tiny-edge/ports/linux/yocto/meta-tiny-edge \
	tiny-edge/ports/linux/yocto/meta-tiny-edge-luckfox; do
	bitbake-layers add-layer "../$l"
done
```

Updates are signed. Create the key once, keep it secret, and back it up: a
device accepts only bundles signed with it.

```sh
mkdir -m 700 ~/tiny-edge-keys
openssl req -x509 -newkey rsa:4096 -nodes -days 7300 -subj "/CN=tiny-edge bundles" \
	-keyout ~/tiny-edge-keys/key.pem -out ~/tiny-edge-keys/cert.pem
```

In `conf/local.conf`:

```bitbake
MACHINE = "luckfox-pico-plus-ab"
DISTRO = "luckfox"
DISTRO_FEATURES:append = " rauc"
TINY_EDGE_RAUC_KEYS = "/home/you/tiny-edge-keys"
TINY_EDGE_C8Y_URL = "example.cumulocity.com"
TINY_EDGE_IMAGE_VERSION = "1.0.0"
```

`TINY_EDGE_C8Y_URL` can also stay empty: set the domain on the device then, as
[After the first boot](#after-the-first-boot) shows. Do not set it in `/etc`,
which each update replaces.

The image has no login. For SSH while you develop, add
`CORE_IMAGE_EXTRA_INSTALL = "dropbear"` and a key or password of your own.

```sh
bitbake tiny-edge-image-ab    # the first image: a .ubiab file
bitbake tiny-edge-bundle-ab   # an update: a .raucb file
```

## Before you flash

Flashing replaces everything in the NAND: the vendor's system, `/oem`, and
`/userdata`. Before you do:

- Copy what you need from the board, and get the vendor's image, with which
  Rockchip's tool restores it over USB.
- Have a USB serial adapter on UART2 (115200). Without it, you do not see
  why a board does not start.
- Check the NAND: `cat /sys/class/mtd/mtd0/{writesize,erasesize}` must say
  2048 and 131072.

Then erase the whole NAND, and write these files from
`tmp/deploy/images/luckfox-pico-plus-ab/`:

| Offset | File |
|---|---|
| `0x0` | `idbloader.img` |
| `0x20000` | `u-boot.img` |
| `0x120000` | `tiny-edge-image-ab-*.ubiab` |

The next section does it over USB.

## Try the loader first

A board in Maskrom mode can run the first-stage loader from memory. Nothing is
written to the flash, so the vendor's system stays, and with it a BOOT button
that works. Not tried on a board yet.

You need the files of the next section, and preferably a 3.3 V serial adapter
on the console (115200 baud): board pin 1 (`1B2_D`, transmit) to the adapter's
receive pin, and pin 3 (`GND`) to its ground.

1. Pack the loader into a file for `upgrade_tool`:

   ```sh
   ./luckfox-usb-loader.py download.bin idbloader.img test-loader.bin
   ```

2. Unplug the board. Hold BOOT, plug in the USB cable, and **release BOOT**:
   the loader reads the button too.
3. Run it, and watch the console and the USB devices of the computer:

   ```sh
   sudo ./upgrade_tool ld
   sudo ./upgrade_tool db test-loader.bin
   ```

`upgrade_tool` waits for an answer that this loader does not give, so it may
report an error. What counts is what the board does:

| Board | Meaning |
|---|---|
| The console shows `U-Boot SPL`, then `failed to boot from all boot devices`. USB goes away and comes back in Maskrom mode | The loader runs, finds no U-Boot where the vendor's layout has none, and gets back to Maskrom mode |
| USB goes away and the vendor's system starts | The loader runs and restarts the board, but the request for Maskrom mode is lost |
| USB goes away and stays away | The loader hangs. Do not flash it |
| USB does not go away | The loader was not started |

Unplug the board to get back to the vendor's system.

This does not show that the loader can start U-Boot from the flash, or that
U-Boot and Linux work.

## Flash over USB

The writing works on a Pico Plus, but no image has started on one yet: the
first attempt had a loader that did not know the flash chip, and left the board
without USB. Try the loader from memory first, as the next section says. The
steps follow
[luckfox-yocto's script](https://github.com/rzeldent/luckfox-yocto/blob/main/flash_spi_nand.sh)
for the Pico Mini, which has the same chip and the same offsets.

You need, beside the three files above:

- Rockchip's `upgrade_tool`, from
  [Luckfox's flashing page](https://wiki.luckfox.com/Luckfox-Pico-Plus-Mini/Flash-image/).
  There is a version for macOS and one for Linux (x86-64). It is closed source.
- The vendor's `Luckfox_Pico_Plus_Flash_*.zip`, linked on the same page. Its
  `update.img` restores the board, and its `download.bin` is the loader that
  `upgrade_tool` needs.

1. Unplug the board and take out the SD card. Hold BOOT, plug the USB cable
   into the computer, and release BOOT.
2. Check that the board is there. `ld` must list one device, in Maskrom mode:

   ```sh
   sudo ./upgrade_tool ld
   ```

3. Load the loader. This writes nothing to the flash:

   ```sh
   sudo ./upgrade_tool db download.bin
   ```

4. Erase the flash. From here on, the vendor's system is gone:

   ```sh
   sudo ./upgrade_tool el 0x0 0x40000
   ```

5. Write the files, the first-stage loader last. Offsets are in sectors of 512
   bytes; a UBI image also needs its size in sectors. Stop if a command fails:

   ```sh
   image=tiny-edge-image-ab-luckfox-pico-plus-ab.rootfs.ubiab
   sudo ./upgrade_tool wl 0x900 $(($(wc -c <$image) / 512)) $image
   sudo ./upgrade_tool wl 0x100 u-boot.img
   sudo ./upgrade_tool wl 0x0 idbloader.img
   ```

6. Restart the board:

   ```sh
   sudo ./upgrade_tool rd
   ```

The serial console shows `A/B: slot A`, then the kernel, then a login.

To go back to the vendor's system, start again with step 1, then:

```sh
sudo ./upgrade_tool uf update.img
```

### If BOOT does nothing

The BOOT button is read by the software in the flash, not by the chip. This
image's first-stage loader reads it, and enters Maskrom mode by itself when it
finds no U-Boot. Neither has been tried on a board yet.

A loader that stops earlier leaves the board without USB. The chip then enters
Maskrom mode only if it cannot read the flash when it gets power:

1. Unplug the board and take out the SD card.
2. Connect pin 6 (clock) of the flash chip to ground, for example to the metal
   cover of the SD card slot. The chip is next to the BOOT button. With the USB
   socket at the top, pin 6 is on the side of the button, second from the
   bottom. Do not touch pin 8, the top one: it carries power.
3. Plug in the USB cable, wait two seconds, and remove the connection.
4. Go on with step 2 above.

This can damage the board.

## After the first boot

If the image has no Cumulocity domain, or the device needs another one, write
it to the data volume. Updates keep it:

```sh
echo example.cumulocity.com > /data/c8y-url
/etc/init.d/tiny-edge restart
cat /data/tiny-edge/registration-url    # open it to register the device
```

## Update

1. Raise `TINY_EDGE_IMAGE_VERSION` and build `tiny-edge-bundle-ab`.
2. Add the `.raucb` file to Cumulocity's firmware repository, with exactly
   that version.
3. Install it on the device from Device management.

RAUC streams the bundle into the other slot, so the device needs no room for
it. The new image gets 3 boots, of up to 15 minutes each, to reach
Cumulocity.

## How a slot is picked

U-Boot reads RAUC's variables (`fw_printenv` shows them): `BOOT_ORDER`, and
the boots each slot has left.

| `BOOT_x_LEFT` | Meaning |
|---|---|
| 9 | Confirmed. Reboots do not lower it, and write nothing to the flash |
| 3 to 1 | On trial: each boot takes one |
| 0 | Not used |

A slot whose kernel does not load is skipped. When neither boots, both are
tried again.

## Limits

- **A new image without a working agent.** When Linux runs but tiny-edge does
  not, nothing reboots the device. Each power cycle uses up one of the 3
  boots, and then the old image is back.
- **A hang before the watchdog starts.** A kernel panic reboots after 10
  seconds. The watchdog covers the time from the init script on; a kernel
  that hangs before that needs a power cycle.
- **U-Boot is not updated**, and is not redundant.
- **Files outside `/data`** do not survive an update.
- **Memory.** The board has 64 MB. RAUC runs without its D-Bus service to
  save some of it.

## What was tested

- BitBake resolved the image and the bundle, with every task (a dry run),
  and unpacked the recipes this layer adds to, except the kernel and U-Boot.
- U-Boot, with meta-rv110x's patches and this layer's settings, compiled for
  the board.
- The boot script ran in U-Boot's simulator, on a simulated 128 MB NAND with
  an image from this layer's image class: first boot, ordinary reboots, a
  trial that runs out, a confirmation, a damaged slot, and two damaged slots.
- RAUC 1.15.2 with this layer's `system.conf` wrote the values that the boot
  script expects, and accepted a signed bundle.
- The board's device tree compiled with the watchdog.
- The complete image built on meta-tedge's runner.
- `idbloader.img` and `u-boot.img` ran on an emulated Cortex-A7 (Unicorn, the
  CPU part of QEMU) with models of the flash, the serial port, the BOOT button,
  and the boot ROM. They started that image up to the kernel's entry point.
  BOOT, and a missing U-Boot, led to Maskrom mode. So did the test in "Try the
  loader first", with the vendor's files in the flash and without a write to it.
- The image's root file system ran in QEMU with a generic Arm kernel on a
  simulated NAND, in turn with the emulated U-Boot: an update with the signed
  bundle, its confirmation, the return to the old slot after three starts
  without one, and a power cut during an update. `/data` stayed.
- In the same setup, tiny-edge's RAUC handler streamed the bundle over HTTP
  into the other slot, also when the server dropped a connection. RAUC used
  about 5 MB of memory. The bundle came from a test server, not from
  Cumulocity.
- The image's own kernel has the drivers for the flash, UBI, streaming, verity
  bundles, Ethernet, and the watchdog built in. It did not run.
- Power cuts at 26 of the 121 flash operations that count a trial start, and at
  39 of the 1513 of the first start, left a board that starts.

The loader does not check U-Boot for damage. If writing `u-boot.img` was
interrupted, the board can hang; hold BOOT while plugging it in, and write the
file again.

Not tested: anything on a board, such as the memory setup, clocks, the image's
own kernel, the network, the watchdog, and streaming within the board's memory.
The models follow U-Boot's drivers, so they do not show where those are wrong
about the hardware.
