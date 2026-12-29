# tiny-edge Linux examples

| Directory | What it shows |
|---|---|
| [docker/](docker/) | The agent in a container, to try it against a tenant from a laptop, firmware update included |
| [firmware/handler/](firmware/handler/) | One script for every step of a firmware update, with a check before the download and a health check after it: for RAUC, Mender, OpenWrt's sysupgrade, an updater of your own over HTTP, and the application directory |
| [firmware/ab-dir/](firmware/ab-dir/) | Firmware update of an application directory with two slots, with no reboot: `tiny-edge-ab` |
| [firmware/rauc/](firmware/rauc/) | Firmware update with RAUC on an A/B root file system |
| [firmware/swupdate/](firmware/swupdate/) | Firmware update with SWUpdate and U-Boot's boot counter |
| [firmware/rugix/](firmware/rugix/) | Firmware update with Rugix Ctrl's boot groups |

## Try it in Docker

You need Docker and a Cumulocity tenant where you can register devices.
From the repository's root:

```sh
ports/linux/examples/docker/run.sh example.cumulocity.com my-device-01
```

The script builds the image (Alpine, with a static `tiny-edge`), starts the
container `tiny-edge-my-device-01`, and prints a registration URL. Open it,
and the device enrolls and connects. The key, certificate, and application
are kept in the volume `tiny-edge-my-device-01`, so the next run connects
at once.

Things to try:

```sh
# The agent's log
docker logs -f tiny-edge-my-device-01

# Send a measurement, an event, and an alarm through the local socket
docker exec tiny-edge-my-device-01 tiny-edge publish 'measurement env temperature=21.5 humidity=40'
docker exec tiny-edge-my-device-01 tiny-edge publish 'event door door opened'
docker exec tiny-edge-my-device-01 tiny-edge publish 'alarm major overheat too hot'
```

In Cumulocity, the device offers its vitals as measurements, the
`os-release` and `app` log types, a shell for the commands in
`shell.allow`, restart (the agent starts again), and firmware update.

Start over with:

```sh
docker rm -f tiny-edge-my-device-01 && docker volume rm tiny-edge-my-device-01
```

### Update the firmware

The container's firmware is an application directory, `/data/app`,
installed by [`tiny-edge-ab`](firmware/ab-dir/tiny-edge-ab). Its name is
`tiny-edge-demo`. Build an image, and add it to the tenant's firmware
repository with the same name:

```sh
ports/linux/examples/firmware/ab-dir/make-image.sh 1.0.1
# app-1.0.1.tar.gz

c8y firmware create --name tiny-edge-demo
c8y firmware versions create --firmware tiny-edge-demo --version 1.0.1 --file app-1.0.1.tar.gz
```

Or, in Device management, go to Management > Firmware repository, add the
firmware `tiny-edge-demo`, and add version `1.0.1` with the file. Then
install it on the device from its Firmware tab. The agent downloads it,
`tiny-edge-ab` unpacks it into the spare slot and switches to it, the agent
starts again, reaches Cumulocity, and commits the slot. The device reports
firmware `tiny-edge-demo` `1.0.1`.

An image whose `hooks/activate` fails is refused: the operation fails at
once and the old slot stays. A slot that is installed but never reaches
Cumulocity is rolled back with `tiny-edge-ab rollback` after 3 starts.

## Firmware update on a device

tiny-edge does not install images itself: it runs a script or commands you
configure,
and keeps the same trial, confirm, and rollback model as on a
microcontroller. [Firmware update](../README.md#firmware-update) in the
port's README describes the flow and its rules. Each directory under
`firmware/` holds a `tiny-edge.conf` with the settings for one installer;
copy the `firmware.*` and `restart.command` lines into
`/etc/tiny-edge/tiny-edge.conf`.

| Installer | Image | Reboot | Rollback |
|---|---|---|---|
| `tiny-edge-ab` | A gzip'd tar of the application, with `VERSION` | None: the agent starts again | `tiny-edge-ab rollback` after 3 unconfirmed starts |
| RAUC | A signed RAUC bundle | `/sbin/reboot` | The bootloader's boot counter |
| SWUpdate | A signed `.swu` image | `/sbin/reboot` | U-Boot's `bootcount` and `bootlimit` |
| Rugix Ctrl | A Rugix bundle | `tiny-edge-rugix-reboot`: the spare group once | Any reboot before the commit boots the default group |

In every case:

- The version must change with the image. The examples read
  `VERSION_ID` from the running image's `/etc/os-release`, or the slot's
  `VERSION` file.
- `agent.state_dir` must be on storage that both slots see, such as a data
  partition.
- The installer checks the image's signature: tiny-edge does not.
- RAUC, Mender, and SWUpdate can stream the image instead of the device
  storing it first: set `firmware.download = proxy` (for SWUpdate with
  `firmware.install_command = swupdate -d "-u $1"`).
- The firmware's name and version in Cumulocity must match what the device
  reports (`tiny-edge --check` prints both).
