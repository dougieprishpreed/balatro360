// FileData, ImageData and Decoder (data_objects.h).
#include "data_objects.h"
#include "filesystem.h"

#include "stb_image.h"

#include <string.h>

namespace rt {

namespace {

// ------------------------------------------------------------------ Data
// Data:getString() etc. on any of the three.
bool dataBytes(lua_State* L, int idx, const u8*& p, size_t& n) {
    if (FileData* f = (FileData*)luax_toobject(L, idx, "FileData")) {
        p = f->bytes.empty() ? NULL : &f->bytes[0];
        n = f->bytes.size();
        return true;
    }
    if (ImageData* d = (ImageData*)luax_toobject(L, idx, "ImageData")) {
        if (!d->pixels()) luaL_error(L, "Could not decode image %s again", d->sourceName.c_str());
        p = d->px.empty() ? NULL : &d->px[0];
        n = d->px.size();
        return true;
    }
    return false;
}

int d_getString(lua_State* L) {
    const u8* p = NULL;
    size_t n = 0;
    if (!dataBytes(L, 1, p, n)) return luaL_error(L, "bad argument #1 (Data expected)");
    lua_pushlstring(L, p ? (const char*)p : "", n);
    return 1;
}

int d_getSize(lua_State* L) {
    const u8* p = NULL;
    size_t n = 0;
    if (!dataBytes(L, 1, p, n)) return luaL_error(L, "bad argument #1 (Data expected)");
    lua_pushnumber(L, (lua_Number)n);
    return 1;
}

int d_nil(lua_State* L) {
    lua_pushnil(L);
    return 1;
}

const luaL_Reg kDataMethods[] = {
    {"getString", d_getString}, {"getSize", d_getSize}, {"getPointer", d_nil}, {"getFFIPointer", d_nil},
    {NULL, NULL}};

// -------------------------------------------------------------- FileData
FileData* checkFileData(lua_State* L, int idx) { return (FileData*)luax_checkobject(L, idx, "FileData"); }

int fd_getFilename(lua_State* L) {
    lua_pushstring(L, checkFileData(L, 1)->name.c_str());
    return 1;
}

int fd_getExtension(lua_State* L) {
    const std::string& n = checkFileData(L, 1)->name;
    size_t dot = n.rfind('.');
    size_t slash = n.find_last_of("/\\");
    if (dot == std::string::npos || (slash != std::string::npos && dot < slash)) lua_pushstring(L, "");
    else lua_pushstring(L, n.c_str() + dot + 1);
    return 1;
}

int fd_clone(lua_State* L) {
    FileData* src = checkFileData(L, 1);
    FileData* f = new FileData;
    f->bytes = src->bytes;
    f->name = src->name;
    luax_pushobject(L, "FileData", f);
    f->release();
    return 1;
}

const luaL_Reg kFileDataMethods[] = {
    {"getFilename", fd_getFilename}, {"getExtension", fd_getExtension}, {"clone", fd_clone}, {NULL, NULL}};

// ------------------------------------------------------------- ImageData
ImageData* checkImageData(lua_State* L, int idx) { return (ImageData*)luax_checkobject(L, idx, "ImageData"); }

// An ImageData whose pixels are about to be read (write: or changed).
ImageData* checkPixels(lua_State* L, int idx, bool write) {
    ImageData* d = checkImageData(L, idx);
    if (!d->pixels()) luaL_error(L, "Could not decode image %s again", d->sourceName.c_str());
    if (write) d->changed = true;
    return d;
}

int id_getWidth(lua_State* L) {
    lua_pushnumber(L, checkImageData(L, 1)->w);
    return 1;
}

int id_getHeight(lua_State* L) {
    lua_pushnumber(L, checkImageData(L, 1)->h);
    return 1;
}

int id_getDimensions(lua_State* L) {
    ImageData* d = checkImageData(L, 1);
    lua_pushnumber(L, d->w);
    lua_pushnumber(L, d->h);
    return 2;
}

int id_getFormat(lua_State* L) {
    checkImageData(L, 1);
    lua_pushstring(L, "rgba8");
    return 1;
}

u8* pixelAt(lua_State* L, ImageData* d, int xi, int yi) {
    int x = (int)luaL_checknumber(L, xi), y = (int)luaL_checknumber(L, yi);
    if (x < 0 || y < 0 || x >= d->w || y >= d->h) {
        luaL_error(L, "Attempt to access out-of-range pixel!");
        return NULL;
    }
    return &d->px[((size_t)y * d->w + x) * 4];
}

int id_getPixel(lua_State* L) {
    ImageData* d = checkPixels(L, 1, false);
    const u8* p = pixelAt(L, d, 2, 3);
    for (int c = 0; c < 4; ++c) lua_pushnumber(L, p[c] / 255.0);
    return 4;
}

u8 toByte(double v) {
    if (v <= 0) return 0;
    if (v >= 1) return 255;
    return (u8)(v * 255.0 + 0.5);
}

int id_setPixel(lua_State* L) {
    ImageData* d = checkPixels(L, 1, true);
    u8* p = pixelAt(L, d, 2, 3);
    if (lua_istable(L, 4)) {
        for (int c = 0; c < 4; ++c) p[c] = toByte(luax_numberindex(L, 4, c + 1, 1.0));
    } else {
        for (int c = 0; c < 4; ++c) p[c] = toByte(luaL_optnumber(L, 4 + c, 1.0));
    }
    return 0;
}

// mapPixel(fn [, x, y, w, h]): fn(x, y, r, g, b, a) -> r, g, b, a
int id_mapPixel(lua_State* L) {
    ImageData* d = checkPixels(L, 1, true);
    luaL_checktype(L, 2, LUA_TFUNCTION);
    int x0 = (int)luaL_optnumber(L, 3, 0), y0 = (int)luaL_optnumber(L, 4, 0);
    int w = (int)luaL_optnumber(L, 5, d->w), h = (int)luaL_optnumber(L, 6, d->h);
    if (x0 < 0 || y0 < 0 || w < 0 || h < 0 || x0 + w > d->w || y0 + h > d->h)
        return luaL_error(L, "Invalid rectangle dimensions.");
    for (int y = y0; y < y0 + h; ++y) {
        for (int x = x0; x < x0 + w; ++x) {
            u8* p = &d->px[((size_t)y * d->w + x) * 4];
            lua_pushvalue(L, 2);
            lua_pushnumber(L, x);
            lua_pushnumber(L, y);
            for (int c = 0; c < 4; ++c) lua_pushnumber(L, p[c] / 255.0);
            lua_call(L, 6, 4);
            for (int c = 0; c < 4; ++c) p[c] = toByte(luaL_optnumber(L, -4 + c, c == 3 ? 1.0 : 0.0));
            lua_pop(L, 4);
        }
    }
    return 0;
}

// paste(source, dx, dy [, sx, sy, sw, sh])
int id_paste(lua_State* L) {
    ImageData* d = checkPixels(L, 1, true);
    ImageData* s = checkPixels(L, 2, false);
    int dx = (int)luaL_checknumber(L, 3), dy = (int)luaL_checknumber(L, 4);
    int sx = (int)luaL_optnumber(L, 5, 0), sy = (int)luaL_optnumber(L, 6, 0);
    int sw = (int)luaL_optnumber(L, 7, s->w), sh = (int)luaL_optnumber(L, 8, s->h);
    for (int y = 0; y < sh; ++y) {
        int ty = dy + y, fy = sy + y;
        if (ty < 0 || ty >= d->h || fy < 0 || fy >= s->h) continue;
        for (int x = 0; x < sw; ++x) {
            int tx = dx + x, fx = sx + x;
            if (tx < 0 || tx >= d->w || fx < 0 || fx >= s->w) continue;
            memcpy(&d->px[((size_t)ty * d->w + tx) * 4], &s->px[((size_t)fy * s->w + fx) * 4], 4);
        }
    }
    return 0;
}

const luaL_Reg kImageDataMethods[] = {
    {"getWidth", id_getWidth}, {"getHeight", id_getHeight}, {"getDimensions", id_getDimensions},
    {"getFormat", id_getFormat}, {"getPixel", id_getPixel}, {"setPixel", id_setPixel},
    {"mapPixel", id_mapPixel}, {"paste", id_paste}, {NULL, NULL}};

const luaL_Reg kDecoderMethods[] = {{NULL, NULL}};

}  // namespace

bool ImageData::pixels() {
    if (!px.empty() || source.empty()) return true;
    int dw = 0, dh = 0, comp = 0;
    u8* p = stbi_load_from_memory(&source[0], (int)source.size(), &dw, &dh, &comp, 4);
    if (!p) return false;
    if (dw == w && dh == h) px.assign(p, p + (size_t)w * h * 4);
    stbi_image_free(p);
    return !px.empty();
}

void ImageData::compact() {
    if (changed || source.empty()) return;
    std::vector<u8>().swap(px);
}

void registerDataTypes(lua_State* L) {
    TypeDef data = {"Data", NULL, kDataMethods};
    TypeDef fileData = {"FileData", "Data", kFileDataMethods};
    TypeDef imageData = {"ImageData", "Data", kImageDataMethods};
    TypeDef decoder = {"Decoder", NULL, kDecoderMethods};
    luax_registertype(L, data);
    luax_registertype(L, fileData);
    luax_registertype(L, imageData);
    luax_registertype(L, decoder);
}

bool toFileBytes(lua_State* L, int idx, const std::vector<u8>*& bytes, std::string& name, FileData** owner) {
    if (FileData* f = (FileData*)luax_toobject(L, idx, "FileData")) {
        bytes = &f->bytes;
        name = f->name;
        if (owner) *owner = f;
        return true;
    }
    if (Decoder* d = (Decoder*)luax_toobject(L, idx, "Decoder")) {
        if (!d->file.get()) return false;
        bytes = &d->file->bytes;
        name = d->file->name;
        if (owner) *owner = d->file.get();
        return true;
    }
    return false;
}

ImageData* decodeImage(const std::vector<u8>& bytes, const std::string& name, std::string& err) {
    int w = 0, h = 0, comp = 0;
    u8* pixels = bytes.empty() ? NULL : stbi_load_from_memory(&bytes[0], (int)bytes.size(), &w, &h, &comp, 4);
    if (!pixels) {
        err = "Could not decode image " + name + ": " + (stbi_failure_reason() ? stbi_failure_reason() : "?");
        return NULL;
    }
    ImageData* d = new ImageData;
    d->w = w;
    d->h = h;
    d->px.assign(pixels, pixels + (size_t)w * h * 4);
    stbi_image_free(pixels);
    d->source = bytes;
    d->sourceName = name;
    return d;
}

// newFileData(contents, name) or newFileData(path)
int w_newFileData(lua_State* L) {
    FileData* f = new FileData;
    if (lua_gettop(L) == 1) {
        std::string path = luax_checkstring(L, 1);
        if (!fs::read(path, f->bytes)) {
            f->release();
            return luaL_error(L, "Could not open file %s. Does not exist.", path.c_str());
        }
        f->name = path;
    } else {
        size_t len = 0;
        const char* s = NULL;
        const std::vector<u8>* other = NULL;
        std::string otherName;
        if (toFileBytes(L, 1, other, otherName)) {
            f->bytes = *other;
        } else {
            s = luaL_checklstring(L, 1, &len);
            f->bytes.assign((const u8*)s, (const u8*)s + len);
        }
        f->name = luax_checkstring(L, 2);
    }
    luax_pushobject(L, "FileData", f);
    f->release();
    return 1;
}

// newImageData(w, h) / (FileData) / (path)
int w_newImageData(lua_State* L) {
    ImageData* d = NULL;
    if (lua_isnumber(L, 1)) {
        int w = (int)luaL_checknumber(L, 1), h = (int)luaL_checknumber(L, 2);
        if (w <= 0 || h <= 0) return luaL_error(L, "Invalid image size.");
        d = new ImageData;
        d->w = w;
        d->h = h;
        d->px.assign((size_t)w * h * 4, 0);
    } else {
        const std::vector<u8>* bytes = NULL;
        std::string name, err;
        std::vector<u8> file;
        if (!toFileBytes(L, 1, bytes, name)) {
            name = luax_checkstring(L, 1);
            if (!fs::read(name, file)) return luaL_error(L, "Could not open file %s. Does not exist.", name.c_str());
            bytes = &file;
        }
        d = decodeImage(*bytes, name, err);
        if (!d) return luaL_error(L, "%s", err.c_str());
    }
    luax_pushobject(L, "ImageData", d);
    d->release();
    return 1;
}

// newDecoder(FileData | path [, buffersize])
int w_newDecoder(lua_State* L) {
    Decoder* d = new Decoder;
    if (FileData* f = (FileData*)luax_toobject(L, 1, "FileData")) {
        d->file = f;
    } else {
        std::string path = luax_checkstring(L, 1);
        FileData* f2 = new FileData;
        f2->name = path;
        if (!fs::read(path, f2->bytes)) {
            f2->release();
            d->release();
            return luaL_error(L, "Could not open file %s. Does not exist.", path.c_str());
        }
        d->file = f2;
        f2->release();
    }
    luax_pushobject(L, "Decoder", d);
    d->release();
    return 1;
}

}  // namespace rt
