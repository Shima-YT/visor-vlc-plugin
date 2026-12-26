# Visor Camera for VLC

This plugin lets VLC play the live video feed from DJI Goggles using Visor's
Native Video Output. It connects over the goggles' USB network connection and
passes the H.264 or H.265 video stream to VLC for playback.

The packaged plugin is for **VLC 3.0.24 on Windows 64-bit**. It may not work
with other VLC versions. On a Mac with Apple Silicon, the plugin can be
[built from source](#macos). The plugin does not turn on video output in Visor; you
need to enable that on the goggles first. Only one viewer can use the feed at a
time.

## Install

1. Install VLC 3.0.24 for Windows 64-bit, then close VLC.
2. Download `Visor-VLC-3.0.24-win64.zip` from the repository's `dist` folder and
   extract it.
3. Copy the ZIP's `plugins` and `lua` folders into the folder containing
   `vlc.exe` (usually `C:\Program Files\VideoLAN\VLC`). Merge them with the
   existing folders.
4. Connect the goggles over USB, enable **Native Video Output** in Visor, and
   close FFplay or any other viewer using the feed.
5. Open VLC. In the menu bar, select **View → Open Visor Camera**.

The plugin connects to `192.168.60.2:9100` by default. To use another address,
select **Media → Open Network Stream** and enter `visor://IP:PORT`.

If **Open Visor Camera** does not appear under **View**, check that both plugin
files were copied into VLC's folders and that you are running VLC 3.0.24
64-bit. A fresh Windows installation may also need the x64 Microsoft Visual
C++ Redistributable.

## macOS

macOS support is new and has no prebuilt package yet. See the
[build instructions](docs/BUILD.md#macos) and the
[installation steps](docs/INSTALL-VISOR-macOS.txt). macOS has no built-in driver
for the goggles' USB network, so you also need the USB bridge from
[Visor-OBS](https://github.com/Visor-Mods/Visor-OBS/blob/main/INSTALL-macOS.md).

## Uninstall

Close VLC and remove these two files from the VLC folder:

```text
plugins/access/libaccess_visor_plugin.dll
lua/extensions/visor-camera.lua
```

## Build from source

See [the build instructions](docs/BUILD.md). The project is licensed under
[GPL-3.0-only](LICENSE); dependency details are in
[Third-party notices](THIRD_PARTY_NOTICES.md).
