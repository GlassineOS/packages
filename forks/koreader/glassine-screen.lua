-- SPDX-License-Identifier: AGPL-3.0-only
-- What the screen is, and what KOReader does about it (GlassineOS). Installed as
-- ffi/glassine_screen. E-ink and colour are two facts of their own.
--
-- Each setting: the environment, then /etc/glassine/koreader.conf (KEY=VALUE lines, read and
-- never run), then what follows from the screen. 1 is on, 0 is off, anything else is ignored.
--
--   KOREADER_EINK    the screen is e-ink            auto: /etc/glassine/epd.conf exists
--   KOREADER_COLOR   it shows colour                auto: yes, but on e-ink panel_color=yes there
--   KOREADER_OPENGL  draw with OpenGL, not through  auto: not on e-ink, elsewhere if there is a
--                    shared memory                  graphics chip
--   KOREADER_GREY8   draw in 1 byte a pixel         auto: on e-ink without colour; never with colour
--                                                   or OpenGL
--
-- EMULATE_BW_SCREEN set by hand, KOReader's own, turns colour off too.

local CONF = "/etc/glassine/koreader.conf"
local EPD_CONF = os.getenv("GLASSINE_EPD_CONF") or "/etc/glassine/epd.conf"

-- KEY=VALUE lines, as the panel daemon reads them: "#" starts a comment, the last line wins.
-- nil if the file can't be opened.
local function read(path)
    local file = io.open(path, "r")
    if not file then return end
    local values = {}
    for line in file:lines() do
        local key, value = line:match("^%s*([%w_]+)%s*=([^#]*)")
        if key then values[key] = value:match("^%s*(.-)%s*$") end
    end
    file:close()
    return values
end

local conf = read(CONF) or {}
local epd = read(EPD_CONF)

local function says(key)
    for _, value in ipairs{ os.getenv(key) or "", conf[key] or "" } do
        if value == "1" then return true end
        if value == "0" then return false end
    end
end

local function pick(key, auto)
    local value = says(key)
    if value == nil then return auto end
    return value
end

local function hasRenderNode()
    for n = 128, 135 do
        local node = io.open("/dev/dri/renderD" .. n)
        if node then
            node:close()
            return true
        end
    end
    return false
end

local M = {}
M.eink = pick("KOREADER_EINK", epd ~= nil)
M.color = pick("KOREADER_COLOR", not M.eink or (epd ~= nil and epd.panel_color == "yes"))
if (os.getenv("EMULATE_BW_SCREEN") or "") ~= "" then M.color = false end
M.opengl = pick("KOREADER_OPENGL", not M.eink and hasRenderNode())
M.grey8 = not M.color and not M.opengl and pick("KOREADER_GREY8", M.eink)

return M
