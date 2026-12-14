// LÖVE's Data objects that mods pass around: FileData (a file's bytes and
// name), ImageData (decoded RGBA8 pixels) and Decoder (a sound file to
// decode). Balatro itself only ever passes file names; Steamodded reads mod
// assets with nativefs and hands the bytes to newImage, newFont and
// newSource, and sends sounds to the sound thread over a channel.
#ifndef B360_DATA_OBJECTS_H
#define B360_DATA_OBJECTS_H

#include "luax.h"

#include <string>
#include <vector>

namespace rt {

class FileData : public Object {
public:
    std::vector<u8> bytes;
    std::string name;
};

// Steamodded keeps every mod atlas's ImageData after making its Image: 69 MB
// of pixels for Lost Edition's 2x atlases, beside the textures. An ImageData
// decoded from a file and never changed keeps the file's bytes, lets its
// pixels go once an Image is made from it, and decodes them again if
// anything asks for them later.
class ImageData : public Object {
public:
    ImageData() : w(0), h(0), changed(false) {}
    int w, h;
    std::vector<u8> px;   // RGBA8, rows top to bottom; empty while compacted
    std::vector<u8> source;   // the image file it was decoded from, if any
    std::string sourceName;
    bool changed;   // pixels written since decoding: px is the only copy

    // The pixels, decoded again if compact() let them go. False if that fails.
    bool pixels();
    // Lets the pixels go if the source file still holds them.
    void compact();
};

class Decoder : public Object {
public:
    Ref<FileData> file;
};

// Registers Data, FileData, ImageData and Decoder in a Lua state.
void registerDataTypes(lua_State* L);

// The bytes and name of a FileData, or of a Decoder's file. False if idx
// holds neither.
bool toFileBytes(lua_State* L, int idx, const std::vector<u8>*& bytes, std::string& name,
                 FileData** owner = NULL);

// Decodes an image file to a new ImageData (NULL and err on failure).
ImageData* decodeImage(const std::vector<u8>& bytes, const std::string& name, std::string& err);

// love.filesystem.newFileData, love.image.newImageData, love.sound.newDecoder.
int w_newFileData(lua_State* L);
int w_newImageData(lua_State* L);
int w_newDecoder(lua_State* L);

}  // namespace rt

#endif
