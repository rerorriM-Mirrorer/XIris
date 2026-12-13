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
-- game's process id, which the renderer puts in XIRIS_GAME; the files sit in the folder it puts in XIRIS_DIR
-- (xiris\commands beside d3d8.dll; up to 1.0.14 beside d3d8.dll itself. Without them, from a renderer of 1.0.7 or
-- before: Windower's own folder and the shared look-command.txt).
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
-- A's fork: its own lines (who, sky, cast, castend) wait apart and go together, ahead of the rest, as one
-- "fork <line>|<line>|..." (the renderer looks only every 250 ms, and answers one line at a time).
local fork = {}
local function send_fork(line, replaces)
    if replaces then for i = #fork, 1, -1 do if fork[i]:match(replaces) then table.remove(fork, i) end end end
    fork[#fork + 1] = line
    while #fork > 16 do table.remove(fork, 1) end
end
local function poll()
    local t = now()
    if t < next_poll then return end
    next_poll = t + 0.05
    if waiting then
        local f = io.open(RESULT, 'r')
        if not f then
            -- 3 s and 20 looks without an answer: one long frame (a zone's load) is no silence of the renderer's
            waiting.looks = waiting.looks + 1
            if t - waiting.since > 3 and waiting.looks > 20 then say('this game is not running XIris.'); waiting = nil end
            return
        end
        local answer = f:read('*l')
        f:close()
        if answer == 'rejected' and waiting.line:match('^panel') then say('this XIris has no settings panel of its own: update XIris.') end
        waiting = nil
    end
    local line
    if #fork > 0 then line = 'fork ' .. table.concat(fork, '|'); fork = {} else line = table.remove(queue, 1) end
    if not line then return end
    os.remove(RESULT)
    local f = io.open(CMD, 'w')
    if not f then return end
    f:write(line)
    f:close()
    waiting = { line = line, since = t, looks = 0 }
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
local who, next_who_line, pet_id = nil, 0, nil
local function follow_who()
    local t = now()
    if t < next_who_line then return end
    next_who_line = t + 0.1
    local me, target = windower.ffxi.get_mob_by_target('me'), windower.ffxi.get_mob_by_target('t')
    if not me then return end
    -- (A's fork: your pet's going, for the named lights' fade: "gone <id>" when it leaves or changes)
    local pet = windower.ffxi.get_mob_by_target('pet')
    local pet_now = pet and pet.hpp > 0 and pet.id or nil
    if pet_id and pet_id ~= pet_now then send_fork('gone ' .. pet_id) end
    pet_id = pet_now
    -- (facings: Windower's mob.facing in milliradians, rounded to about 3 degrees so a still character sends nothing)
    local function facing(mob) return mob and mob.facing and math.floor(mob.facing * 1000 / 50 + 0.5) * 50 or 0 end
    local line = ('who %d %d %d %d %d %d'):format(me.id, me.index, target and target.id or 0, target and target.index or 0,
        facing(me), facing(target))
    if line == who then return end
    who = line
    send_fork(line, '^who ')
end
-- A's fork: the moon's phase (percent) and the weekday (0 Firesday .. 7 Darksday), for Moon Phases ("sky <moon> <day>").
local sky, next_sky = nil, 0
local function follow_sky()
    local t = now()
    if t < next_sky then return end
    next_sky = t + 2
    local info = windower.ffxi.get_info()
    if not info or not info.moon then return end
    local line = ('sky %d %d'):format(info.moon, info.day or 0)
    if line == sky then return end
    sky = line
    send_fork(line, '^sky ')
end
windower.register_event('prerender', function() follow_character(); follow_who(); follow_sky(); poll() end)
-- A's fork: casting glows. Who begins casting what (the action's category 8: its param 24931 begins, 28787 is broken off;
-- the spell its first target's first action's param) and when it ends (category 4, the spell done): "cast <id> <index>
-- <type> <whose> <seconds>" and "castend <id>". Type by the spell's kind, each with its own casting circle; whose: 0 you,
-- 1 party and alliance, 2 other players, 3 monsters your party claimed or you target, 4 other monsters.
local res = require('resources')
local kinds = { WhiteMagic = 0, BlackMagic = 1, SummonerPact = 2, Ninjutsu = 3, BardSong = 4, BlueMagic = 5, Geomancy = 6, Trust = 7 }
local function whose(mob)
    local me = windower.ffxi.get_player()
    if me and mob.id == me.id then return 0 end
    local party, ours = windower.ffxi.get_party(), {}
    if me then ours[me.id] = true end
    for _, member in pairs(party or {}) do
        if type(member) == 'table' and member.mob then ours[member.mob.id] = true end
    end
    if ours[mob.id] then return 1 end
    if mob.spawn_type ~= 16 then return 2 end
    local target = windower.ffxi.get_mob_by_target('t')
    if (mob.claim_id and ours[mob.claim_id]) or (target and target.id == mob.id) then return 3 end
    return 4
end
windower.register_event('action', function(act)
    if act.category == 4 then send_fork('castend ' .. act.actor_id, '^cast%a* ' .. act.actor_id .. ' ') return end
    if act.category ~= 8 then return end
    if act.param == 28787 then send_fork('castend ' .. act.actor_id, '^cast%a* ' .. act.actor_id .. ' ') return end
    local first = act.targets and act.targets[1] and act.targets[1].actions and act.targets[1].actions[1]
    local spell = first and res.spells[first.param]
    local mob = windower.ffxi.get_mob_by_id(act.actor_id)
    if not spell or not mob then return end
    local kind = kinds[spell.type] or 1
    send_fork(('cast %d %d %d %d %.1f'):format(mob.id, mob.index, kind, whose(mob), (spell.cast_time or 3) + 1.5),
              '^cast%a* ' .. mob.id .. ' ')
end)
windower.register_event('load', function()
    send('panel import ' .. windower.addon_path .. 'data')
    send('panel mouse-file')
end)
