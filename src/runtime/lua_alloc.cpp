// Memory allocator for Lua states.
//
// Lua allocates and frees huge numbers of small blocks (strings, tables,
// closures). On the 360 those would all go through the CRT heap, which takes
// a lock on every call. Each Lua state here gets its own pool instead, without
// locks (a state is only used by one thread at a time) or per-block headers
// (Lua always passes the block's size when freeing). Blocks over 256 bytes use
// the CRT heap.
//
// Small blocks come from 64 KB slabs, each holding one size class (8 to 256
// bytes, in steps of 8), and a class always allocates from its lowest-address
// slab with room. That keeps what is alive packed into as few slabs as
// possible however long the game runs. A pool that reused freed blocks last in,
// first out from anywhere spread a session's objects over its whole peak
// footprint: Balatro walks ~600 objects of ~10 small tables each every frame,
// more than the console's 1 MB L2 holds, and frames got slower the longer the
// game ran (a second run started as slow as the first one ended).
//
// On the console the slabs' regions are in 64 KB pages: a memory miss there
// costs ~200 ns against ~316 ns in newlib's 4 KB pages (measured on hardware
// for the other xSDK ports), and a TLB entry covers 16 times as much of the
// heap that every frame walks. b360_config.lua's B360_LUA_LARGE_PAGES = false
// keeps them in malloc's 4 KB pages, for comparing.
#include "modules.h"
#include "filesystem.h"

#include <stdlib.h>
#include <string.h>
#include <vector>

#ifdef __XSDK__
#include <xsdk/kernel.h>
#endif

// 0: the C library's allocator; 1: the old last-in-first-out pool; 2: slabs.
// 64-bit LuaJIT (host builds only) insists on its own allocator.
#if defined(B360_LUAJIT) && (defined(__x86_64__) || defined(_M_X64) || defined(__aarch64__))
#undef B360_LUA_ALLOC
#define B360_LUA_ALLOC 0
#elif !defined(B360_LUA_ALLOC)
#define B360_LUA_ALLOC 2
#endif

namespace rt {

namespace {

enum { GRAIN = 8, MAX_SMALL = 256, CLASSES = MAX_SMALL / GRAIN };

size_t sizeClass(size_t size) { return (size + GRAIN - 1) / GRAIN; }   // 1..CLASSES

#ifdef __XSDK__
// Read once, before the first Lua state (fs is up by then), as
// l_graphics.cpp reads B360_RENDER_THREAD.
bool largePagesWanted() {
    static int wanted = -1;
    if (wanted < 0) {
        wanted = 1;
        std::string cfg;
        if (fs::read("b360_config.lua", cfg)) {
            size_t at = cfg.find("B360_LUA_LARGE_PAGES");
            if (at != std::string::npos) {
                size_t end = cfg.find_first_of(",\n}", at);
                std::string setting = cfg.substr(at, end == std::string::npos ? std::string::npos : end - at);
                if (setting.find("false") != std::string::npos) wanted = 0;
            }
        }
        plat::log(wanted ? "[lua] heap slabs in 64 KB pages" : "[lua] heap slabs in 4 KB pages (B360_LUA_LARGE_PAGES)");
    }
    return wanted == 1;
}

// A region in 64 KB pages (aligned to them), or NULL.
char* largeRegion(size_t bytes) {
    void* base = NULL;
    uint32_t size = (uint32_t)bytes;
    if (!NT_SUCCESS(NtAllocateVirtualMemory(&base, &size, MEM_RESERVE | MEM_COMMIT | MEM_LARGE_PAGES,
                                            PAGE_READWRITE, 0)))
        return NULL;
    return (char*)base;
}

void freeLargeRegion(void* p) {
    uint32_t size = 0;
    NtFreeVirtualMemory(&p, &size, MEM_RELEASE, 0);
}
#endif

class LifoPool {
public:
    enum { CHUNK = 64 * 1024 };
    size_t trim() { return 0; }

    LifoPool() : bump(NULL), bumpLeft(0) { memset(freeList, 0, sizeof(freeList)); }
    ~LifoPool() {
        for (size_t i = 0; i < chunks.size(); ++i) free(chunks[i]);
    }

    void* allocSmall(size_t c) {
        void* p = freeList[c];
        if (p) {
            freeList[c] = *(void**)p;
            return p;
        }
        size_t bytes = c * GRAIN;
        if (bumpLeft < bytes) {
            // The tail of the old chunk goes to its free lists, not to waste.
            while (bumpLeft >= GRAIN) {
                size_t tc = bumpLeft / GRAIN;
                if (tc > CLASSES) tc = CLASSES;
                freeSmall(bump, tc);
                bump += tc * GRAIN;
                bumpLeft -= tc * GRAIN;
            }
            char* chunk = (char*)malloc(CHUNK);
            if (!chunk) return NULL;
            chunks.push_back(chunk);
            bump = chunk;
            bumpLeft = CHUNK;
        }
        p = bump;
        bump += bytes;
        bumpLeft -= bytes;
        return p;
    }

    void freeSmall(void* p, size_t c) {
        *(void**)p = freeList[c];
        freeList[c] = p;
    }

private:
    void* freeList[CLASSES + 1];
    char* bump;
    size_t bumpLeft;
    std::vector<void*> chunks;
};

// Bytes of slab regions all Lua states hold, for memory reports. Regions stay
// for reuse until trimLuaHeap gives back the empty ones.
size_t g_slabRegionBytes = 0;

class SlabPool {
public:
    enum { SLAB = 64 * 1024, REGION_SLABS = 16 };

    SlabPool() : empty(NULL), regionNext(NULL), regionEnd(NULL) { memset(partial, 0, sizeof(partial)); }
    ~SlabPool() {
        g_slabRegionBytes -= regions.size() * (size_t)REGION_SLABS * SLAB;
        for (size_t i = 0; i < regions.size(); ++i) {
#ifdef __XSDK__
            if (regionLarge[i]) {
                freeLargeRegion(regions[i]);
                continue;
            }
#endif
            free(regions[i]);
        }
    }

    void* allocSmall(size_t c) {
        Slab* s = partial[c];
        if (!s && !(s = takeSlab(c))) return NULL;
        void* p = s->freeList;
        if (p) {
            s->freeList = *(void**)p;
        } else {
            p = s->bump;
            s->bump += c * GRAIN;
        }
        ++s->used;
        if (!s->freeList && s->bump + c * GRAIN > (char*)s + SLAB) unlink(partial[c], s);   // full
        return p;
    }

    void freeSmall(void* p, size_t c) {
        Slab* s = (Slab*)((size_t)p & ~(size_t)(SLAB - 1));
        *(void**)p = s->freeList;
        s->freeList = p;
        --s->used;
        if (!s->listed) {
            insert(partial[c], s);   // was full
        } else if (s->used == 0 && s != partial[c]) {
            // Empty: any class may take it, lowest address first. The class
            // keeps its lowest slab, so one object coming and going doesn't
            // move a slab back and forth.
            unlink(partial[c], s);
            insert(empty, s);
            s->unused = true;
        }
    }

    // Gives back regions whose slabs are all unused, but one kept spare: a
    // burst of garbage (Steamodded in a booster pack) grew the heap to 115 MB
    // on the console, and the regions stayed taken after collection. New
    // objects go to the lowest slabs, so the high regions empty out. Returns
    // the bytes given back.
    size_t trim() {
        size_t freed = 0;
        bool spareKept = false;
        for (size_t i = regions.size(); i-- > 0;) {
            char* base = (char*)(((size_t)regions[i] + SLAB - 1) & ~(size_t)(SLAB - 1));
            char* end = base + (size_t)REGION_SLABS * SLAB;
            if (regionNext >= base && regionNext < end) continue;   // still being carved up
            bool allUnused = true;
            for (int k = 0; k < REGION_SLABS && allUnused; ++k) allUnused = ((Slab*)(base + (size_t)k * SLAB))->unused;
            if (!allUnused) continue;
            if (!spareKept) {
                spareKept = true;
                continue;
            }
            for (int k = 0; k < REGION_SLABS; ++k) unlink(empty, (Slab*)(base + (size_t)k * SLAB));
#ifdef __XSDK__
            if (regionLarge[i]) freeLargeRegion(regions[i]);
            else free(regions[i]);
#else
            free(regions[i]);
#endif
            regions.erase(regions.begin() + i);
            regionLarge.erase(regionLarge.begin() + i);
            g_slabRegionBytes -= (size_t)REGION_SLABS * SLAB;
            freed += (size_t)REGION_SLABS * SLAB;
        }
        return freed;
    }

private:
    struct Slab {
        Slab* prev;
        Slab* next;
        void* freeList;   // freed blocks
        char* bump;       // never handed out from here to the slab's end
        size_t used;      // blocks handed out
        bool listed;      // in a class's partial list or the empty list
        bool unused;      // in the empty list
    };
    enum { HEADER = (sizeof(Slab) + GRAIN - 1) / GRAIN * GRAIN };

    Slab* partial[CLASSES + 1];   // per class, slabs with room, by address
    Slab* empty;                  // unused slabs, by address
    char* regionNext;
    char* regionEnd;
    std::vector<void*> regions;
    std::vector<bool> regionLarge;   // in 64 KB pages, not from malloc

    // Lists stay sorted by address, so their head is the lowest slab.
    static void insert(Slab*& head, Slab* s) {
        Slab* prev = NULL;
        Slab* next = head;
        while (next && next < s) {
            prev = next;
            next = next->next;
        }
        s->prev = prev;
        s->next = next;
        if (next) next->prev = s;
        if (prev) prev->next = s;
        else head = s;
        s->listed = true;
    }

    static void unlink(Slab*& head, Slab* s) {
        if (s->prev) s->prev->next = s->next;
        else head = s->next;
        if (s->next) s->next->prev = s->prev;
        s->prev = s->next = NULL;
        s->listed = false;
    }

    Slab* takeSlab(size_t c) {
        Slab* s = empty;
        if (s) {
            unlink(empty, s);
        } else {
            if (regionNext == regionEnd) {
                // Slabs are aligned to their size, so a block's slab is its
                // address rounded down.
                char* raw = NULL;
                bool large = false;
#ifdef __XSDK__
                if (largePagesWanted()) {
                    raw = largeRegion((size_t)REGION_SLABS * SLAB);
                    large = raw != NULL;
                    static bool logged = false;
                    if (!large && !logged) {
                        logged = true;
                        plat::log("[lua] no 64 KB pages for a heap region: malloc's 4 KB pages instead");
                    }
                }
#endif
                if (!raw) raw = (char*)malloc((size_t)REGION_SLABS * SLAB + SLAB);
                if (!raw) return NULL;
                regions.push_back(raw);
                g_slabRegionBytes += (size_t)REGION_SLABS * SLAB;
                regionLarge.push_back(large);
                regionNext = (char*)(((size_t)raw + SLAB - 1) & ~(size_t)(SLAB - 1));
                regionEnd = regionNext + (size_t)REGION_SLABS * SLAB;
            }
            s = (Slab*)regionNext;
            regionNext += SLAB;
        }
        s->freeList = NULL;
        s->bump = (char*)s + HEADER;
        s->used = 0;
        s->unused = false;
        insert(partial[c], s);
        return s;
    }
};

#if B360_LUA_ALLOC == 1
typedef LifoPool LuaPool;
#else
typedef SlabPool LuaPool;
#endif

void* poolAlloc(void* ud, void* ptr, size_t osize, size_t nsize) {
    LuaPool* pool = (LuaPool*)ud;
    if (nsize == 0) {
        if (ptr) {
            if (osize <= MAX_SMALL) pool->freeSmall(ptr, sizeClass(osize));
            else free(ptr);
        }
        return NULL;
    }
    if (!ptr) return nsize <= MAX_SMALL ? pool->allocSmall(sizeClass(nsize)) : malloc(nsize);
    if (osize > MAX_SMALL && nsize > MAX_SMALL) return realloc(ptr, nsize);
    if (osize <= MAX_SMALL && nsize <= MAX_SMALL && sizeClass(osize) == sizeClass(nsize)) return ptr;
    void* n = nsize <= MAX_SMALL ? pool->allocSmall(sizeClass(nsize)) : malloc(nsize);
    if (!n) return NULL;   // Lua keeps the old block
    memcpy(n, ptr, osize < nsize ? osize : nsize);
    if (osize <= MAX_SMALL) pool->freeSmall(ptr, sizeClass(osize));
    else free(ptr);
    return n;
}

#if B360_LUA_ALLOC
int panic(lua_State* L) {
    plat::log("PANIC: unprotected error in call to Lua API (%s)", lua_tostring(L, -1));
    return 0;
}
#endif

}  // namespace

lua_State* newRawLuaState() {
#if !B360_LUA_ALLOC
    return luaL_newstate();
#else
    LuaPool* pool = new LuaPool;
    lua_State* L = lua_newstate(poolAlloc, pool);
    if (!L) {
        delete pool;
        return luaL_newstate();
    }
    lua_atpanic(L, panic);
    return L;
#endif
}

size_t luaSlabBytes() { return g_slabRegionBytes; }

size_t trimLuaHeap(lua_State* L) {
#if B360_LUA_ALLOC
    void* ud = NULL;
    if (lua_getallocf(L, &ud) == poolAlloc) return ((LuaPool*)ud)->trim();
#else
    (void)L;
#endif
    return 0;
}

void closeLuaState(lua_State* L) {
    void* ud = NULL;
    lua_Alloc f = lua_getallocf(L, &ud);
    lua_close(L);
    if (f == poolAlloc) delete (LuaPool*)ud;
}

}  // namespace rt
