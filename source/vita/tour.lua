-- Test builds only: visits one level after another, shoots a bird in each and
-- logs memory and frame times.  Started by "<ms> 9 <seconds per level> <levels per world> 0"
-- in touch.txt; a fifth value picks the world to start with.
do
    local list, at, started, shot, measured
    local cover                                                 -- what came up over the level
    local heavy = { theme3 = { LevelT2B_10 = 1, LevelT2B_9 = 1 }, eggLevels = { AE_P25_Level509 = 1 }, theme6 = { T6_P17_Level347 = 1 },
        theme7 = { T7_P1_Level56 = 1 }, dangerZone = { P14_Level307 = 1 }, theme5 = { T5_Boss = 1 } }
    local suspects = { eggLevels = { AE_P25_Level509 = 1, Theme10_bonus_02 = 1 }, featherLevels = { FL_P16_Level362 = 1, FL_P40_Level850 = 1, Theme10_bonus_01 = 1, theme81_feather = 1 }, theme10 = { Theme10_level_08 = 1, Theme10_level_10 = 1, Theme10_level_13 = 1 }, theme2 = { P14_Level289 = 1, T2_Level284 = 1 }, theme3 = { LevelT2B_10 = 1 }, theme5 = { T5_Boss = 1, T5_P16_360 = 1 }, theme6 = { T6_P16_Level372 = 1, T6_P16_Level373 = 1, T6_P16_Level374 = 1, T6_P17_Level347 = 1, T6_P17_Level348 = 1, T6_P24_Level498 = 1, T6_P24_Level499 = 1, T6_P25_Level506 = 1, T6_P25_Level507 = 1, T6_P25_Level508 = 1, T6_P30_Level619 = 1, T6_P30_Level621 = 1, T6_P30_Level623 = 1 }, theme7 = { T7_P21_Level454 = 1, T7_P40_Level840 = 1 }, theme81 = { level_Miner08 = 1 }, theme9 = { Theme9_level_11 = 1 }, theme_Kelloggs = { kelloggs_level_05 = 1 } }
    local worst = { dangerZone = { P14_Level308 = 1 }, featherLevels = { FL_P16_Level362 = 1 }, theme6 = { T6_P24_Level498 = 1, T6_P25_Level506 = 1, T6_P30_Level619 = 1, T6_P30_Level623 = 1, T6_P16_Level373 = 1, T6_P16_Level374 = 1, T6_P25_Level508 = 1 } }
    local function build(per, first)
        list = {}
        if first < 0 then                                       -- only the heaviest levels
            for f, names in pairs(first == -2 and suspects or first == -3 and worst or first == -6 and { dangerZone = { P14_Level308 = 1 }, theme6 = { T6_P30_Level614 = 1, T6_P24_Level499 = 1, T6_P30_Level623 = 1, T6_P16_Level366 = 1 }, theme81 = { level_Miner17 = 1, level_Miner18 = 1 }, theme10 = { Theme10_level_13 = 1 }, theme_Kelloggs = { kelloggs_level_05 = 1 } } or first == -4 and { featherLevels = { FL_P16_Level362 = 1 }, theme6 = { T6_P30_Level623 = 1 } } or heavy) do
                for n, name in ipairs(actions.myLevels[f]) do if names[name] then list[#list + 1] = { f, n, name } end end
            end
            table.sort(list, function(a, b) return a[1] .. a[3] < b[1] .. b[3] end)
            if first == -5 then                                 -- from world to world and back, for the loading
                local all = {}
                for round = 1, 40 do for i, l in ipairs(list) do if l[3] ~= "LevelT2B_10" then all[#all + 1] = l end end end
                list = all
            end
            return
        end
        local folders = {}
        for f in pairs(actions.myLevels) do folders[#folders + 1] = f end
        table.sort(folders)
        for i, f in ipairs(folders) do
            if i > first and f ~= "bonus" and f ~= "appData" then
                local lv, good = actions.myLevels[f], {}
                for n = 1, #lv do
                    if not lv[n]:find("Comic", 1, true) and lv[n] ~= "LevelSelection" and not lv[n]:find("tidbit", 1, true) then good[#good + 1] = n end
                end
                local step = per > 0 and math.max(1, math.floor(#good / per)) or 1
                local k = 0
                for n = #good, 1, -step do
                    k = k + 1
                    if per > 0 and k > per then break end
                    list[#list + 1] = { f, good[n], lv[good[n]] }
                end
            end
        end
        log("TOUR " .. #list .. " levels, " .. #folders .. " folders")
    end
    SettingsWrapper.isComicWatched = function() return true end
    local function go(l)
        setCurrentFolder(l[1])
        setLevelFolder("levels/" .. l[1] .. "/")
        setCurrentLevel(l[2])
        setLevelName(l[3])
        local e
        if at == 1 then e = { id = events.EID_CHANGE_SCENE, target = "GameScene" }
        else e = { id = events.EID_CHANGE_INGAME_LEVEL } end
        GameSystem.eventManager:notify(e)
    end
    -- The same work on the original interpreter loop and on lua_fast.c
    local function work(n)
        local out = {}
        local function put(...)
            for i = 1, select("#", ...) do out[#out + 1] = tostring((select(i, ...))) end
        end
        local function vals(a, b, c, d) return a, b, c, d end
        local Base = { name = "base", f = function(self, x) return x + self.k end }
        Base.__index = Base
        local Mid = setmetatable({ g = function(self) return self:f(2) * 2 end }, Base)
        Mid.__index = Mid
        local odd = setmetatable({}, { __index = function(t, k) return "?" .. tostring(k) end,
            __newindex = function(t, k, v) rawset(t, k, v and v * 2) end,
            __add = function(a, b) return 7 end, __eq = function() return true end, __lt = function() return true end,
            __le = function() return false end, __call = function(self, a, b) return b, a end, __unm = function() return 5 end,
            __concat = function(a, b) return "cat" end })
        local twin = setmetatable({}, getmetatable(odd))
        for round = 1, n do
            local o = setmetatable({ k = round }, Mid)
            put(o:f(1), o:g(), o.name, o.missing, rawget(o, "name"))
            o.name = "own"; put(o.name); o.name = nil; put(o.name)
            put(odd.x, odd[3], odd + 1, 1 + odd, -odd, odd(1, 2), odd == twin, odd ~= twin, odd < twin, odd <= twin, odd .. "a")
            odd["w" .. round] = 4; put(rawget(odd, "w" .. round))
            local t = {}
            for i = 1, 40 do t[i] = i * 0.5 end
            put(#t, #"four", #{}, #{ 1, nil, 3 }, #{ n = 1 })
            for i = 40, 20, -1 do t[i] = nil end
            put(#t); t[5.5] = "half"; t[-1] = "neg"; t[1e10] = "big"; t[true] = "yes"; t[t] = "self"
            put(t[5.5], t[-1], t[1e10], t[true], t[t], t[0], t[100], t[2.5])
            local count, sum = 0, 0
            for key, v in pairs(t) do count = count + 1; if type(v) == "number" then sum = sum + v * key end; t[key] = nil end
            put(count, sum, next(t))
            local names = {}
            for i = 1, 30 do names["n" .. i] = i end
            local s1, s2 = 0, 0
            for a, v in pairs(names) do s1 = s1 + v; for b, w in pairs(names) do if a == b then s2 = s2 + w end end end
            put(s1, s2)
            for k3 in pairs({ 10, 20, x = 1 }) do put(k3) end
            for i, v in ipairs({ 5, 6, nil, 7 }) do put(i, v) end
            for i = 1, 2, 0.25 do put(i) end
            for i = 3, 1 do put("never") end
            for i = 3, 1, -1 do put(i) end
            local a, b, c, d = vals(1, 2); put(a, b, c, d)
            a, b = vals(1, 2, 3, 4); put(a, b, (vals(9, 8)))
            put(vals(vals(1, 2), vals(3, 4)))
            local function va(...) local x, y = ...; return select("#", ...), x, y, ... end
            put(va()); put(va(1, nil, 3))
            local function deep(i) if i == 0 then return "bottom", 1 end return deep(i - 1) end
            local function deeper(i) if i == 0 then return 0 end return 1 + deeper(i - 1) end
            put(deep(300)); put(deeper(150))
            local fs = {}
            for i = 1, 3 do local up = i; fs[i] = function(x) up = up + x; return up end end
            put(fs[1](1), fs[1](1), fs[2](5), fs[3](0))
            local co = coroutine.create(function(x) for i = 1, 3 do x = x + coroutine.yield(x * i) end return "end" end)
            for i = 1, 5 do put(coroutine.resume(co, i)) end
            put(pcall(function() local z = nil; return z.field end))
            put(pcall(function() return {} + 1 end)); put(pcall(function() return 1 < "2" end))
            put(pcall(function() error({}) end) == false, pcall(function() local u; u() end))
            put(1 / 0, -1 / 0, 0 / 0 == 0 / 0, 0 / 0 < 1, not (0 / 0 >= 1), 7 % 3, -7 % 3, 2 ^ 10, 0.1 + 0.2, "10" + 5, "3" * "4")
            put(1 == 1, "a" == "a", nil == false, "a" < "b", not nil, not 0, nil and 1, false or 2, 1 and 2, nil == nil)
            local x = nil or false; local y = x or "alt"; local z = y and round; put(x, y, z)
            local list = {}
            for i = 1, 60 do list[i] = (i * 7919) % 101 end
            table.sort(list, function(p, q) return p > q end); put(table.concat(list, ","))
            vitaTestGlobal = round; put(vitaTestGlobal); vitaTestGlobal = nil; put(vitaTestGlobal)
            local rec = {}; for i = 1, 200 do rec = { rec, i, tostring(i) } end
            put(rec[2], rec[1][1][3])
        end
        return table.concat(out, "|"):gsub("table: %w+", "T"):gsub("function: %w+", "F")
    end
    local function compare()
        vita(14, 1); local ok1, a = pcall(work, 3)
        vita(14, 0); local ok2, b = pcall(work, 3)
        local where = 0
        if a ~= b then for i = 1, #a do if a:sub(i, i) ~= b:sub(i, i) then where = i; break end end end
        log("LUATEST " .. (ok1 and ok2 and a == b and "same" or "DIFFERENT") .. " " .. #a .. " " .. #b .. " " .. (where > 0 and a:sub(where - 40, where + 40) .. " <> " .. b:sub(where - 40, where + 40) or a:sub(-60)))
        local function spin()
            local t, o = { x = 1, y = 2 }, setmetatable({}, { __index = { m = function(s, v) return v end } })
            local r = 0
            for i = 1, 30000 do t.x = t.x + t.y; r = r + o:m(i % 2); if r > 1e6 then r = 0 end end
            return r
        end
        local t0 = vita(14, 1); spin(); local t1 = vita(14, 0); spin(); local t2 = vita(14, 0)
        log("LUATEST original " .. (t1 - t0) .. " us, fast " .. (t2 - t1) .. " us")
    end
    local plain = report
    report = function(manager)
        plain(manager)
        local step = vita(8, 0)
        if step == 0 then return end
        local now = vita(8, 3)
        if not list then compare(); build(vita(8, 1), vita(8, 2)); at = 0; started = -1e9 end
        local t = now - started
        if t >= step then
            if at > 0 and list[at] then
                vita(10, "TOUR " .. list[at][1] .. "/" .. tostring(list[at][3]) .. (levelName == list[at][3] and "" or " NOT LOADED: " .. tostring(levelName)) .. " won=" .. (levelCompleted and 1 or 0) .. " lost=" .. (levelFailed and 1 or 0) .. (cover and " over:" .. cover or ""))
            end
            at = at + 1
            started, shot, measured, cover = now, 0, false, nil
            if list[at] then go(list[at]) else log("TOUR done"); started = 1e9 end
            return
        end
        if t > 1 and not cover then
            local p = topPopup(manager:notificationsFrame()) or topPopup(manager:getRoot())
            if isPausePageVisible() then cover = "pause" elseif p then cover = tostring(p.name or "nameless"):gsub("%s", "_") end
            if cover then cover = cover .. "@" .. math.floor(t * 1000) .. "ms,shot" .. shot end
        end
        if t > 2 and not measured then
            measured = true
            if at == 1 and vita(8, 4) == 0 then      -- not in the timing-only tour
                local function call(amount, w)
                    return { definitionName = "groundHit", amount = amount, x = 0, y = 0, w = 1, h = 1, angle = 0, mode = 0 }
                end
                local name
                for k in pairs(particleTable.particles) do if not name or k < name then name = k end end
                for round = 1, 2 do for mode = 1, 0, -1 do for _, amount in ipairs({ 0, 1, 20 }) do
                    local a = call(amount); a.definitionName = name
                    particles.native_addParticlesWithMode(a)
                    vita(11, mode)
                    for i = 1, 20 do particles.native_addParticlesWithMode(a) end
                    vita(12, 20, name .. " mode " .. mode .. " amount " .. amount)
                end end end
                vita(11, 0)
                for i = 1, 20 do putParticles({ x = 0, y = 0, particles = name, amount = 0 }) end
                vita(12, 20, "putParticles amount 0")
            end
            if vita(8, 4) == 0 then vita(11, vita(8, 1) > 0 and 2 or 0) end     -- compare in short tours only
            vita(10)
        end
        if t > 2.5 + shot * 0.3 and shot < 4 then
            local b = currentBirdName and objects.world and objects.world[currentBirdName]
            if b and levelStartPosition then
                local x, y = physicsToScreenTransform(b.x, b.y)
                if shot == 0 then vita(9, 0, x, y)
                elseif shot == 1 then vita(9, 2, x - 60, y + 10)
                elseif shot == 2 then vita(9, 2, x - 110, y + 25)
                else vita(9, 1, 0, 0) end
            elseif shot == 3 then vita(9, 1, 0, 0) end
            shot = shot + 1
        end
    end
end
