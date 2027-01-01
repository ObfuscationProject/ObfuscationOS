set_project("paper-games")
includes(path.join(os.getenv("OK_APP_SDK"), "xmake", "app.lua"))

local summaries = {
    mines = "Find ten hidden mines with numbered clues and flags.",
    pairs = "Slide and combine matching tiles to reach 2048.",
    klondike = "Play draw-one solitaire with 128 winnable deals."
}
for _, game in ipairs({"mines", "pairs", "klondike"}) do
    target("paper-" .. game)
        set_kind("phony")
        set_targetdir(path.join("build", os.getenv("OK_APP_ARCH"), os.getenv("OK_APP_MODE")))
        add_rules("ok.app", {app_interface = 1, version = "1.0", gui = true,
                             summary = summaries[game], launcher = "paper-" .. game .. ".desktop",
                             sources = {"window.c", game .. "_view.c", game .. ".c"}})
end
