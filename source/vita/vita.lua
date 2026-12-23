-- PS Vita additions for Angry Birds Space.
--
-- Runs inside the game's own Lua, in the slot of RovioShelf.lua (a cross-promotion
-- shelf), which the game loads while it builds its main menu.  Everything here
-- wraps or replaces functions at run time; no game file is changed.

local vita = gcinfo or (_G and _G.gcinfo)      -- bridge to source/vita/overlay.c
local function no() return false end
local function nothing() end
local function log(s) vita(5, tostring(s)) end

---------------------------------------------------------------- language
-- The game itself supports English and Japanese.  Its Simplified Chinese text
-- and fonts are complete too, only switched off.  Other languages come from the
-- port and take the place of the English text, see i18n.c.
local language = ({ [0] = "ja_JP", [11] = "zh_CN" })[vita(7)]     -- SCE_SYSTEM_PARAM_LANG_*
if language and setLocale then
    supportedLanguages = { "ja_JP", "en_EN", "zh_CN" }
    local ok, err = pcall(setLocale, language)
    if ok then
        setLocale = nothing                    -- keep the game from setting it back
    else
        log("language: " .. tostring(err))
        pcall(setLocale, "en_EN")
    end
end

-- Saved missions keep the wording of the language they were made in: renew it.
if MissionSystem and MissionSystem.MissionMenu then
    local init = MissionSystem.MissionMenu.init
    MissionSystem.MissionMenu.init = function(self, ...)
        for i = 1, 3 do
            local m = MissionSystem.missions[i]
            if m and m.type then
                local ok, new = pcall(function()
                    return MissionSystem.mission:new(m.level, m.levelNr, m.theme, m.type, m.difficulty,
                        m.grindMaterial, m.grindAmount)
                end)
                if ok and new.description then m.description = new.description end
            end
        end
        return init(self, ...)
    end
else
    log("missions: not loaded yet")
end

---------------------------------------------------------------- advertising: off
haveInGameAds, canShowAd, shouldShowPopup = no, no, no
g_use_ingame_ads = false
g_rewardVideoReady = false
g_levelSelectionVideoReady = false
channelEnabled = false                         -- Toons.TV

if AdsSubSystem then
    for _, name in ipairs({ "tryShowInGameAd", "showUnlockVideo", "showRewardVideo", "showBanner",
            "tryRestoreBanner", "showExpandable", "showInterstitial", "showInGameNative",
            "initRovioNews", "showRovioNews", "clickPopup", "showMainMenuPopup" }) do
        AdsSubSystem[name] = no
    end
end
if RovioAds then
    pcall(function()
        for _, name in ipairs({ "startSession", "show", "click", "addPlacement", "addPlacementNative",
                "addPlacementWithGeometry", "trackConversion", "wasSuccessfullyShown" }) do
            RovioAds[name] = no
        end
    end)
end
if buildSettings then                          -- the game's own switches
    for _, flag in ipairs({ "starWarsCrossSell", "abFriendsCrossSell", "trailerLink", "socialLinks",
            "demoPopup" }) do
        buildSettings[flag] = false
    end
end

---------------------------------------------------------------- loading
-- The game takes its pictures in groups.  On the way from one screen to the next it first
-- gives back all it has and then loads what it needs, often the very same again.  Here a
-- group given back waits until it is known whether the next screen wants it.  And what will
-- have to be loaded is named beforehand, so that the other processor cores can unpack it.
local loadingFrame, planetInFront = nothing, nothing
if Assets and loadLevel and checkAndLoadTheme and blockTable then
    local acquire, release = Assets.acquireGroup, Assets.releaseGroup
    local held, waiting, waited, loading = {}, {}, 0, false
    local always = { BUTTONS = true, MENU = true, INGAME_COMMON = true }     -- every screen of the game itself
    local wanted, announced = always, {}

    local function letGo(keep)
        local rest = {}
        for _, w in ipairs(waiting) do
            if keep and keep[w[1]] then
                rest[#rest + 1] = w
            else
                held[w[1]] = math.max((held[w[1]] or 1) - 1, 0)
                release(w[1], w[2])
            end
        end
        waiting = rest
    end

    Assets.releaseGroup = function(name, owner)
        waiting[#waiting + 1] = { name, owner }
        waited = 0
        if loading then letGo(wanted) end
    end

    Assets.acquireGroup = function(name, owner)
        for i, w in ipairs(waiting) do
            if w[1] == name and w[2] == owner then
                table.remove(waiting, i)
                return
            end
        end
        if (held[name] or 0) == 0 then letGo(wanted) end       -- make room first, as the game does
        held[name] = (held[name] or 0) + 1
        return acquire(name, owner)
    end

    local function add(to, groups)
        for _, group in ipairs(groups or {}) do to[group] = true end
        return to
    end
    local function levelGroups(name)
        local data = name and getLevelMetadata(name)
        return add({ RESULT = true }, data and data.loadList and data.loadList.groups)
    end
    local function themeGroups(to, name)
        local theme = blockTable.themes and blockTable.themes[name]
        if theme and theme.assetPrefix then
            if not theme.noIngame then to[theme.assetPrefix .. "_INGAME"] = true end
            to[theme.assetPrefix .. "_THEME"] = true
            add(to, theme.loadList and theme.loadList.groups)
        end
        return to
    end
    local function folderTheme(folder)
        return ({ bonus = "themeEggsteroid", dangerZone = "themedanger", theme_Kelloggs = "themeKelloggs",
            theme10 = "theme10_00_levelselection" })[folder] or folder
    end

    local function announce(groups, instead)
        local new = {}
        for group in pairs(groups) do
            if (held[group] or 0) == 0 and not announced[group] then new[#new + 1] = group end
        end
        if #new == 0 then return end
        if instead then
            vita(16)
            announced, new = {}, {}
            for group in pairs(groups) do
                if (held[group] or 0) == 0 then new[#new + 1] = group end
            end
        end
        for _, group in ipairs(new) do
            announced[group] = true
            vita(16, group)
        end
    end

    local load = loadLevel
    loadLevel = function(...)
        local groups = add(levelGroups(levelName), { "BUTTONS", "MENU", "INGAME_COMMON" })
        if levelName == "LevelSelection" then themeGroups(groups, folderTheme(currentFolder)) end
        announce(groups, true)
        wanted, loading = groups, true
        letGo(wanted)
        return load(...)                       -- the groups follow after it, in the same frame
    end

    local change = checkAndLoadTheme
    checkAndLoadTheme = function(name, ...)
        if name == currentTheme then return change(name, ...) end
        local groups = {}
        for group in pairs(wanted) do groups[group] = true end
        themeGroups(groups, name)
        announce(groups)
        wanted, loading = groups, true
        return change(name, ...)
    end

    loadingFrame = function()
        if loading then wanted, loading, announced = always, false, {} end
        if #waiting == 0 then return end
        waited = waited + 1
        if waited > 30 then letGo() end
    end

    -- The screen with the planets: get the one in front ready while the player looks at it.
    local place, since, ready
    planetInFront = function(page)
        local at = math.ceil((page._currentAnchor or 1) - 0.5)
        if at ~= place then place, since, ready = at, 0, false end
        since = since + 1
        if ready then
            vita(17)
        elseif since == 12 then
            ready = true
            for entity, position in pairs(page._positionMapping) do
                local episode = page._entityEpisodeMapping[entity]
                if episode and position == (at - 1) % page._buttonCount + 1 then
                    local folder = actions.myLevelFolders[episode.index]
                    announce(themeGroups(levelGroups("LevelSelection"), folderTheme(folder)), true)
                    log("in front: " .. tostring(folder))
                end
            end
        end
    end
else
    log("loading: not as expected")
end

-- Planets that only advertise: social networks and other Rovio games.
gotoFacebook, gotoTwitter = nothing, nothing
local loadLuaTable = native.loadLuaTable
native.loadLuaTable = function(name, ...)
    local scene, err = loadLuaTable(name, ...)
    if name == "scenes/EpisodeSelection.lua" and scene and scene.entities then
        for _, link in ipairs({ "facebook_link", "twitter_link", "friends_link", "starwars_link" }) do
            scene.entities[link] = nil
        end
    end
    return scene, err
end

if native.AppRater then pcall(function() native.AppRater.promptPoint = no end) end

local function drop(parent, name)
    if parent and parent:getChild(name) then parent:removeChildByName(name) end
end

local mainMenuEntry = menu.MainMenu.onEntry
menu.MainMenu.onEntry = function(self)
    drop(self, "channelButton")
    drop(self:getChild("rightSlider"), "trailerButton")            -- web links and
    drop(self:getChild("optionsSlider"), "notificationButton")     -- phone features
    drop(self:getChild("optionsSlider"), "showKeyboardButton")     -- that a Vita lacks
    local ad = self:getChild("ingameNative")
    if ad then                                 -- the menu still toggles this one
        ad.draw, ad.onPointerEvent, ad.hitTest, ad.returnValue = nothing, nothing, no, nil
    end
    mainMenuEntry(self)
end

---------------------------------------------------------------- shop: free, offline
if iap and iap.Payment then
    local pay = iap.Payment
    pay.isInitialized = function() return true end
    local free = ({ [0] = "無料", [2] = "GRATUIT", [3] = "GRATIS", [4] = "GRATIS", [5] = "GRATIS", [7] = "GRÁTIS", [8] = "ДАРОМ",
                    [11] = "免费", [16] = "GRATIS", [17] = "GRÁTIS" })[vita(7)] or "FREE"
    pay.getPrice = function() return free end
    pay.requireLogin = function(ok) if ok then ok() end end
    pay.buyProduct = function(id) native.CloudPayment.onProductPurchased(id) end
    if SettingsWrapper:isBeakImpactPart2Bought() == nil then SettingsWrapper:setBeakImpactPart2Bought(false) end
end

---------------------------------------------------------------- button icons
-- Same order as VitaIcon in overlay.h
local CROSS, CIRCLE, SQUARE, TRIANGLE, L, R, START, SELECT = 0, 1, 2, 3, 4, 5, 6, 7
local UP, DOWN, LEFT, RIGHT = 10, 11, 12, 13     -- D-pad
local NONE = -1
local MENU, PLAY = 1, 2

-- What a button does (its returnValue) -> the Vita button that presses it.
local inMenus = {
    GOTO_EPISODE_SELECTION = CROSS, NEXT_LEVEL = CROSS, NEXT_SCREEN = CROSS, CLAIM = CROSS,
    USE_POWERUP = CROSS, YES = CROSS, OK = CROSS, CONFIRM = CROSS,
    CLOSE = CIRCLE, CLOSE_POPUP = CIRCLE, BACK = CIRCLE, GO_BACK = CIRCLE, CANCEL = CIRCLE, NO = CIRCLE,
    PAUSE_CLICKED = CIRCLE, RETURN_TO_LEVEL_SELECTION = CIRCLE,
    BACK_TO_GAME = START, BACK_TO_LEVEL_SELECTION = SELECT,
    RESTART_LEVEL = TRIANGLE, RESTART_CLICKED = TRIANGLE,
    OPEN_SHOP = SQUARE, GOTO_SHOP = SQUARE,
    ACTIVATE_WINGMAN = SQUARE, MIGHTY_EAGLE = SELECT,      -- level failed; the latter opens the shop
    TOGGLE_OPTIONS = SELECT, TOGGLE_RIGHT_OPTIONS = TRIANGLE,
    ENTER_TUTORIAL_LEVEL = TRIANGLE, SHOW_TUTORIALS = SELECT,
}
-- In a level: super powers on the face buttons, the row along the bottom on the
-- D-pad (Up opens and closes it).
local inPlay = {
    PAUSE_CLICKED = START, ME_CLICKED = TRIANGLE, wingman = SQUARE, SKIP_TO_LEVEL_END = CIRCLE,
    TOGGLE_SLIDER = UP, flock = LEFT, antenna = DOWN, inflate = RIGHT,
}
-- These carry a counter in the lower right corner, so their icon goes on top.
local iconOnTop = { ME_CLICKED = true, wingman = true, TOGGLE_SLIDER = true, flock = true, antenna = true, inflate = true }

local rules, taken, found, inPrompt = inMenus, {}, 0, false
local layout                                   -- a sum over the buttons: changes when one moves
local defaultLevel                             -- the level button that shows Cross

local function addButton(c, x, y, kx, ky)
    if c.inWorld and c.physicsObject then
        local b = blockTable.blocks[c.physicsObject.definition]
        local k = worldScale * (b and b.scale or 1)
        kx, ky = kx * k, ky * k
    end
    local hw, hh = math.abs(c.w * kx) * 0.5, math.abs(c.h * ky) * 0.5
    local cx, cy = x + (c.w * 0.5 - (c.px or 0)) * kx, y + (c.h * 0.5 - (c.py or 0)) * ky
    if cx < 0 or cy < 0 or cx > screenWidth or cy > screenHeight or hw < 4 or hh < 4 then return end
    local action = c.returnValue or "OK"       -- the tutorials' tick has none
    if action == "ACTIVATE_POWERUP" then action = c.meta end
    local icon = c == defaultLevel and CROSS or rules[action] or (inPrompt and CROSS) or NONE      -- a prompt's "yes"
    if icon ~= NONE then
        if taken[icon] then icon = NONE else taken[icon] = true end
    end
    local size = math.max(40, math.min(50, hw * 1.05))
    local ix = cx + math.min(hw, 70) * 0.68
    local half = size * 0.5
    if icon == START or icon == SELECT then    -- twice as wide as high
        size, half = 38, 38
        local side = cx < screenWidth - 100 and 1 or -1      -- inwards at the edge
        ix = cx + side * math.min(hw, 70) * 0.72
    end
    local iy = cy + (iconOnTop[action] and -0.62 or 0.62) * math.min(hh, 70)
    if action == "wingman" then ix, iy = cx + hw * 0.95, cy - hh * 0.15 end    -- clear of START above
    ix = math.max(half + 2, math.min(screenWidth - half - 2, ix))
    iy = math.max(size * 0.5 + 2, math.min(screenHeight - size * 0.5 - 2, iy))
    vita(2, cx, cy, hw, hh, icon, ix, iy, size)
    found = found + 1
    layout = layout + (cx + cy * 3 + hw * 7) * found
end

-- Level pages: Cross plays the next level without choosing first.  That is the
-- first one without a star or, if there is none, the first one on the page.
local nextLevel, nextRank
local starred = {}                             -- levels known to have a star
local function considerLevel(c, x, y)
    if c.isComic or c.pageNumber or c.featherBonusLevel or not c.startNumber then return end
    local folder = actions.myLevels[c.currentFolder]
    local name = folder and folder[c.startNumber]
    if not name or x < 0 or y < 0 or x > screenWidth or y > screenHeight then return end
    local mirror = mirrorWorldHandler.mirrorVisualsOnly or mirrorWorldHandler.mirror
    local key = mirror and name .. "/m" or name
    if not starred[key] then starred[key] = (tonumber(getLevelStarsFromHighscores(name, mirror)) or 0) > 0 end
    local rank = c.startNumber + (starred[key] and 1000 or 0)
    if not nextRank or rank < nextRank then nextLevel, nextRank = c, rank end
end

local pages
local function collect(f, ox, oy, sx, sy)
    if f.scroll and f.anchors then
        ox, oy = ox - f.scroll.x, oy - f.scroll.y
        if #f.anchors > 1 and f.scroll_axis == "x" then pages = 1 end
    end
    local ch = f.children
    for i = 1, #ch do
        local c = ch[i]
        if c.visible and c.active ~= false then
            local x, y = ox + c.x, oy + c.y
            local kx, ky = sx * c.scaleX, sy * c.scaleY
            local tucked = c.returnValue == "ACTIVATE_POWERUP" and (f.state == "CLOSED" or f.state == "CLOSING")
            if (c.returnValue or c.name == "closeButton") and not tucked and c.hitTest and c.image and c.enabled ~= false and not c.disabled then
                if c.inWorld and c.physicsObject then considerLevel(c, x, y) end
                addButton(c, x, y, kx, ky)
            end
            if c.children then collect(c, x, y, kx, ky) end
        end
    end
end

local function collectOne(f)
    collect(f, f.x, f.y, f.scaleX, f.scaleY)
end

local function isPopup(c)
    if c._vitaPushed then return true end
    local bg = c.children and c:getChild("bg")
    if bg and bg.children and bg:getChild("close") then return true end    -- nameless prompts ("quit?")
    local n = c.name or ""
    if n == "comicPage" then return not c._finished and #c.children > 0 end
    return n == "tutorialFrame" or n:find("Popup", 1, true) or n:find("Prompt", 1, true) or n:find("Menu$")
end

local function topPopup(f)
    for i = #f.children, 1, -1 do
        local c = f.children[i]
        if c.visible and c.active ~= false and isPopup(c) then return c end
    end
end

-- The port's credit, right under the game's logo.
local function reportCredit(f)
    local logo = f.name == "mainMenu" and f:getChild("gameLogo")
    if not logo or not logo.visible then return end
    local x = f.x + (logo.x + (logo.w * 0.5 - (logo.px or 0)) * logo.scaleX) * f.scaleX
    local y = f.y + (logo.y + (logo.h - (logo.py or 0)) * logo.scaleY) * f.scaleY
    vita(13, math.floor(x + 0.5), math.floor(y + 0.5) + 12)
end

local function scan(manager)
    local root = manager:getRoot()
    if not root or manager.sceneChanging then return 0 end
    for i = 0, RIGHT do taken[i] = nil end
    rules, found, pages, inPrompt, layout = inMenus, 0, nil, false, 0
    defaultLevel, nextLevel, nextRank = nextLevel, nil, nil    -- as found in the last frame

    local popup = topPopup(manager:notificationsFrame()) or topPopup(root)
    if popup then
        inPrompt = (popup.name or ""):find("Prompt", 1, true) ~= nil or popup.returnValue ~= nil
        collectOne(popup)
        reportCredit(popup)                    -- the main menu ends up here, too
        if found == 0 then                     -- "tap anywhere" screens
            vita(2, screenWidth * 0.5, screenHeight * 0.5, 30, 30, CROSS, screenWidth - 34, screenHeight - 34, 46)
        end
        return MENU
    end
    if isInGameMode() then
        if isPausePageVisible() then
            local hud = root:getChild("gameHud")
            local page = hud and hud:getChild("pausePage")
            if page then collectOne(page) end
            return MENU
        end
        rules = inPlay
        collectOne(root)
        return PLAY
    end
    collectOne(root)
    if root.name == "episodeSelection" then
        pages = 2                              -- D-pad turns the planets as well
        planetInFront(root)
        local x, y = screenWidth * 0.5, screenHeight * 0.61
        vita(2, x, y, 80, 80, CROSS, x + 78, y + 52, 50)     -- the planet in front
    elseif levelName == "LevelSelection" and getNumCameras() > 1 then
        pages = 1                              -- the name stays after that screen is left
    end
    return MENU
end

-- The bird moves with the camera, so this runs every frame.
local function reportBird()
    local bird = currentBirdName and objects.world and objects.world[currentBirdName]
    if bird and not bird.shot and levelStartPosition and not levelCompleted then
        local dx, dy = bird.x - levelStartPosition.x, bird.y - levelStartPosition.y
        if dx * dx + dy * dy < 2 then
            local sx, sy = physicsToScreenTransform(bird.x, bird.y)
            if sx > 0 and sy > 0 and sx < screenWidth and sy < screenHeight then
                vita(3, 1, sx, sy)
                return
            end
            if vita(3, 2) == 1 then            -- Cross pressed: back to the slingshot
                local cam = objects.castleCameraData[deviceModel].px - objects.birdCameraData[deviceModel].px
                moveToBirdCamera(cam)
            end
            return
        end
    end
    vita(3, 0)
end

-- Every frame the game copies the state of all keys of a PC keyboard, three
-- tables of them, although hardly any is ever down.  Give it only those that are.
if update and keyPressed and keyReleased and keyHold then
    local none = {}
    local function down(all)
        local key, at = vita(15, all, 0)
        if not key then return none end
        local t = {}
        while key do
            t[key] = all[key]
            key, at = vita(15, all, at)
        end
        return t
    end
    local original = update
    update = function(...)
        local pressed, released, hold = keyPressed, keyReleased, keyHold
        keyPressed, keyReleased, keyHold = down(pressed), down(released), down(hold)
        original(...)
        keyPressed, keyReleased, keyHold = pressed, released, hold
    end
else
    log("keys: not found")
end

-- The game leaves most of its memory unused: collect garbage half as often.
if collectgarbage then collectgarbage("setpause", 400) end

---------------------------------------------------------------- LiveArea shortcuts
-- Every picture on the LiveArea page leads somewhere, see shortcut.h.  Only to what the
-- game itself has unlocked.
local worlds = { "theme1", "theme2", "theme3", "theme4", "theme5", "theme6", "theme7", "theme81", "theme82", "theme10", "dangerZone" }

local function isMirrored() return mirrorWorldHandler.mirrorVisualsOnly or mirrorWorldHandler.mirror end
local function hasStar(name) return (tonumber(getLevelStarsFromHighscores(name, isMirrored())) or 0) > 0 end
local function isComic(name) return getLevelMetadata(name).type == "comic" end

local function openLevels(folder, wanted)      -- the numbers of the levels that may be played
    local open = {}
    for n, name in ipairs(actions.myLevels[folder] or {}) do
        if name ~= "LevelSelection" and isLevelUnlocked(folder, n) and wanted(name) then open[#open + 1] = n end
    end
    return open
end

local function goTo(folder, n)                 -- without n to the page with its levels
    for i, f in ipairs(actions.myLevelFolders) do
        if f == folder then SettingsWrapper:setLastOpenedEpisode(i - 1) end
    end
    objects.previousLevel = nil
    setCurrentFolder(folder)
    setLevelFolder("levels/" .. folder .. "/")
    if n then
        setCurrentLevel(n)
        setLevelName(actions.myLevels[folder][n])
        SettingsWrapper:setLastLevelPage(folder, getPageNumber(folder, n) - 1)
    else
        setLevelName("LevelSelection")
    end
    log("shortcut: " .. folder .. " " .. (n and actions.myLevels[folder][n] or "page"))
    GameSystem.eventManager:notify({ id = events.EID_CHANGE_SCENE, target = "GameScene" })
end

local function goToMap()
    menu.EpisodeSelection.enter()
end

local function continue()
    local function new(name)
        if isComic(name) then return not SettingsWrapper:isComicWatched(name) end
        return not hasStar(name)
    end
    local last = actions.myLevelFolders[(SettingsWrapper:getLastOpenedEpisode() or 0) + 1]
    for i = 0, #worlds do                      -- the world played last, then the others
        local folder = worlds[i]
        if i == 0 then for _, f in ipairs(worlds) do if f == last then folder = f end end end
        local n = folder and openLevels(folder, new)[1]
        if n then return goTo(folder, n) end
    end
    goToMap()
end

local shortcuts = {
    continue,
    function()                                 -- a boss not beaten yet, else the last one
        local folder, n
        for _, f in ipairs(worlds) do
            local boss = openLevels(f, function(name) return name:find("Boss", 1, true) end)[1]
            if boss then
                folder, n = f, boss
                if not hasStar(actions.myLevels[f][boss]) then break end
            end
        end
        if n then goTo(folder, n) else continue() end
    end,
    function()                                 -- any level
        local all = {}
        for _, f in ipairs(worlds) do
            for _, n in ipairs(openLevels(f, function(name) return not isComic(name) end)) do all[#all + 1] = { f, n } end
        end
        if #all == 0 then return continue() end
        local pick = all[math.random(#all)]
        goTo(pick[1], pick[2])
    end,
    goToMap,
    function() goTo("theme2") end,
}

local shortcut = 0
local function followShortcut(manager)
    local tapped = vita(18)
    if tapped > 0 then shortcut = tapped end
    if shortcut == 0 or manager.sceneChanging then return end
    local root = manager:getRoot()
    if not root or (root.name ~= "episodeSelection" and root.name ~= "GameScene") then return end
    local inMenu = root.name == "GameScene" and levelName == "MainMenu"      -- that is a level, too
    if inMenu and not root:getChild("mainMenu") then return end
    local go = shortcuts[shortcut]
    local playing = root.name == "GameScene" and not inMenu and levelName ~= "LevelSelection"
    if go == continue and playing then go = nil end       -- it waits there, paused
    if go == goToMap and root.name == "episodeSelection" then go = nil end
    shortcut = 0
    if go then
        local ok, err = pcall(go)
        if not ok then log("shortcut: " .. tostring(err)) end
    end
end

local failures, tick, lastMode = 0, 0, 0
local lastLayout, moving = 0, 0                -- moving: scans to go at the quick pace
local function report(manager)
    -- The HUD hardly moves during play; menus animate, so follow them closely.
    tick = tick + 1
    if lastMode == PLAY and tick % (moving > 0 and 2 or 8) ~= 0 then
        reportBird()
        return
    end
    vita(1, 0, false)
    lastMode = scan(manager)
    if layout ~= lastLayout then lastLayout, moving = layout, 6 else moving = moving - 1 end
    vita(6, lastMode, pages or 0)
    vita(4)
    if lastMode == PLAY then reportBird() end
end

local pushed = MenuManager.eventTriggered
MenuManager.eventTriggered = function(self, event)
    if event and event.id == events.EID_PUSH_FRAME then
        local t = event.target
        if type(t) == "string" then t = self.links[t] and self.links[t].instance end
        if t then t._vitaPushed = true end
    end
    return pushed(self, event)
end

local draw = MenuManager.draw
MenuManager.draw = function(self)
    draw(self)
    loadingFrame()
    followShortcut(self)
    if failures < 5 then
        local ok, err = pcall(report, self)
        if not ok then
            failures = failures + 1
            log("icons: " .. tostring(err))
            vita(1, 0, false)
            vita(4)
        end
    end
end

log("Vita additions loaded")
