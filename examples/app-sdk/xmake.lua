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
