"""Projects, staging and publication for oksdk."""
from __future__ import annotations

import json
import os
from pathlib import Path
import re
import shutil
import stat
import tempfile

import app_build
import app_sdk
import musl_cc
import oap
import sdk_port

SYSTEMS = ("autoconf", "cmake", "make")
SAMPLES = {"controls": ("welcome", "Welcome", "欢迎"), "drawing": ("drawing", "Chart", "图表"),
           "files": ("files", "First line", "首行"), "sound": ("sound", "Sound", "声音"),
           "worker": ("worker", "Event queue", "事件队列")}
TEMPLATES = ("console", "window", "window-cpp", *SAMPLES, "port")
BUILTINS = {"cd", "exit", "echo", "help", "jobs", "fg", "bg"}
COMPILER_HEADERS = {"stddef.h", "stdarg.h", "stdbool.h", "stdalign.h", "stdatomic.h", "limits.h",
                    "float.h", "iso646.h", "stdnoreturn.h", "stdint.h", "varargs.h"}
LICENSE_ID = (r"(?:MIT|ISC|X11|Zlib|BSD-[23]-Clause|curl|Apache-2\.0|MPL-2\.0|Unlicense|0BSD|"
              r"blessing|Vim|PSF-2\.0|Unicode-DFS-2016|FTL|GPL-3\.0-or-later WITH GCC-exception-3\.1|"
              r"A?GPL-[23]\.0-(?:only|or-later)|LGPL-(?:2\.1|3\.0)-(?:only|or-later)|LicenseRef-[\w.-]+)")
LICENSE = re.compile(rf"{LICENSE_ID}(?: (?:AND|OR) {LICENSE_ID})*")


def read_project():
    path = Path("app.json")
    if not path.is_file():
        raise ValueError("missing app.json. Run beside app.json or start with oksdk new demo --template window.")
    try:
        data = json.loads(path.read_bytes())
    except json.JSONDecodeError as error:
        raise ValueError(f"app.json line {error.lineno}, column {error.colno}: {error.msg}") from None
    if not isinstance(data, dict):
        raise ValueError("app.json must contain a JSON object")
    for field in ("system", "name", "version", "summary", "license"):
        if not isinstance(data.get(field), str):
            raise ValueError(f"app.json needs a string field named {field}")
    if not isinstance(data.get("exports"), list) or not all(isinstance(x, str) for x in data["exports"]):
        raise ValueError("app.json needs an exports array of command names")
    if data["system"] == "sources":
        sources = data.get("sources")
        if not isinstance(sources, list) or not sources or not all(isinstance(x, str) and x for x in sources):
            raise ValueError("app.json needs a nonempty sources array of filenames")
        for name in sources:
            if not Path(name).is_file():
                raise ValueError(f"missing source {name}. Check sources in app.json.")
        if not isinstance(data.get("minimal_cxx", False), bool):
            raise ValueError("minimal_cxx in app.json must be true or false")
    tests = data.get("tests", [])
    if not isinstance(tests, list) or not all(isinstance(t, dict) and "args" in t for t in tests):
        raise ValueError("app.json tests must be an array of objects with args")
    if "launcher" in data and not isinstance(data["launcher"], str):
        raise ValueError("app.json launcher must be the ID without .desktop")
    return data


def new(root: Path, arch: str, name: str, template: str, system: str, directory: Path) -> None:
    if not oap.NAME.fullmatch(name):
        raise ValueError("invalid package name. Start with a lowercase letter or digit and use only a-z, 0-9, +, - or _.")
    oap.check_identity(name, "1.0", arch, "store")
    oap.package_filename(name, "1.0")
    window = template.startswith("window") or template in SAMPLES
    if name in BUILTINS:
        raise ValueError(f"{name} is a shell builtin. Choose another command name.")
    if window and not re.fullmatch("[a-z0-9-]+", name):
        raise ValueError("window names use lowercase letters, digits and hyphens. Try my-app.")
    if directory.exists() and not directory.is_dir():
        raise ValueError(f"{directory} is a file. Choose a new directory with --dir.")
    if directory.exists() and any(directory.iterdir()):
        raise ValueError(f"{directory} is not empty. Choose a new directory with --dir.")
    directory.mkdir(parents=True, exist_ok=True)
    project = dict(name=name, version="1.0", summary=name, license="LicenseRef-Private",
                   exports=[name], tests=[{"args": []}], system="sources")
    (directory / "LICENSE").write_text("Private development build. All rights reserved.\n")
    if template == "port":
        (directory / "upstream").mkdir()
        project.update(system=system, program=name, options=[])
    elif window:
        app_id = ("org.example." if len(name) <= 19 else "example.") + name
        if template in SAMPLES:
            example, english, chinese = SAMPLES[template]
            source = example + ".c"
            text = (root / "examples/app-sdk" / source).read_text()
            text = text.replace("org.example." + example, app_id)
            project.pop("tests")
        else:
            english, chinese = "Greeting", "问候"
            source = "window.cpp" if template == "window-cpp" else "window.c"
            text = (root / "tools/appkit" / source).read_text().replace("org.example.APP_NAME", app_id)
            project["tests"] = [{"args": ["--test"]}]
            if template == "window-cpp":
                project["minimal_cxx"] = True
        (directory / source).write_text(text)
        project.update(sources=[source], launcher=name)
        entries = directory / "assets/share/applications"
        entries.mkdir(parents=True)
        (entries / (name + ".desktop")).write_text(
            f"ID={name}\nEXEC=/usr/pkg/bin/{name}\nNAME_EN={english}\nNAME_ZH={chinese}\n"
            f"ORDER=95\nAPP_ID={app_id}\nICON=app\n")
    else:
        shutil.copyfile(root / "examples/app-sdk/hello.c", directory / "hello.c")
        project.update(sources=["hello.c"], tests=[{"args": [], "expect": "Hello from ObfuscationOS!"}])
    (directory / "app.json").write_bytes(app_sdk.encoded(project))


def lint_sources(paths, surface, *, upstream=False):
    seen = set()
    private = set(surface["private"])
    pending = list(paths)
    while pending:
        source = pending.pop().resolve()
        if source in seen:
            continue
        seen.add(source)
        if not source.is_relative_to(Path.cwd()):
            raise ValueError(f"source outside the project: {source}")
        code = source.read_text().replace("\\\n", "")
        code = re.sub(r'("(?:\\.|[^"\\\n])*")|/\*.*?\*/|//[^\n]*', lambda m: m[1] or " ", code, flags=re.S)
        for quote, name in re.findall(r'^\s*#\s*include\s*([<"])([^>"]+)', code, re.M):
            local = source.parent / name
            if name.startswith("/") or (".." in Path(name).parts and not (quote == '"' and local.is_file())):
                raise ValueError(f"nonportable include: {name}")
            if quote == '"' and local.is_file():
                pending.append(local)
            elif name.startswith(("bits/", "sysroot/")):
                raise ValueError(f"implementation header: {name}")
            elif name not in surface["headers"] and (name.startswith(("gui/", "image/", "ok/", "appkit/", "lib/",
                    "oap/", "netproto/", "kernel/", "okcrt", "freetype", "harfbuzz", "wayland", "linux/", "bits/"))
                    or name in ("hb.h", "hb-ft.h", "ft2build.h", "windows.h")):
                raise ValueError(f"private include: {name}")
            elif (not upstream and name not in surface["headers"] and name not in COMPILER_HEADERS
                  and name not in surface["cxx_headers"]):
                raise ValueError(f"include outside the public SDK: {name}")
        code = re.sub(r'"(?:\\.|[^"\\\n])*"', " ", code)
        for word in re.findall(r"\b\w+\b", code):
            if word in private or word.startswith(("OK_SEAT_", "OK_WINDOW_ROLE_MANAGER", "OK_WINDOW_ROLE_SHELL",
                    "OK_WINDOW_ROLE_COMPOSITOR", "OK_WINDOW_IOC_GET_SCENE", "OK_WINDOW_IOC_CREATE_DESKTOP",
                    "okcrt_", "hb_", "FT_", "gui_native_", "gui_shell_", "wl_display_")):
                raise ValueError(f"private import: {word}")


def validate(project, arch, surface):
    name, version = project["name"], project["version"]
    oap.check_identity(name, version, arch, "store")
    oap.package_filename(name, version)
    exports = project["exports"]
    system = project["system"]
    if (not isinstance(exports, list) or not exports or len(set(exports)) != len(exports)
            or any(not oap.NAME.fullmatch(x) or x in BUILTINS for x in exports)
            or (system != "recipe" and exports != [name])):
        raise ValueError("invalid or reserved command exports")
    if not LICENSE.fullmatch(project["license"]):
        raise ValueError("expected a supported SPDX identifier or LicenseRef-...")
    if system == "recipe":
        ports = project["archives"]
        for port in ports:
            # Upstream identities (e.g. lua-compat-5.3 and dated PEMs) are not package filenames.
            if (not re.fullmatch(r"[a-z0-9][a-z0-9+_.-]{0,30}", port["name"])
                    or not re.fullmatch(r"[0-9][A-Za-z0-9+_.-]{0,63}", port["version"])
                    or not re.fullmatch(r"[a-zA-Z0-9][a-zA-Z0-9._+-]*", port["archive"])
                    or port.get("kind", "tar") not in ("tar", "file")
                    or not all(isinstance(x, str) for x in port.get("skip_symlinks", []))
                    or ("source_dir" in port and port.get("kind") == "file")):
                raise ValueError("invalid upstream archive identity or kind")
        if (not ports or not Path("recipe.py").is_file() or len({p["name"] for p in ports}) != len(ports)
                or len({p["archive"] for p in ports}) != len(ports)
                or any(not LICENSE.fullmatch(p["license"]) or not re.fullmatch("[a-f0-9]{64}", p["sha256"]) for p in ports)
                or any(ports[0][key] != project[key] for key in ("name", "version", "license"))):
            raise ValueError("invalid recipe, source pins or licences")
    else:
        if not Path("LICENSE").is_file():
            raise ValueError("missing LICENSE. Add the project licence notice beside app.json.")
        if not Path("LICENSE").read_text().strip():
            raise ValueError("empty licence notice")
        if system == "sources":
            if not project["sources"]:
                raise ValueError("no sources")
            lint_sources(map(Path, project["sources"]), surface)
        elif system in SYSTEMS:
            program = Path(project["program"])
            if program.is_absolute() or ".." in program.parts:
                raise ValueError("invalid port program path")
            sources = (p for p in Path("upstream").rglob("*") if p.suffix in (".c", *musl_cc.CXX_SOURCES))
            lint_sources(sources, surface, upstream=True)
        else:
            raise ValueError(f"unknown build system: {system}")
    for test in project.get("tests", []):
        if (not isinstance(test["args"], list) or not all(isinstance(a, str) for a in test["args"])
                or not isinstance(test.get("expect", ""), str)):
            raise ValueError("tests require an argument list and optional expected line")
        if not isinstance(test.get("window", False), bool) or (test.get("window") and "launcher" not in project):
            raise ValueError("window must be boolean and window tests require a launcher")
    if "launcher" in project:
        launcher = project["launcher"]
        if not re.fullmatch("[a-z0-9-]{1,23}", launcher):
            raise ValueError("invalid launcher ID")
        entry = Path("assets/share/applications") / (launcher + ".desktop")
        if not entry.is_file():
            raise ValueError(f"missing {entry}. Match the filename to launcher in app.json.")
        fields = {}
        for line in entry.read_text().splitlines():
            if not line or line.startswith("#"):
                continue
            key, _, value = line.partition("=")
            if key in fields:
                raise ValueError(f"{entry}: duplicate {key}")
            fields[key] = value
        for field in (*surface["launcher"]["required"], "ICON"):
            if not fields.get(field):
                raise ValueError(f"{entry}: launcher needs {field}")
        if fields["ID"] != launcher:
            raise ValueError(f"{entry}: expected ID={launcher}")
        if fields["EXEC"].split(" ")[0] not in {"/usr/pkg/bin/" + cmd for cmd in exports}:
            raise ValueError(f"{entry}: EXEC must start with an exported command such as /usr/pkg/bin/{exports[0]}")
        if not re.fullmatch("[0-9]{1,3}", fields["ORDER"]):
            raise ValueError(f"{entry}: ORDER must be one to three digits")


def add_assets(assets, files):
    def raise_error(error):
        raise error

    try:
        mode = assets.lstat().st_mode
    except FileNotFoundError:
        return
    if not stat.S_ISDIR(mode):
        raise ValueError(f"invalid asset directory: {assets}")
    for directory, dirs, names in os.walk(assets, onerror=raise_error):
        for name in dirs + names:
            path = Path(directory) / name
            relative = path.relative_to(assets)
            target = relative.as_posix()
            mode = path.lstat().st_mode
            if target in files or relative.parts[0] != "share":
                raise ValueError(f"invalid or duplicate asset: {path}")
            if stat.S_ISREG(mode):
                files[target] = path
            elif not stat.S_ISDIR(mode):
                raise ValueError(f"invalid asset file: {path}")


def pack(root, project, arch, files, stage):
    name, version = project["name"], project["version"]
    exports = ["bin/" + cmd for cmd in project["exports"]]
    files = dict(files)
    if project["system"] != "recipe":
        files[f"share/licenses/{name}/LICENSE"] = Path("LICENSE")
    notices = root / app_sdk.USR / "share/licenses"
    files["share/licenses/musl/COPYRIGHT"] = notices / "musl/COPYRIGHT"
    if "launcher" in project:
        for notice in ("ObfuscationOS/LICENSE", "freetype/FTL.TXT", "harfbuzz/COPYING"):
            files["share/licenses/" + notice] = notices / notice
    add_assets(Path("assets"), files)
    for target, source in files.items():
        oap.check_path(target)
        path = stage / target
        path.parent.mkdir(parents=True, exist_ok=True)
        # A recipe names the target of a symlink inside the package as a string.
        if isinstance(source, str):
            path.symlink_to(source)
            continue
        if target.startswith("share/licenses/") and not source.read_bytes().strip():
            raise ValueError(f"empty notice: {target}")
        shutil.copyfile(source, path)
        path.chmod(0o755 if target in exports or target.startswith("libexec/") else 0o644)
    for path in stage.rglob("*"):
        if path.is_dir():
            path.chmod(0o755)
    return oap.pack(name, version, arch, "store", stage, exports, project["summary"])


def lint(root, project, arch):
    surface = json.loads((root / "interface.json").read_bytes())
    validate(project, arch, surface)
    # Use the guest's actual launcher and icon parser before needing a toolchain.
    with tempfile.TemporaryDirectory() as tmp:
        files = {"bin/" + cmd: Path("app.json") for cmd in project["exports"]}
        try:
            pack(root, project, arch, files, Path(tmp))
        except ValueError as error:
            if "guest rejected launcher" in str(error):
                raise ValueError(f"{error}. Check UTF-8 labels and ICON. Try ICON=app or a PNG in share/icons "
                                 "up to 64x64 pixels and 32 KiB.") from None
            raise


def build(root, sdk, tools, clang, project, out, archives, package):
    arch = sdk["arch"]
    name = project["name"]
    filename = oap.package_filename(name, project["version"])
    inputs = {"name": name, "version": project["version"], "license": project["license"],
              "app_json_sha256": app_sdk.digest(Path("app.json"))}
    if project["system"] == "recipe":
        inputs.update(recipe_sha256=app_sdk.digest(Path("recipe.py")), archives=project["archives"])
    out.mkdir(parents=True, exist_ok=True)
    commands = []
    with tempfile.TemporaryDirectory(dir=out) as tmp:
        temp = Path(tmp)
        # Port databases refer to generated sources, so keep their build directories.
        direct = project["system"] == "sources"
        work = out if direct else Path(tempfile.mkdtemp(dir=out, prefix="port-"))
        driver = app_build.profile(root, sdk, tools, clang, work)
        if direct:
            binary = temp / "program"
            app_build.build(sdk, driver, list(map(Path, project["sources"])), "launcher" in project,
                            temp, binary, minimal_cxx=project.get("minimal_cxx", False),
                            commands=commands, symbols=temp / (name + ".debug"))
            files = {"bin/" + name: binary}
        else:
            files = sdk_port.build(root, sdk, driver, work, project, archives, commands, inputs)
        if package:
            blob = pack(root, project, arch, files, temp / "stage")
            oap.admit_bytes("package", blob)
            record = oap.producer_record(blob, [root, tools, Path.cwd(), out, archives])
            record["app_sdk"] = app_sdk.package_target(sdk)
            record["project"] = inputs
            oap.check_producer(filename, blob, record)
        products = {}
        for cmd in project["exports"]:
            binary = temp / "bin" / cmd
            binary.parent.mkdir(exist_ok=True)
            shutil.copyfile(files["bin/" + cmd], binary)
            binary.chmod(0o755)
            products[binary] = out / "bin" / cmd
            debug = cmd + ".debug"
            products[(temp if direct else work) / debug] = out / "symbols" / debug
        database = temp / "compile_commands.json"
        database.write_bytes(app_sdk.encoded(commands))
        products[database] = out / database.name
        if package:
            app_build.publish(out, filename, blob, record, products)
            print(out / "repo" / filename, record["sha256"])
        else:
            for source, target in products.items():
                target.parent.mkdir(parents=True, exist_ok=True)
                source.replace(target)
