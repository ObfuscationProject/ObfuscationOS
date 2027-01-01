-- The target profile comes from the admitted SDK, independent of the host platform.
rule("ok.app")
    on_build(function (target)
        local sdk = assert(os.getenv("OK_APP_SDK"), "set OK_APP_SDK to the exported application SDK")
        local config = target:extraconf("rules", "ok.app")
        local args = {"-IB", path.join(sdk, "tools", "app_sdk.py"), "--interface", tostring(config.app_interface),
                      "build", "--name", target:name(), "--version", config.version,
                      "--out", path.absolute(target:targetdir())}
        if config.summary then
            table.insert(args, "--summary=" .. config.summary)
        end
        if config.gui then
            table.insert(args, "--gui")
        end
        if config.launcher then
            table.insert(args, "--launcher")
            table.insert(args, config.launcher)
        end
        for _, source in ipairs(config.sources) do
            table.insert(args, source)
        end
        os.vrunv("python3", args)
    end)
rule_end()
