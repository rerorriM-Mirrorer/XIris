_addon.name = 'XIris'
_addon.author = 'KraturLabs'
_addon.version = '1.0'
_addon.commands = { 'xiris' }
-- The settings panel is XIris's own: the renderer draws it, the same under Windower and Ashita (src/native/panel). This
-- add-on only passes //xiris on and says which character is logged in, so each keeps their own settings (beside
-- d3d8.dll, xiris\settings\characters\<name>.txt). //xiris opens and closes the panel; //xiris <tab> opens it on a tab
-- ("sun", "pt", "vr"...); //xiris fps shows the FPS counter; //xiris off and on switch XIris's graphics (cel, pt and
-- preset too: docs/SETTINGS.md). The settings this add-on's own panel saved before (its data
-- folder) come over once. Windower's Lua cannot call into d3d8.dll, so the lines go through the renderer's command file
-- (src/native/command_file.hpp): one line in look-command-<game>.txt, "ok" or "rejected" in its .result. <game> is the
-- game's process id, which the renderer puts in XIRIS_GAME; the files sit beside d3d8.dll, whose folder it puts in
-- XIRIS_DIR (without them, from a renderer of 1.0.7 or before: Windower's own folder and the shared look-command.txt).
local GAME = (os.getenv('XIRIS_GAME') or ''):match('^%d+$')
local CMD = (os.getenv('XIRIS_DIR') or windower.windower_path) .. (GAME and 'look-command-' .. GAME .. '.txt' or 'look-command.txt')
local RESULT = CMD .. '.result'
local queue, waiting, next_poll, next_who, character, told = {}, nil, 0, 0, nil, false
local function now() return os.clock() end

-- Said once in the chat when the panel cannot be reached: no XIris in this game, or one from before the panel was its own.
local function say(text)
    if told then return end
    told = true
    windower.add_to_chat(207, 'XIris: ' .. text)
end
-- One line at a time: the next is written once the renderer has answered the one before (it looks every 250 ms).
local function send(line) queue[#queue + 1] = line end
local function poll()
    local t = now()
    if t < next_poll then return end
    next_poll = t + 0.05
    if waiting then
        local f = io.open(RESULT, 'r')
        if not f then
            if t - waiting.since > 3 then say('this game is not running XIris.'); waiting = nil end
            return
        end
        local answer = f:read('*l')
        f:close()
        if answer == 'rejected' and waiting.line:match('^panel') then say('this XIris has no settings panel of its own: update XIris.') end
        waiting = nil
    end
    local line = table.remove(queue, 1)
    if not line then return end
    os.remove(RESULT)
    local f = io.open(CMD, 'w')
    if not f then return end
    f:write(line)
    f:close()
    waiting = { line = line, since = t }
end
-- The character logged in, looked for twice a second.
local function follow_character()
    local t = now()
    if t < next_who then return end
    next_who = t + 0.5
    local player = windower.ffxi.get_player()
    local name = player and player.name
    if not name or name == '' or name == character then return end
    character = name
    send('panel character ' .. name)
end

-- Clicks and the wheel on the panel are kept from the game here: under Windower they reach the game ahead of the
-- renderer's own filters. The renderer says whether the panel has the mouse in a file beside the game's command file
-- ("1" or "0"), once asked ('panel mouse-file'). A release is kept from the game when its press was.
local MOUSE = GAME and CMD .. '.mouse'
local BUTTON = { [1] = 1, [2] = 1, [3] = 1, [4] = 2, [5] = 2, [6] = 2, [7] = 3, [8] = 3, [9] = 3 }   -- (Windower's types: the window messages from WM_MOUSEMOVE on)
local PRESS = { [1] = true, [3] = true, [4] = true, [6] = true, [7] = true, [9] = true }
local kept = {}
local function panel_has_mouse()
    local f = MOUSE and io.open(MOUSE, 'r')
    if not f then return false end
    local taken = f:read(1) == '1'
    f:close()
    return taken
end
windower.register_event('mouse', function(type)
    if type == 10 then return panel_has_mouse() end
    local button = BUTTON[type]
    if not button then return end
    if PRESS[type] then kept[button] = panel_has_mouse(); return kept[button] end
    if kept[button] then kept[button] = false; return true end
end)

windower.register_event('addon command', function(...)
    send(('panel ' .. table.concat({ ... }, ' ')):lower():gsub('%s+$', ''))
end)
-- A's fork: who you are and what you target, for the personal and target lights ("who <your id> <your index> <target id>
-- <target index>", 0 for none). Looked at ten times a second; sent when it changes, and only the newest waits its turn.
local who, next_who_line = nil, 0
local function follow_who()
    local t = now()
    if t < next_who_line then return end
    next_who_line = t + 0.1
    local me, target = windower.ffxi.get_mob_by_target('me'), windower.ffxi.get_mob_by_target('t')
    if not me then return end
    local line = ('who %d %d %d %d'):format(me.id, me.index, target and target.id or 0, target and target.index or 0)
    if line == who then return end
    who = line
    for i = #queue, 1, -1 do if queue[i]:match('^who ') then table.remove(queue, i) end end
    send(line)
end
windower.register_event('prerender', function() follow_character(); follow_who(); poll() end)
windower.register_event('load', function()
    send('panel import ' .. windower.addon_path .. 'data')
    send('panel mouse-file')
end)
