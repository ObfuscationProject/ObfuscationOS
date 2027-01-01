set_project("application-examples")
includes(path.join(os.getenv("OK_APP_SDK"), "xmake", "app.lua"))

target("sdk-hello")
    set_kind("phony")
    set_targetdir("build")
    add_rules("ok.app", {app_interface = 1, version = "1.0", sources = {"hello.c"}})

target("sdk-button")
    set_kind("phony")
    set_targetdir("build")
    add_rules("ok.app", {app_interface = 1, version = "1.0", gui = true, sources = {"button.c"}})

target("sdk-welcome")
    set_kind("phony")
    set_targetdir("build")
    add_rules("ok.app", {app_interface = 1, version = "1.0", gui = true,
                         launcher = "sdk-welcome.desktop", sources = {"welcome.c"}})

for _, name in ipairs({"notes", "pictures", "network", "gallery", "drawing", "files", "sound", "worker"}) do
    target("sdk-" .. name)
        set_kind("phony")
        set_targetdir("build")
        add_rules("ok.app", {app_interface = 1, version = "1.0", gui = true, sources = {name .. ".c"}})
end
