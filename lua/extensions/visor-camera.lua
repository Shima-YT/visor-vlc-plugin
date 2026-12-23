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
        -- On macOS VLC prefers VideoToolbox, which shows no picture when it
        -- joins a stream that refreshes gradually instead of sending keyframes.
        table.insert(options, ":codec=avcodec")
        -- One thread is too slow for heavy H.265 at 120 fps. Each extra thread
        -- holds back one more picture, so use no more than needed.
        table.insert(options, ":avcodec-threads=2")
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
