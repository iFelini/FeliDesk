// PNG encoding/decoding through the Windows Imaging Component.
#pragma once
#include "core/util.h"

namespace fd {

struct Bitmap {
    int width = 0;
    int height = 0;
    Bytes bgra;  // top-down rows, width * 4 bytes each
};

Bytes encodePng(const Bitmap& image);                 // empty on failure
std::optional<Bitmap> decodePng(const Bytes& data);   // rejects images larger than 64 MP
bool savePng(const Bitmap& image, const fs::path& file);

}  // namespace fd
