# muse-ascii firmware

Firmware for [muse-ascii](https://github.com/efacanhaf/muse-ascii): the
[Muse Gadget SDK](https://github.com/facebookincubator/muse-gadget-sdk) with an avatar
renderer that draws your Muse avatar as colour ASCII art.

> Independent community project. Not affiliated with or endorsed by Meta. "Muse" is a
> trademark of its owner.

## What's in it

| Path | What |
|---|---|
| `upstream/` | the Muse Gadget SDK, pinned (git submodule) |
| `avatar/muse_pixel.c` | the ASCII renderer, through the SDK's custom-avatar hook (`components/muse/avatar/`) |
| `config/sdkconfig.fragment` | turns on avatar sync and clip export (so muse-ascii can read the avatar's clips over USB) and moves buffers to PSRAM for it |
| `patches/0001-avatar-fills-ring.patch` | optional, 5 lines in `muse_ui.c`: the avatar fills the progress ring's circle instead of the layout's default size |

The renderer reads a pack that muse-ascii writes to the `ota_1` partition (format:
muse-ascii's `docs/pack-format.md`, version 1). The firmware itself carries no avatar.
Without a pack, the avatar area stays empty.

## Getting it

Download your board's zip from the [Releases](../../releases) and flash it with esptool from
the unzipped folder:

```sh
python -m esptool --chip esp32s3 -p PORT -b 460800 --before default-reset --after hard-reset write-flash "@flash_args"
```

This writes the bootloader, partition table and app; NVS (pairing, Wi-Fi) is kept. Then set
your SDK token (from gadgets.muse.ai > Account > SDK tokens) over the USB console with
`>sdk_token=mgst_...`, pair the gadget in the Muse app, and run `muse-ascii`.

**Coming from other firmware** (a vendor demo, another project): back up the flash first
(`esptool read-flash 0 ALL backup.bin`) — Muse's partition table differs, so you may need
`erase-flash` once, which also clears pairing.

## Boards

Built for: Waveshare ESP32-S3-Touch-AMOLED-1.8 (`s3-18`, tested), 1.75C (`s3`), 2.06
(`s3-206`), 2.16 (`s3-216`), 1.43C (`143c`), LCD-1.85C (`185c`), LCD-1.46 (`146`). Only the
1.8 has been checked on hardware. Any SDK board with PSRAM, 16 MB of flash and the full UI
should work; add it to the matrix in `.github/workflows/build.yml`.

## Updating the SDK

```sh
git -C upstream fetch && git -C upstream checkout <new commit>
git commit -am "sdk: <commit>"
```

CI rebuilds every board. If the ring patch no longer applies, refresh it against the new
`muse_ui.c` or drop it (the avatar then takes the layout's default size). muse-ascii itself
needs no change unless the pack format or the console's avatar commands change.

## Building locally

With ESP-IDF v6.0.3 (the SDK's only supported version):

```sh
cp avatar/muse_pixel.c upstream/esp32/components/muse/avatar/
git -C upstream apply ../patches/*.patch
cd upstream/esp32
idf.py -B build-s3-18 -DIDF_TARGET=esp32s3 -DSDKCONFIG=build-s3-18/sdkconfig \
  -DSDKCONFIG_DEFAULTS="sdkconfig.defaults;devices/sdkconfig.muse;devices/sdkconfig.muse-waveshare-s3-18;../../config/sdkconfig.fragment" build
```

## License

Apache-2.0, as the SDK.
