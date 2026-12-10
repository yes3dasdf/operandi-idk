// tetopath — minimal uncompressed scanline OpenEXR writer (Phase 4b).
//
// Data passes are linear float data; 8-bit TGA would be dishonest. This writer
// emits the smallest valid scanline EXR: float channels, no compression, one
// part. It is deliberately not a general EXR library.
#pragma once
#include <string>
#include <vector>

namespace tetopath {

// Interleaved linear RGB (w*h*3) → B, G, R float channels.
bool write_exr_rgb(const std::string& path, int w, int h,
                   const std::vector<float>& rgb, std::string* err);

// One float channel (e.g. "Z" for depth, "material" for the categorical id).
bool write_exr_scalar(const std::string& path, int w, int h,
                      const std::vector<float>& values,
                      const std::string& channel, std::string* err);

}  // namespace tetopath
