-- Offline test of addons/windower/xiris/xiris.lua (no game, no Windower): luajit tests\xiris-windower-addon-test.lua
-- A stand-in Windower (its events, paths, chat, player and clock) and a stand-in renderer behind the command file. Checks
-- where the add-on looks for the command file (the folder and the game the renderer puts in the environment: XIRIS_DIR and
-- XIRIS_GAME; without them Windower's own folder, as before 1.0.8), what it sends at load and at login, one line at a
-- time, what it says in the chat when it gets no answer, and the mouse kept from the game over the panel.
local root = (arg and arg[0] or ''):match('^(.*)[\\/]tests[\\/]') or '.'
local checks = 0
local function check(ok, what) checks = checks + 1; if not ok then error('FAIL: ' .. what, 2) end end
local tmp = (os.getenv('TEMP') or '.') .. '\\xiris-windower-test-' .. os.time()
os.execute('rmdir /s /q "' .. tmp .. '" >nul 2>nul')
for _, d in ipairs({ '\\windower', '\\renderer' }) do os.execute('mkdir "' .. tmp .. d .. '" >nul 2>nul') end
local WINDOWER = tmp .. '\\windower\\'   -- (Windower's own paths end in a backslash)
local RENDERER = tmp .. '\\renderer\\'   -- the renderer's folder for command files (xiris\commands beside d3d8.dll): XIRIS_DIR
local IMPORT = 'panel import ' .. WINDOWER .. 'addons\\xiris\\data'
local function read(path) local f = io.open(path, 'r'); if not f then return nil end local s = f:read('*a'); f:close(); return s end
local function write(path, s) local f = assert(io.open(path, 'w')); f:write(s); f:close() end

-- The add-on loaded afresh in a stand-in Windower. `env`: the environment as the renderer left it; `player`: who is logged in.
local function load_addon(env, player)
    local w = { events = {}, chat = {}, clock = 0, player = player }
    local windower = { windower_path = WINDOWER, addon_path = WINDOWER .. 'addons\\xiris\\',
        register_event = function(name, fn) w.events[name] = fn end,
        add_to_chat = function(_, text) w.chat[#w.chat + 1] = text end,
        ffxi = { get_player = function() return w.player and { name = w.player } end } }
    local os_ = setmetatable({ getenv = function(k) return env[k] end, clock = function() return w.clock end }, { __index = os })
    local chunk = assert(loadfile(root .. '/addons/windower/xiris/xiris.lua'))
    setfenv(chunk, setmetatable({ windower = windower, os = os_, _addon = {} }, { __index = _G }))
    chunk()
    w.events.load()
    return w
end
-- One frame of the game (60 ms), then the renderer's look at `file`: the line there taken, and answered unless `answer` is false.
local function frame(w, file, answer)
    w.clock = w.clock + 0.06
    w.events.prerender()
    local line = read(file)
    if line then os.remove(file) end
    if line and answer ~= false then write(file .. '.result', (answer or 'ok') .. '\n') end
    return line
end
-- The next line the add-on writes, within a second.
local function line(w, file, answer)
    for _ = 1, 17 do local l = frame(w, file, answer); if l then return l end end
end

-- With XIris 1.0.8 or later in the game: its own command file in the renderer's folder, never Windower's folder (issue 22).
local OWN = RENDERER .. 'look-command-4242.txt'
local w = load_addon({ XIRIS_DIR = RENDERER, XIRIS_GAME = '4242' }, 'Zulu')
check(frame(w, OWN) == IMPORT, 'the old settings are brought over first')
check(not read(WINDOWER .. 'look-command.txt') and not read(RENDERER .. 'look-command.txt'), 'nothing is written anywhere else')
-- One line at a time: the next only once the renderer has answered the one before.
check(frame(w, OWN, false) == 'panel mouse-file', 'then the mouse file is asked for')
check(frame(w, OWN) == nil and frame(w, OWN) == nil, 'nothing more is written before the answer')
write(OWN .. '.result', 'ok\n')
check(frame(w, OWN) == 'panel character Zulu', 'then the character logged in is said')
check(line(w, OWN) == nil, 'the same character is said once')
w.player = 'Yuki'
check(line(w, OWN) == 'panel character Yuki', 'another character is said within a second')
-- //xiris and //xiris <tab>: passed on in small letters.
w.events['addon command']('PT')
check(line(w, OWN) == 'panel pt', '//xiris PT')
w.events['addon command']()
check(line(w, OWN, 'rejected') == 'panel' and #w.chat == 0, '//xiris')
-- A renderer from before the panel was its own refuses "panel": said in the chat, once.
w.events['addon command']('sun')
check(line(w, OWN, 'rejected') == 'panel sun' and frame(w, OWN) == nil, 'a refused line')
check(#w.chat == 1 and w.chat[1]:find('update XIris', 1, true), 'a refusal is said once')
-- The mouse over the panel, as the renderer says in the file beside the command file: the wheel and presses kept from the
-- game while it has it, and the release of a press that was kept.
local mouse = w.events.mouse
check(not mouse(1) and not mouse(10), 'no mouse file: nothing kept')
write(OWN .. '.mouse', '1')
check(mouse(10) == true and mouse(1) == true and mouse(0) == nil, 'the wheel and a press over the panel are kept')
write(OWN .. '.mouse', '0')
check(mouse(2) == true and not mouse(2) and not mouse(1) and not mouse(10), 'its release too; nothing after')

-- No answer for three seconds: this game is not running XIris, said in the chat.
os.remove(OWN .. '.result')
w = load_addon({ XIRIS_DIR = RENDERER, XIRIS_GAME = '4242' })
check(frame(w, OWN, false) == IMPORT, 'a line with no answer')
for _ = 1, 49 do frame(w, OWN, false) end
check(#w.chat == 0, 'not said before three seconds')
for _ = 1, 3 do frame(w, OWN, false) end
check(#w.chat == 1 and w.chat[1] == 'XIris: this game is not running XIris.', 'said after three seconds')
-- One frame longer than three seconds right after a line (a zone's load): the renderer answers in the frame after it.
os.remove(OWN .. '.result')
w = load_addon({ XIRIS_DIR = RENDERER, XIRIS_GAME = '4242' })
check(frame(w, OWN, false) == IMPORT, 'a line, then a long frame')
w.clock = w.clock + 3.5
w.events.prerender()
write(OWN .. '.result', 'ok\n')
check(frame(w, OWN, false) == 'panel mouse-file' and #w.chat == 0, 'one long frame is not three seconds without an answer')

-- Without the renderer's two variables (XIris 1.0.7 or before): Windower's own folder and the shared file; no mouse file.
w = load_addon({})
check(frame(w, WINDOWER .. 'look-command.txt') == IMPORT, 'the shared file in Windower\'s folder')
write(WINDOWER .. 'look-command.txt.mouse', '1')
check(not w.events.mouse(1), 'no mouse file without the game\'s number')
-- A game number that is not a number: the shared file, in d3d8.dll's folder.
w = load_addon({ XIRIS_DIR = RENDERER, XIRIS_GAME = '42x' })
check(frame(w, RENDERER .. 'look-command.txt') == IMPORT, 'the shared file in the renderer\'s folder')

os.execute('rmdir /s /q "' .. tmp .. '" >nul 2>nul')
print(('Windower add-on: %d checks passed'):format(checks))
