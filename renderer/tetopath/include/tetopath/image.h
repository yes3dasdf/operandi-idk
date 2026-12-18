// tetopath — image intake for TexImage (Phase 3 addendum).
//
// Decodes a small, explicit format set into a backend-neutral RGBA float
// table. The values are stored as authored (0..1, no color-space transform);
// the texture node's `colorSpace` channel decides sRGB vs linear at sampling
// time, so the same image can be reused for albedo and data channels.
#pragma once
#include <string>
#include <vector>

namespace tetopath {

struct PlanImage {
  int width = 0;
  int height = 0;
  // 1 for every 2D image. Only `load_volume` (`.tvox`) sets depth > 1; a
  // volume is never accepted by the 2D `load_image` dispatch.
  int depth = 1;
  // Source channel count before the RGBA expansion (1 gray, 3 RGB, 4 RGBA).
  // The decoded `rgba` table is always four channels, but OSL's
  // `gettextureinfo(..., "channels", n)` reports the authored width, so the
  // loaders retain it rather than guessing from the expanded table.
  int channels = 4;
  std::vector<float> rgba;  // width * height * depth * 4, top-left origin
  // The authored path this image was loaded from (empty for images built in
  // code). The plan loader dedupes by it, so an image loaded early for the
  // displacement bake is reused — not decoded twice — by the full load.
  std::string path;
};

// Dispatch by extension: `.tga` (uncompressed or RLE true-color/gray), `.png`,
// `.jpg`/`.jpeg`, `.ppm` (P3/P6) and Radiance `.hdr` (RGBE, flat or RLE).
// Unsupported extensions fail loudly. `.hdr` is the environment-map path for
// the lighting lab; decoded values are linear radiance and are not clamped
// to 1. This entry point is 2D-only; `.tvox` is refused here and must go
// through `load_volume`.
bool load_image(const std::string& path, PlanImage* out, std::string* err);

// 3D volume intake for OSL `texture3d` (docs/design/13 §2, docs/design/29
// §5.5). The `.tvox` format is a small, explicit little-endian container:
//
//   "TETOPATH-VOX 1\n"
//   "<width> <height> <depth> <channels>\n"
//   width*height*depth texels, z-slice-major (z, then y, then x), each texel
//   `channels` little-endian float32 values.
//
// `channels` is 1 (gray), 3 (RGB) or 4 (RGBA). Values are stored as authored
// (linear); a 1- or 3-channel texel gains opaque alpha in the RGBA table.
// `depth` must be greater than 1: a one-slice volume is a 2D image.
bool load_volume(const std::string& path, PlanImage* out, std::string* err);

// True when the path uses the `.tvox` volume extension (case-insensitive).
// Plan layers route volumes to `load_volume` and every 2D path to
// `load_image`.
bool is_volume_image(const std::string& path);

bool load_tga(const std::string& path, PlanImage* out, std::string* err);
bool load_png(const std::string& path, PlanImage* out, std::string* err);

// Writes a tightly packed 8-bit RGB image (`w*h*3`) as a PNG. Used by the live
// sidecar's snapshot path for the display-referred output; the loader above
// reads it back. The encoder is self-contained (stored deflate blocks), so the
// headless sidecar has no zlib dependency.
bool write_png(const std::string& path, int w, int h,
               const unsigned char* rgb, std::string* err);

// Writes a tightly packed 8-bit RGB image (`w*h*3`) as a binary P6 PPM. The
// loader above reads it back; this is the portable, dependency-free output
// used by parity helpers and headless comparisons.
bool write_ppm(const std::string& path, int w, int h,
               const unsigned char* rgb, std::string* err);

bool load_jpeg(const std::string& path, PlanImage* out, std::string* err);
bool load_ppm(const std::string& path, PlanImage* out, std::string* err);
bool load_hdr(const std::string& path, PlanImage* out, std::string* err);

}  // namespace tetopath
