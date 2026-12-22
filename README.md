yi_open_allwinner is a custom firmware (completely open source) for the Allwinner-based Yi Camera platform (V831 SoC, sun8iw19p1), derived from [yi-hack-Allwinner-v2](https://github.com/roleoroleo/yi-hack-Allwinner-v2).

This version replaces the Yi applications. The stock programs are no longer started: video, audio, detection, recording and the speaker are handled by new open source programs, and all the settings are in a single file, `yi-hack/etc/system.json`. There is no Yi cloud and the Yi app can't be used: the camera is managed through the web interface, RTSP, ONVIF and MQTT.

It's compatible with both Allwinner and Allwinner-v2: same cpu but different flash layout.

And check this project https://github.com/roleoroleo/yi_cam_kernel to build a compatible kernel from sources. It's not necessary to run this firmware, it uses the stock kernel and the stock modules, but in the future...

## Table of Contents
- [Table of Contents](#table-of-contents)
- [Installation](#installation)
- [Contributing](#contributing-and-bug-reports)
- [Features](#features)
- [Architecture](#architecture)
- [Performance](#performance)
- [Supported cameras](#supported-cameras)
- [Is my cam supported?](#is-my-cam-supported)
- [Home Assistant integration](#home-assistant-integration)
- [Frigate integration](#frigate-integration)
- [Build your own firmware](#build-your-own-firmware)
- [Unbricking](#unbricking)
- [License](#license)
- [Disclaimer](#disclaimer)
- [Donation](#donation)


## Installation

### Backup
It's not easy to brick the cam but it can happen.
So please, make your backup copy: https://github.com/roleoroleo/yi-hack-Allwinner/wiki/Dump-your-backup-firmware-(SD-card) or https://github.com/roleoroleo/yi-hack-Allwinner-v2/wiki/Dump-your-backup-firmware-(SD-card)

Anyway, the hack procedure will create a backup for you.

### Install Procedure
The Yi app is not used: the camera doesn't need to be paired. The Wi-Fi credentials are read from the flash, where the Yi app wrote them; if the camera was never paired, set them with step 4.

1. Format an SD Card as FAT32. It's recommended to format the card in the camera using the camera's native format function. If the card is already formatted, remove all the files.
2. Download the latest release from the [Releases page](https://github.com/roleoroleo/yi-open-allwinner/releases).
3. Extract the contents of the archive to the root of your SD card. Your card should appear with this structure:
```
|-- Factory/
|-- yi-hack/
|-- lower_half_init.sh
```
4. (Optional) If you want to set wifi credentials, rename the file Factory/configure_wifi.cfg.ori to Factory/configure_wifi.cfg and edit the file with your SSID and password.
5. Insert the SD Card and reboot the camera.
6. Wait a minute for the camera to update.
7. Check the hack opening the web interface http://IP-CAM (where IP-CAM is the IP address of the cam assigned by your router).
8. Don't remove the microSD card (yes this hack requires a dedicated microSD card): all the programs and the settings are on it.

If you are migrating from yi-hack-Allwinner-v2, please delete the yi-hack folder and the lower_half_init.sh file before copying the contents of the release.

### Online Update Procedure
1. Go to the "Maintenance" web page
2. Check if a new release is available (latest release of https://github.com/roleoroleo/yi-open-allwinner)
3. Click "Upgrade Firmware"
4. Wait for cam reboot

Your settings are kept: at the first start the settings that are missing in your `system.json` are added with their default values.


### Manual Update Procedure
Check the wiki: https://github.com/roleoroleo/yi-hack-Allwinner-v2/wiki/Manual-firmware-upgrade


### Optional Utilities
Several [optional utilities](https://github.com/roleoroleo/yi-hack-utils) are avaiable. `nanotts` is used by the text-to-speech service (`speak.sh`).


## Contributing and Bug Reports
See [CONTRIBUTING](CONTRIBUTING.md)

---

## Features

- Video
  - H.264 or H.265, two streams (high and low resolution), bitrate and frame rate.
  - ISP tuning of each model, day/night (auto, day, night) with IR-cut and IR LED power.
  - OSD: date/time and a text or image watermark, each in a corner of your choice.
  - Rotate 180°.
- Audio
  - Microphone with AAC, G.711 A-law or u-law, gain and noise suppression.
  - Speaker: play files, text to speech and the RTSP/ONVIF backchannel.
- Detection
  - Motion detection with sensitivity, start and stop events.
  - Abnormal sound and baby crying detection with a dB threshold, start and stop events.
  - Motion tracking on the PTZ models.
- AI detection
  - Person, animal and vehicle detection on the NPU of the V831: a YOLOX network trained on COCO (320x192 input), 5 analyses per second on the low res stream, about 10% of the CPU.
  - Each class can be enabled separately, with start and stop events: the start after 2 analyses in a row with the object, the stop after some seconds without it (10 s by default).
  - Parked vehicles are ignored: a vehicle that stays in the same place for 30 seconds no longer counts, so only the vehicles that arrive or move start an event.
  - The AI events start recordings like motion, and the JPEG of the event shows a box around what was detected (person red, animal green, vehicle cyan, motion yellow).
- Recording on the SD card
  - MP4 with a JPEG for each file, on events (with seconds before and after the event) or continuous.
  - The oldest recordings are deleted when the free space goes below a limit.
  - Management of the events and videos through a web page.
  - FTP push: export mp4 video to an FTP server.
  - Timelapse.
- Streaming
  - RTSP server (live555, or go2rtc as an alternative) with audio and backchannel.
    - rtsp://IP-CAM/ch0_0.h264             (high res)
    - rtsp://IP-CAM/ch0_1.h264             (low res)
    - rtsp://IP-CAM/ch0_2.h264             (only audio)
  - ONVIF server (with support for stream, snapshot, ptz, presets, events, backchannel and WS-Discovery) - standardized interfaces for IP cameras.
  - Snapshot service - allows to get a jpg with a web request.
    - http://IP-CAM/cgi-bin/snapshot.sh?res=low&watermark=yes        (select resolution: low or high, and watermark: yes or no)
    - http://IP-CAM/cgi-bin/snapshot.sh                              (default high without watermark)
- MQTT
  - Events: motion, abnormal sound, baby crying, person, animal and vehicle, each with its start and stop message, and the image of the event.
  - Configuration through MQTT and Home Assistant discovery.
  - TLS support.
- PTZ (if the cam supports it): web page, presets and cruise.
- Status LED, camera on/off and schedules.
- Web server - web configuration interface.
- SSH server - dropbear.
- Telnet server - busybox.
- FTP server.
- Authentication for HTTP, RTSP and ONVIF server.
- Swap File on SD.
- Load/save/reset configuration.

Face detection is not available.


## Architecture

The boot script on the SD card (`lower_half_init.sh`) no longer starts the Yi applications. `yi-hack/script/system.sh` starts:

| Program | Task |
| --- | --- |
| `dispatcher` | message router, PTZ, LEDs, schedules |
| `avd` | audio video daemon: video, microphone, ISP, day/night, OSD, motion, sound and AI detection, snapshots |
| `talkd` | speaker (socket `/tmp/talkd.sock`) |
| `record` | recordings on the SD card |

and then the services: web server, RTSP, ONVIF, MQTT, FTP, SSH, ...

The settings are in `yi-hack/etc/system.json`. The web interface, MQTT and the scripts change it through `yi-hack/script/avd_conf.sh`, which checks the values and tells the programs to reload it.

The sources are in `src/`: `avd_main`, `avd_libmpp` (Allwinner MPP libraries, built from the Lindenis SDK with patches), `dispatcher`, `talkd`, `record`; the web interface and the scripts in `src/www` and `src/static`. The default `system.json` and the ISP tunings of each model are in `sysroot/<model>/yi-hack/etc`.


## Performance

The cameras have little RAM (about 60 MB) and no swap by default.
If you enable all the services you may have some problems.
If the camera reboots or becomes unstable, disable the services you don't use and enable the swap file (this will wear the sd).


## Supported cameras

The firmware is built for the following cameras.
But it has been tested only on the y20ga, y21ga, y291ga, y211ga, y623, h51ga and h52ga: on the other models the sensor, ISP, PTZ, LEDs and Wi-Fi may not work properly.

| Camera (v1) | SN prefix | Firmware | File prefix | Remarks |
| --- | --- | --- | --- | --- |
| Yi 1080p Home | 9FUS - BFUS - SFUS - BFCN | 8.2.0* | y20ga | tested |
| Yi 1080p Home | 9FUS - BFUS - SFUS - BFCN | 12.2.0* | y20ga | tested |
| Yi 1080p Home | 9FUS - IFCN | 8.3.0* | y25ga | - |
| Yi Dome X | BFUS | 8.1.0* | y30qa | - |
| Kami Baby | LFUS | 1.3.0* | y501gc | not supported |

| Camera (v2) | SN prefix | Firmware | File prefix | Remarks |
| --- | --- | --- | --- | --- |
| Yi 1080p Home | BFUS - IFUS - RFUS | 9.0.19* | y21ga | tested |
| Yi 1080p Home | BFUS - IFUS - RFUS | 12.1.19* | y21ga | tested |
| Yi 1080p Home | IFUS - QFUS - RFUS | 9.0.36* | y211ga | tested |
| Yi 1080p Home | IFUS - QFUS - RFUS | 12.0.37* | y211ga | tested |
| Yi 1080p Home | IFUS - QFUS - RFUS | 12.1.37* | y211ga | tested |
| Yi 1080p Home | * | 9.0.53* | y211ba | - |
| Yi 1080p Home | QFUS - RFUS | 9.0.35* | y291ga | tested |
| Yi 1080p Home | QFUS - RFUS | 12.0.35* | y291ga | tested |
| Yi 1080p Home | * | 9.0.58* | y213ga | - |
| Yi Outdoor 1080p | IFUS - RFUS | 9.0.26* | h30ga | - |
| Yi Outdoor 1080p | IFUS - RFUS | 11.1.26* | h30ga | - |
| Yi 1080p Dome | *FUS | 9.0.05* | r30gb | - |
| Yi 1080p Dome | *FUS | 12.1.05* | r30gb | - |
| Yi Dome Guard | YRS | 9.0.05* | r30gb | - |
| Yi Dome Camera U (Full HD) | BFUS - SFUS | 9.0.22* | h52ga | tested |
| Yi Dome Camera U (2K) | BFUS - SFUS | 9.0.21* | h51ga | tested |
| Yi Dome U Pro 2K | LFUS | 9.0.27* | h60ga | - |
| Yi Outdoor 1080p | QFUS | 9.0.45* | r40ga | - |
| Yi Home Y4 | IFCN | 9.0.09* | y29ga | - |
| Yi Dome Guard | QFUS | 9.0.46* | r35gb | - |
| Yi Dome Guard | QFUS | 12.1.47* | r35gb | - |
| Yi Dome Guard | YRS | 9.0.46* | r35gb | - |
| Yi Dome Guard | YRS | 12.1.47* | r35gb or r37gb | - |
| Yi Dome Guard | RFUS | 12.1.47* | r35gb or r37gb | - |
| Yi Pro 2K Home | RFUS - YFUS - ZFUS | 12.0.51* | y623 | tested |
| Kami mini home | IFUS | 9.0.20* | y28ga | - |
| Yi Outdoor | - | 9.0.08* | q705br | - |
| MIBAO G1 1296p dome | - | 9.0.04* | qg311r | - |
| - | - | 9.0.07* | q321br_lsx | - |
| BLITZWOLF BW-YIC1 | - | 9.0.41* | b091qp | no ISP tuning |
| ESCAM PT202 | - | 9.0.41* | b091qp | no ISP tuning |
| YS-QC-02 | - | 9.0.41* | b091qp | no ISP tuning |
| Flood Light Camera Outdoor L850Y-US | - | 9.0.41* | b091qp | no ISP tuning |
| Tovendor Mini Smart Home Camera | - | 9.0.41* | b091qp | no ISP tuning |


USE AT YOUR OWN RISK.

**Do not try to use a fw on an unlisted model**

**Do not try to force the fw loading renaming the files**


## Is my cam supported?

If you want to know if your cam is supported, please check the serial number (first 4 letters) and the firmware version.
If both numbers appear in the same row in the table above, your cam is supported.
If not, check the other projects related to Yi cams:
- https://github.com/TheCrypt0/yi-hack-v4 and previous
- https://github.com/alienatedsec/yi-hack-v5
- https://github.com/roleoroleo/yi-hack-MStar
- https://github.com/roleoroleo/yi-hack-Allwinner
- https://github.com/roleoroleo/yi-hack-Allwinner-v2


## Home Assistant integration

The simplest way is MQTT: enable MQTT and the Home Assistant discovery in the web interface (MQTT page). The camera publishes its entities, among them the binary sensors Motion Detection, Sound Detection and Baby Crying, which turn off with the stop messages.

The web services can be used in Home Assistant too. For example, text to speech (requires the nanotts optional utility): set up a rest_command in your configuration.yaml
```
rest_command:
  camera_announce:
    url: http://[camera address]/cgi-bin/speak.sh?lang={{language}}&voldb={{volume}}
    method: POST
    payload: "{{message}}"
```
and use it in the action of an automation:
```
service: rest_command.camera_announce
data:
  language: en-US
  message: "All your base are belong to us."
  volume: '-8'
```

For the live view, see also https://github.com/AlexxIT/WebRTC.

## Frigate integration

Frigate can consume the RTSP streams directly. Enable the RTSP server in the camera web interface and use one of these stream URLs:

- `rtsp://IP-CAM/ch0_0.h264` - high resolution
- `rtsp://IP-CAM/ch0_1.h264` - low resolution
- `rtsp://IP-CAM/ch0_2.h264` - audio only

The camera serves only the streams selected in Camera > Streaming > RTSP stream. The default is High, so for the examples below, which use `ch0_1.h264` for detection, set it to Low or Both; otherwise `ch0_1.h264` returns 404.

The stream names end with `.h264` also when the video codec is H.265 (Camera > Video codec).

For a minimal setup, use the low resolution stream for detection to reduce load on the camera:

```yaml
cameras:
  yi_camera:
    ffmpeg:
      inputs:
        - path: rtsp://IP-CAM/ch0_1.h264
          roles:
            - detect
```

If you need a higher quality stream for recording, add the high resolution stream as a separate input:

```yaml
cameras:
  yi_camera:
    ffmpeg:
      inputs:
        - path: rtsp://IP-CAM/ch0_1.h264
          roles:
            - detect
        - path: rtsp://IP-CAM/ch0_0.h264
          roles:
            - record
```

If authentication is enabled in the camera web interface, include the configured username and password in the RTSP URL:

```yaml
path: rtsp://user:password@IP-CAM/ch0_1.h264
```

### PTZ through ONVIF

For models with PTZ support, enable the ONVIF server in the camera web interface and add an `onvif` section to the Frigate camera configuration. The ONVIF port is the camera HTTP port, usually `80` unless you changed it.

```yaml
cameras:
  yi_ptz_camera:
    ffmpeg:
      inputs:
        - path: rtsp://IP-CAM/ch0_1.h264
          roles:
            - detect
    onvif:
      host: IP-CAM
      port: 80
      user: ""
      password: ""
```

If ONVIF authentication is enabled, replace the empty strings with the camera credentials. If ONVIF authentication is disabled, keep `user: ""` and `password: ""`; some Frigate versions expect these keys even when the camera allows anonymous ONVIF access.

Frigate shows PTZ controls only when its ONVIF connection succeeds and the camera model exposes PTZ commands. Not all supported cameras have PTZ hardware.

### Notes

- These cameras have limited CPU and RAM. Avoid enabling more camera-side services than needed.
- If the camera becomes unstable, enable the swap file and prefer a single low resolution stream for detection.
- Snapshots and multiple simultaneous streams may increase memory pressure.

## Build your own firmware

If you want to build your own firmware, clone this git and compile using a linux machine. Quick explanation:

1. Download and install the SDK (toolchain in `/opt/yi/toolchain-sunxi-musl`) as described [here](https://github.com/roleoroleo/yi-hack-Allwinner-v2/wiki/Build-your-own-firmware)
2. Clone this git: `git clone https://github.com/roleoroleo/yi-open-allwinner`
3. Init modules: `git submodule update --init`
4. Compile: `./scripts/compile.sh`
5. Pack the firmware: `./scripts/pack_fw.all.sh`

The first build of `avd_libmpp` downloads the Lindenis V833 SDK from GitHub (sparse checkout, a few hundred MB) and applies the patches in `src/avd_libmpp/patch`. `avd_main` and `talkd` need `avd_libmpp` already built.

`./scripts/compile.sh <name>` builds only the modules whose path contains `<name>`. `compile.sh` deletes `build/`: to get a complete firmware after building a single module, run the full build.

Instead of installing the SDK on your host machine, there's also the option to use a [`devcontainer`](https://code.visualstudio.com/docs/remote/containers) from within [Visual Studio Code](https://code.visualstudio.com/). Please ensure you have the [`Remote - Containers`](https://marketplace.visualstudio.com/items?itemName=ms-vscode-remote.remote-containers) extension installed for this to work.


## Unbricking

If your camera doesn't start, no panic. This hack is not a permanent change, remove your SD card and the cam will come back to the original state.
If the camera still won't start, try the "Unbrick the cam" procedure https://github.com/roleoroleo/yi-hack-Allwinner-v2/wiki/Unbrick-the-cam.

----

## License
[MIT](https://choosealicense.com/licenses/mit/)

## DISCLAIMER
**NOBODY BUT YOU IS RESPONSIBLE FOR ANY USE OR DAMAGE THIS SOFTWARE MAY CAUSE. THIS IS INTENDED FOR EDUCATIONAL PURPOSES ONLY. USE AT YOUR OWN RISK.**

## Donation
If you like this project, you can buy roleo a beer :)

Click [here](https://www.paypal.com/cgi-bin/webscr?cmd=_donations&business=JBYXDMR24FW7U&currency_code=EUR&source=url) or use the below QR code to donate via PayPal
<p align="center">
  <img src="https://github.com/roleoroleo/yi-hack-Allwinner-v2/assets/39277388/37ff6496-0903-4633-b203-9569b28e0f1c"/>
</p>
