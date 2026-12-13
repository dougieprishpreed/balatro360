// Lovely: Balatro's mod injector (github.com/ethangreen-dev/lovely-injector,
// 0.10.0), rebuilt for Balatro360.
//
// On the PC, Lovely is a DLL that hooks luaL_loadbuffer: every Lua chunk the
// game loads (its own files through love.filesystem, mods' files through
// load()) passes through it, and the patches in the mods' lovely.toml and
// lovely/*.toml files are applied to the source first. Steamodded and most
// Balatro mods need it. Here the runtime calls loadBuffer() wherever it loads
// Lua, and load()/loadstring() are wrapped, so the same chunks pass through
// the same patches: pattern, regex, copy and module patches, {{lovely:var}}
// variables, the `lovely` Lua module (mod_dir, version, set_var/get_var/
// remove_var, apply_patches, reload_patches), Mods/lovely/blacklist.txt and
// .lovelyignore. Mods in .zip files are not read yet.
//
// The Mods folder: game:\Mods\ beside default.xex on the console (Lovely's
// %AppData%\Balatro\Mods on the PC); B360_MODS_DIR, else <save dir>/Mods, on
// host builds. No Mods folder, or B360_MODS = false in b360_config.lua: the
// game runs as before, with no patching at all.
#ifndef B360_LOVELY_H
#define B360_LOVELY_H

#include "luax.h"

#include <string>

namespace rt {
namespace lovely {

// Reads the patches (once, before the first Lua state).
void init();
bool active();
std::string modsDir();

// luaL_loadbuffer with Lovely's patches for `name` applied.
int loadBuffer(lua_State* L, const char* buf, size_t size, const char* name);

// Puts Lovely into a new Lua state: load() and loadstring() patch the chunks
// they load, as with Lovely's hook. Always adds package.preload.b360_nfs
// (native file access for nativefs.lua and common.lua's io library).
void open(lua_State* L);

}  // namespace lovely
}  // namespace rt

#endif
