-- In the place of the game's menu/menu.lua, which is just "menu = {}".
--
-- The game shows Rovio's logo for three seconds before it starts to load, and its loading
-- picture for two more after it has finished.  Here the logo is shorter and the
-- loading picture goes as soon as the menu is ready.
menu = {}
setmetatable(menu, { __newindex = function(t, name, class)
    rawset(t, name, class)
    if name ~= "SplashPage" then return end
    setmetatable(t, nil)
    class.new = function(self, ...)
        class.new = nil                        -- from here on the inherited one
        local switch = class.switchToSplash
        class.switchToSplash = function(page, index)
            switch(page, index)
            page.currentSplash.duration = page.currentSplash.drawLoading and 0 or 1.2
        end
        return class.new(self, ...)
    end
end })
