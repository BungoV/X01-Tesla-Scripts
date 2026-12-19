set_xmakever("3.0.0")

local commonlibf4_dir = os.getenv("COMMONLIBF4_DIR") or "lib/commonlibf4"
includes(commonlibf4_dir)

set_project("X01TeslaScripts")
set_languages("c++23")
set_encodings("utf-8")
add_rules("mode.debug", "mode.releasedbg")

target("PowerArmorFrameModding", function()
    set_kind("shared")
    set_version("2.1.0")
    add_deps("commonlibf4")
    add_files("PowerArmorFrameModding/main.cpp")
    set_pcxxheader(path.join(commonlibf4_dir, "include/F4SE/Impl/PCH.h"))
    add_shflags("/PDBALTPATH:PowerArmorFrameModding.pdb", { force = true })
end)

target("AegisShield", function()
    set_kind("shared")
    set_version("1.3.0")
    add_deps("commonlibf4")
    add_includedirs("AegisShield")
    add_headerfiles("AegisShield/aegis_engine.h")
    add_files("AegisShield/main.cpp")
    set_pcxxheader(path.join(commonlibf4_dir, "include/F4SE/Impl/PCH.h"))
    add_shflags("/PDBALTPATH:AegisShield.pdb", { force = true })
end)
