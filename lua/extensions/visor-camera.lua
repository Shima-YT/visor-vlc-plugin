-- SPDX-License-Identifier: GPL-3.0-only
-- VLC View-menu shortcut for the native Visor access-demux plugin.

function descriptor()
    return {
        title = "Open Visor Camera",
        shortdesc = "Open Visor Camera",
        description = "Play the live camera feed from DJI goggles over USB.",
        capabilities = { "trigger" }
    }
end

function trigger()
    vlc.playlist.add({{
        path = "visor://",
        name = "Visor Camera",
        options = {
            ":avcodec-hw=none",
            ":avcodec-threads=1",
            ":no-avcodec-hurry-up",
            ":no-drop-late-frames",
            ":network-caching=100"
        }
    }})
end
