# tiny-edge in a Yocto image

The layer `meta-tiny-edge` builds the agent from source, for the Yocto LTS
releases scarthgap (5.0) and wrynose (6.0). It depends on `core` only.

```sh
git clone https://github.com/thin-edge/tiny-edge.git
bitbake-layers add-layer tiny-edge/ports/linux/yocto/meta-tiny-edge
```

In `local.conf`, or your image and distro:

```bitbake
IMAGE_INSTALL:append = " tiny-edge"
TINY_EDGE_C8Y_URL = "example.cumulocity.com"
```

| Variable | Effect |
|---|---|
| `TINY_EDGE_C8Y_URL` | `c8y.url` in `/etc/tiny-edge/tiny-edge.conf` |
| `TINY_EDGE_STATE_DIR` | `agent.state_dir`. On an A/B system, a directory on a partition that both slots mount: it holds the device's key and certificate |
| `TINY_EDGE_FIRMWARE_HANDLER` | `firmware.handler`: `rauc`, `mender`, `http`, `app-dir`, `openwrt`, or the path of your own. A name also installs the package `tiny-edge-handlers`; the installer itself is yours to add |
| `PACKAGECONFIG:pn-tiny-edge` | The features to build: `firmware shell log-upload remote-access` |

For any other setting, append your own `do_install:append` or replace the file
in a `.bbappend`. Do not put a one-time password into an image that several
devices share.

The systemd unit or the init script is installed and enabled, following
`DISTRO_FEATURES`.

The recipe builds the commit in `SRCREV`, not your checkout. To build your
own changes, use `devtool modify tiny-edge`.

For a complete A/B image with firmware updates through RAUC, see:

- [Raspberry Pi](raspberry-pi.md), on RAUC's own Raspberry Pi layer
- [Luckfox Pico Plus](luckfox-pico-plus.md), a small board with raw NAND

## What was tested

BitBake of both releases parsed the recipe and fetched and unpacked its
sources. The agent then built and installed with the recipe's options, with
the host's compiler and no network. Complete images were built for the
Raspberry Pi and the Luckfox Pico Plus, on wrynose.
