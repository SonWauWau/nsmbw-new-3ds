// dol_image.h - load a Wii DOL (+ prelinked RELs) into XenonRecomp's Image.
#pragma once
#include <image.h>
#include <string>

bool  IsDolPath(const std::string& path);
Image DolLoadImage(const uint8_t* data, size_t size);
// Maps the code/data sections listed in rel_prelink's modules.toml. Returns false and prints on error.
bool  DolAddPrelinkedModules(Image& image, const std::string& modulesTomlPath);
