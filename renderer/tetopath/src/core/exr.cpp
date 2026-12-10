// tetopath — minimal uncompressed scanline OpenEXR writer.
//
// File shape (OpenEXR 2.0 scanline, little-endian):
//   magic, version, attributes, 0, scanline offset table, scanline chunks.
// Channel data is channel-major per scanline, in channel-name order.
#include "tetopath/exr.h"

#include <cstdint>
#include <cstdio>
#include <cstring>

namespace tetopath {
namespace {

void put8(std::vector<unsigned char>* b, unsigned v) {
  b->push_back(static_cast<unsigned char>(v & 0xFF));
}
void put32(std::vector<unsigned char>* b, uint32_t v) {
  for (int i = 0; i < 4; ++i) b->push_back(static_cast<unsigned char>((v >> (8 * i)) & 0xFF));
}
void put64(std::vector<unsigned char>* b, uint64_t v) {
  for (int i = 0; i < 8; ++i) b->push_back(static_cast<unsigned char>((v >> (8 * i)) & 0xFF));
}
void put_f32(std::vector<unsigned char>* b, float v) {
  uint32_t u;
  std::memcpy(&u, &v, 4);
  put32(b, u);
}
void put_name(std::vector<unsigned char>* b, const std::string& s) {
  b->insert(b->end(), s.begin(), s.end());
  b->push_back(0);
}

void attr(std::vector<unsigned char>* h, const std::string& name,
          const std::string& type, const std::vector<unsigned char>& data) {
  put_name(h, name);
  put_name(h, type);
  put32(h, static_cast<uint32_t>(data.size()));
  h->insert(h->end(), data.begin(), data.end());
}

void attr_i32(std::vector<unsigned char>* h, const std::string& name, int32_t v) {
  std::vector<unsigned char> d;
  put32(&d, static_cast<uint32_t>(v));
  attr(h, name, "int", d);
}
void attr_float(std::vector<unsigned char>* h, const std::string& name, float v) {
  std::vector<unsigned char> d;
  put_f32(&d, v);
  attr(h, name, "float", d);
}
void attr_v2f(std::vector<unsigned char>* h, const std::string& name, float x, float y) {
  std::vector<unsigned char> d;
  put_f32(&d, x);
  put_f32(&d, y);
  attr(h, name, "v2f", d);
}
void attr_box2i(std::vector<unsigned char>* h, const std::string& name,
                int x0, int y0, int x1, int y1) {
  std::vector<unsigned char> d;
  put32(&d, static_cast<uint32_t>(x0));
  put32(&d, static_cast<uint32_t>(y0));
  put32(&d, static_cast<uint32_t>(x1));
  put32(&d, static_cast<uint32_t>(y1));
  attr(h, name, "box2i", d);
}

struct Channel {
  std::string name;
  bool rgb_component = false;  // true → R/G/B interleaved source
  int rgb_index = 0;
};

std::vector<unsigned char> header(int w, int h, const std::vector<Channel>& channels) {
  std::vector<unsigned char> out;
  // magic + version (scanline, no flags)
  put32(&out, 20000630u);
  put32(&out, 2u);

  std::vector<unsigned char> chlist;
  for (const auto& c : channels) {
    put_name(&chlist, c.name);
    put32(&chlist, 2);  // FLOAT
    put8(&chlist, 0);   // pLinear
    put8(&chlist, 0);
    put8(&chlist, 0);
    put8(&chlist, 0);
    put32(&chlist, 1);  // xSampling
    put32(&chlist, 1);  // ySampling
  }
  chlist.push_back(0);  // end of channel list
  attr(&out, "channels", "chlist", chlist);

  std::vector<unsigned char> compression;
  put8(&compression, 0);  // NO_COMPRESSION
  attr(&out, "compression", "compression", compression);

  attr_box2i(&out, "dataWindow", 0, 0, w - 1, h - 1);
  attr_box2i(&out, "displayWindow", 0, 0, w - 1, h - 1);

  std::vector<unsigned char> line_order;
  put8(&line_order, 0);  // INCREASING_Y
  attr(&out, "lineOrder", "lineOrder", line_order);

  attr_float(&out, "pixelAspectRatio", 1.0f);
  attr_v2f(&out, "screenWindowCenter", 0.0f, 0.0f);
  attr_float(&out, "screenWindowWidth", 1.0f);

  out.push_back(0);  // end of header
  return out;
}

bool write_channels(const std::string& path, int w, int h,
                    const std::vector<Channel>& channels,
                    const std::vector<float>& src, bool rgb, std::string* err) {
  if (w <= 0 || h <= 0) {
    if (err) *err = "EXR: bad dimensions";
    return false;
  }
  if (channels.empty()) {
    if (err) *err = "EXR: no channels";
    return false;
  }
  const size_t need = size_t(w) * size_t(h) * (rgb ? 3u : 1u);
  if (src.size() < need) {
    if (err) *err = rgb ? "EXR: RGB plane smaller than w*h*3"
                        : "EXR: scalar plane smaller than w*h";
    return false;
  }

  std::vector<unsigned char> hdr = header(w, h, channels);
  const size_t row_bytes = size_t(w) * 4u * channels.size();
  const size_t table_bytes = size_t(h) * 8u;
  const size_t data_start = hdr.size() + table_bytes;

  FILE* f = std::fopen(path.c_str(), "wb");
  if (!f) {
    if (err) *err = "EXR: cannot open " + path;
    return false;
  }

  std::fwrite(hdr.data(), 1, hdr.size(), f);
  for (int y = 0; y < h; ++y) {
    uint64_t off = data_start + size_t(y) * (8u + row_bytes);
    std::vector<unsigned char> ob;
    put64(&ob, off);
    std::fwrite(ob.data(), 1, ob.size(), f);
  }

  for (int y = 0; y < h; ++y) {
    std::vector<unsigned char> chunk;
    put32(&chunk, static_cast<uint32_t>(y));
    put32(&chunk, static_cast<uint32_t>(row_bytes));
    for (const auto& c : channels) {
      for (int x = 0; x < w; ++x) {
        float v = 0.0f;
        if (rgb) {
          const size_t i = (size_t(y) * size_t(w) + size_t(x)) * 3u + size_t(c.rgb_index);
          v = src[i];
        } else {
          const size_t i = size_t(y) * size_t(w) + size_t(x);
          v = src[i];
        }
        uint32_t u;
        std::memcpy(&u, &v, 4);
        put32(&chunk, u);
      }
    }
    std::fwrite(chunk.data(), 1, chunk.size(), f);
  }
  std::fclose(f);
  return true;
}

}  // namespace

bool write_exr_rgb(const std::string& path, int w, int h,
                   const std::vector<float>& rgb, std::string* err) {
  // EXR channel lists are ordered by name: B, G, R.
  std::vector<Channel> channels = {
      {"B", true, 2},
      {"G", true, 1},
      {"R", true, 0},
  };
  return write_channels(path, w, h, channels, rgb, true, err);
}

bool write_exr_scalar(const std::string& path, int w, int h,
                      const std::vector<float>& values,
                      const std::string& channel, std::string* err) {
  if (values.size() < size_t(w) * size_t(h)) {
    if (err) *err = "EXR: scalar plane smaller than w*h";
    return false;
  }
  std::vector<Channel> channels = {{channel, false, 0}};
  return write_channels(path, w, h, channels, values, false, err);
}

}  // namespace tetopath
