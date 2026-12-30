def build(b, lua):
    src = lua / "src"
    # LUA_USE_LINUX would also enable dlopen.
    flags = ["-DLUA_USE_POSIX"]
    programs = ("lua", "luac")
    objects = [b.compile(path, flags) for path in sorted(src.glob("*.c")) if path.stem not in programs]
    library = b.library("liblua.a", objects)
    files = {"lib/liblua.a": library}
    for name in programs:
        files[f"bin/{name}"] = b.program(name, [b.compile(src / f"{name}.c", flags), library])
    for header in ("lua.h", "luaconf.h", "lauxlib.h", "lualib.h", "lua.hpp"):
        files[f"include/{header}"] = src / header
    files["share/licenses/lua/readme.html"] = lua / "doc/readme.html"
    return files
