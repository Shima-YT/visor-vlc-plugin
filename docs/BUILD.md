# Build Visor Camera for Windows x64

The v1.0.0 package was built with CMake 4.4.5 and Visual Studio 2026
with Desktop development with C++ and the Windows SDK installed.

1. Extract the [VLC 3.0.24 Windows x64 archive](https://download.videolan.org/pub/videolan/vlc/3.0.24/win64/vlc-3.0.24-win64.7z).
   Set $sdk below to its sdk directory containing include/vlc/plugins/vlc_plugin.h.
2. Extract [VLC 3.0.24 source](https://download.videolan.org/pub/videolan/vlc/3.0.24/vlc-3.0.24.tar.xz)
   separately. Copy include/vlc_fixups.h into the SDK's include/vlc/plugins
   directory beside vlc_plugin.h. The Windows SDK archive omits this header.
3. Run these commands in PowerShell from the plugin source directory.
   Select libvlccore.lib explicitly because vlccore.lib can be an empty stub.

```powershell
$sdk = 'C:/vlc-3.0.24/sdk'
cmake -S . -B build -G "Visual Studio 18 2026" -A x64 `
  "-DVLC_SDK_DIR=$sdk" "-DVLCCORE_LIBRARY=$sdk/lib/libvlccore.lib"
cmake --build build --config Release --target access_visor_plugin
cmake --install build --config Release --prefix package
```

Copy the plugins and lua folders from package into VLC as described in
[Install](../README.md#install). The DLL is also available in build/Release.

## macOS

You need the Xcode command line tools, CMake 3.16 or newer, VLC in
`/Applications`, and the extracted
[VLC source](https://download.videolan.org/pub/videolan/vlc/) of the same
version. VLC itself does not have to be compiled.

```sh
cmake -S . -B build -DVLC_SDK_DIR=/path/to/vlc-3.0.24
cmake --build build
```

The result is `build/libaccess_visor_plugin.dylib`, with an ad-hoc signature.
See [INSTALL-VISOR-macOS.txt](INSTALL-VISOR-macOS.txt) to install it.
