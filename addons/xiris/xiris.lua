addon.name    = 'xiris';
addon.author  = 'KraturLabs';
addon.version = '1.0';
addon.desc    = 'Graphics settings for XIris: /xiris opens the panel';
-- The settings panel is XIris's own: the renderer draws it, the same under Ashita and Windower (src/native/panel). This
-- add-on only passes /xiris on and says which character is logged in, so each keeps their own settings (beside d3d8.dll,
-- xiris\settings\characters\<name>.txt). /xiris opens and closes the panel; /xiris <tab> opens it on a tab ("sun", "pt",
-- "vr"...); /xiris effects opens it with the Effect Lighting window; /xiris fps shows the FPS counter; /xiris off and on switch XIris's graphics (cel, pt and preset too:
-- docs/SETTINGS.md). The settings this add-on's own panel saved before (config\addons\xiris)
-- come over once. /xirisvr <setting> <number>, recenter, restart and save are the headset's, as the retired XIris VR
-- add-on's were (a setting saved at once).
require('common');
local ffi = require('ffi');
ffi.cdef[[
void* __stdcall GetModuleHandleA(const char*);
void* __stdcall GetProcAddress(void*, const char*);
]];
local kernel = ffi.load('kernel32');
local send, told, character, next_who = nil, false, nil, 0;

-- The renderer's command entry (xi12_look_command), once d3d8.dll is XIris; its old settings brought over the first time.
local function connect()
    if send then return true; end
    local module = kernel.GetModuleHandleA('d3d8.dll');
    if module == nil then return false; end
    local p = kernel.GetProcAddress(module, 'xi12_look_command');
    if p == nil then p = kernel.GetProcAddress(module, '_xi12_look_command'); end
    if p == nil then return false; end
    send = ffi.cast('int (__cdecl *)(const char*)', p);
    send(('panel import %s\\config\\addons\\xiris'):format(AshitaCore:GetInstallPath()));
    return true;
end
-- Said once in the chat when the panel cannot be reached: no XIris in this game, or one from before the panel was its own.
local function say(text)
    if told then return; end
    told = true;
    print(('\30\81[XIris]\30\01 %s'):format(text));
end
local function panel(words)
    if not connect() then say('This game is not running XIris.'); return false; end
    if send('panel ' .. words) == 0 then say('This XIris has no settings panel of its own: update XIris.'); return false; end
    return true;
end

-- The character logged in (none on the title screen and the character list), looked for twice a second.
local function follow_character()
    local now = os.clock();
    if now < next_who then return; end
    next_who = now + 0.5;
    local memory = AshitaCore:GetMemoryManager();
    if memory:GetPlayer():GetLoginStatus() ~= 2 then return; end
    local name = memory:GetParty():GetMemberName(0);
    if name == nil or name == '' or name == character or not connect() then return; end
    if send('panel character ' .. name) ~= 0 then character = name; end
end

ashita.events.register('command', 'xiris_command', function(e)
    local text = e.command:lower() .. ' ';
    -- The retired XIris VR add-on's commands: its settings are the VR tab's now.
    local vrline = text:match('^/xirisvr%s+(.-)%s*$');
    if vrline then
        e.blocked = true;
        if vrline == '' or vrline == 'settings' or vrline == 'show' then panel('vr'); return; end
        if vrline == 'hide' then panel('hide'); return; end
        if not connect() then say('This game is not running XIris.'); return; end
        if send('headset ' .. vrline) ~= 0 and vrline ~= 'save' and vrline ~= 'recenter' and vrline ~= 'restart' then send('headset save'); end
        return;
    end
    local words = text:match('^/xiris%s+(.-)%s*$');
    if not words then return; end
    e.blocked = true;
    panel(words);
end);
ashita.events.register('d3d_present', 'xiris_present', follow_character);
