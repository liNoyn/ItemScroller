add_rules("mode.debug", "mode.release")

add_repositories("levimc-repo https://github.com/LiteLDev/xmake-repo.git")

-- LeviLamina client build (Minecraft Bedrock 1.26.60, Windows x64 client)
option("levilamina")
    set_default("26.60.8")
    set_showmenu(true)
    set_description("LeviLamina version to build against")
option_end()

option("target_type")
    set_default("client")
    set_showmenu(true)
    set_values("client")
option_end()

add_requires("levilamina " .. (get_config("levilamina") or "26.60.8"), {configs = {target_type = "client"}})
add_requires("levibuildscript")

if not has_config("vs_runtime") then
    set_runtimes("MD")
end

local mod_version = "0.13.0"

target("ItemScroller")
    add_shflags("/PDBALTPATH:%_PDB%", {force = true}) -- keeps the path of the build folder out of the DLL
    add_rules("@levibuildscript/linkrule")
    add_rules("@levibuildscript/modpacker", {modVersion = mod_version, modPlatform = "client"})
    set_kind("shared")
    set_languages("c++20")
    set_symbols("debug")
    set_toolchains("clang-cl")
    set_exceptions("none") -- avoid conflicts with /EHa
    add_defines("NOMINMAX", "UNICODE", "_HAS_CXX23=1")
    add_cxflags("/EHa", "/utf-8", "/W4", "/w44265", "/w44289", "/w44296", "/w45263", "/w44738", "/w45204")
    add_cxflags(
        "/EHs",
        "-Wno-microsoft-cast",
        "-Wno-invalid-offsetof",
        "-Wno-c++2b-extensions",
        "-Wno-microsoft-include",
        "-Wno-overloaded-virtual",
        "-Wno-ignored-qualifiers",
        "-Wno-missing-field-initializers",
        "-Wno-potentially-evaluated-expression",
        "-Wno-pragma-system-header-outside-header",
        {tools = {"clang_cl"}}
    )
    add_syslinks("user32", "gdi32", "ole32", "windowscodecs")
    add_packages("levilamina")
    add_includedirs("src", "third_party")
    add_defines('ITEMSCROLLER_VERSION="' .. mod_version .. '"')
    add_headerfiles("src/**.h")
    add_files("src/**.cpp")
    after_build(function (target)
        -- ModMenu descriptor: lets ModMenu edit config/config.json in game
        local outdir = path.join(os.projectdir(), "bin", target:name())
        os.mkdir(outdir)
        os.cp(path.join(os.projectdir(), "modmenu.json"), outdir)
        os.cp(path.join(os.projectdir(), "assets", "icon.png"), outdir)
        os.mkdir(path.join(outdir, "licenses"))
        os.cp(path.join(os.projectdir(), "third_party", "harness", "LICENSE"), path.join(outdir, "licenses", "Harness-MIT.txt"))
        os.mkdir(path.join(outdir, "lang"))
        os.cp(path.join(os.projectdir(), "assets", "lang", "*"), path.join(outdir, "lang"))
        -- the icons of Java's screen (malilib's, LGPL-3.0) with their credit
        os.mkdir(path.join(outdir, "gui"))
        os.cp(path.join(os.projectdir(), "assets", "gui", "*"), path.join(outdir, "gui"))
    end)
