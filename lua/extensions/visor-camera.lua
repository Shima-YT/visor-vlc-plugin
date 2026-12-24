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

-- Windows uses a backslash as its path separator.
local is_windows = package.config:sub(1, 1) == "\\"

local function playback_options()
    local options = {
        ":avcodec-hw=none",
        ":no-avcodec-hurry-up",
        ":no-drop-late-frames",
        ":network-caching=100"
    }
    if is_windows then
        table.insert(options, ":avcodec-threads=1")
    else
        -- On macOS VLC prefers VideoToolbox, which stalls on this stream
        -- ("buffer deadlock prevented").
        table.insert(options, ":codec=avcodec")
        -- One thread is close to its limit with H.265 at 120 fps.
        table.insert(options, ":avcodec-threads=4")
    end
    return options
end

function trigger()
    vlc.playlist.add({{
        path = "visor://",
        name = "Visor Camera",
        options = playback_options()
    }})
end
