#include "tetopath/image.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <vector>

// MaterialX already vendors stb_image for its own image loaders. The renderer
// build enables only MaterialXCore/Format, so this translation unit owns the
// single implementation and keeps it file-local to avoid link collisions.
#define STB_IMAGE_STATIC
#define STB_IMAGE_IMPLEMENTATION
#include <MaterialXRender/External/StbImage/stb_image.h>

namespace tetopath {
namespace {

std::string lower_suffix(const std::string& path) {
  const size_t dot = path.rfind('.');
  if (dot == std::string::npos) return "";
  std::string s = path.substr(dot);
  for (char& c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
  return s;
}

bool read_file(const std::string& path, std::vector<unsigned char>* out,
               std::string* err) {
  FILE* f = std::fopen(path.c_str(), "rb");
  if (!f) {
    if (err) *err = "cannot open " + path;
    return false;
  }
  unsigned char buf[65536];
  size_t n;
  while ((n = std::fread(buf, 1, sizeof buf, f)) > 0)
    out->insert(out->end(), buf, buf + n);
  std::fclose(f);
  return true;
}

void put_rgba(PlanImage* out, int x, int y, float r, float g, float b, float a) {
  const size_t i = (size_t(y) * size_t(out->width) + size_t(x)) * 4;
  out->rgba[i + 0] = r;
  out->rgba[i + 1] = g;
  out->rgba[i + 2] = b;
  out->rgba[i + 3] = a;
}

}  // namespace

bool load_tga(const std::string& path, PlanImage* out, std::string* err) {
  if (err) err->clear();
  std::vector<unsigned char> data;
  if (!read_file(path, &data, err)) return false;
  if (data.size() < 18) {
    if (err) *err = path + ": truncated TGA header";
    return false;
  }
  const int id_len = data[0];
  const int color_map = data[1];
  const int type = data[2];
  const int width = data[12] | (data[13] << 8);
  const int height = data[14] | (data[15] << 8);
  const int bpp = data[16];
  const int descriptor = data[17];
  if (color_map != 0) {
    if (err) *err = path + ": TGA color maps are unsupported";
    return false;
  }
  const bool rle = type == 10 || type == 11;
  const bool gray = type == 3 || type == 11;
  const bool truecolor = type == 2 || type == 10;
  if (!gray && !truecolor) {
    if (err) *err = path + ": unsupported TGA image type " + std::to_string(type);
    return false;
  }
  if (width <= 0 || height <= 0) {
    if (err) *err = path + ": TGA has no pixels";
    return false;
  }
  const int channels = gray ? 1 : (bpp == 32 ? 4 : 3);
  if ((gray && bpp != 8) || (truecolor && bpp != 24 && bpp != 32)) {
    if (err) *err = path + ": unsupported TGA depth " + std::to_string(bpp);
    return false;
  }
  const size_t header_end = 18 + size_t(id_len);
  if (header_end > data.size()) {
    if (err) *err = path + ": truncated TGA id field";
    return false;
  }
  const size_t pixels = size_t(width) * size_t(height);
  std::vector<unsigned char> raw(pixels * size_t(channels));
  size_t src = header_end;
  size_t dst = 0;
  auto read_pixel = [&]() -> bool {
    if (src + size_t(channels) > data.size()) return false;
    std::memcpy(raw.data() + dst, data.data() + src, size_t(channels));
    src += size_t(channels);
    dst += size_t(channels);
    return true;
  };
  if (rle) {
    while (dst < raw.size()) {
      if (src >= data.size()) {
        if (err) *err = path + ": truncated TGA RLE stream";
        return false;
      }
      const unsigned char packet = data[src++];
      const size_t count = size_t(packet & 0x7f) + 1;
      if (packet & 0x80) {
        if (src + size_t(channels) > data.size()) {
          if (err) *err = path + ": truncated TGA RLE packet";
          return false;
        }
        const unsigned char* px = data.data() + src;
        src += size_t(channels);
        for (size_t i = 0; i < count; ++i) {
          if (dst >= raw.size()) {
            if (err) *err = path + ": TGA RLE stream overruns the image";
            return false;
          }
          std::memcpy(raw.data() + dst, px, size_t(channels));
          dst += size_t(channels);
        }
      } else {
        for (size_t i = 0; i < count; ++i) {
          if (dst >= raw.size()) {
            if (err) *err = path + ": TGA RLE stream overruns the image";
            return false;
          }
          if (!read_pixel()) {
            if (err) *err = path + ": truncated TGA raw packet";
            return false;
          }
        }
      }
    }
  } else {
    for (size_t i = 0; i < pixels; ++i) {
      if (!read_pixel()) {
        if (err) *err = path + ": truncated TGA pixel data";
        return false;
      }
    }
  }

  out->width = width;
  out->height = height;
  out->channels = channels;
  out->rgba.assign(pixels * 4, 0.0f);
  const bool top_left = (descriptor & 0x20) != 0;
  const bool right_left = (descriptor & 0x10) != 0;
  for (int y = 0; y < height; ++y) {
    const int sy = top_left ? y : height - 1 - y;
    for (int x = 0; x < width; ++x) {
      const int sx = right_left ? width - 1 - x : x;
      const size_t i = (size_t(sy) * size_t(width) + size_t(sx)) * size_t(channels);
      float r, g, b, a = 1.0f;
      if (gray) {
        r = g = b = float(raw[i]) / 255.0f;
      } else {
        b = float(raw[i + 0]) / 255.0f;
        g = float(raw[i + 1]) / 255.0f;
        r = float(raw[i + 2]) / 255.0f;
        if (channels == 4) a = float(raw[i + 3]) / 255.0f;
      }
      put_rgba(out, x, y, r, g, b, a);
    }
  }
  return true;
}

namespace {

struct Tokens {
  const unsigned char* p = nullptr;
  const unsigned char* end = nullptr;

  bool next(std::string* out) {
    while (p < end) {
      if (std::isspace(*p)) {
        ++p;
      } else if (*p == '#') {
        while (p < end && *p != '\n') ++p;
      } else {
        break;
      }
    }
    if (p >= end) return false;
    const unsigned char* start = p;
    while (p < end && !std::isspace(*p) && *p != '#') ++p;
    out->assign(reinterpret_cast<const char*>(start), size_t(p - start));
    return true;
  }
};

bool parse_int(const std::string& s, int* out) {
  char* end = nullptr;
  const long v = std::strtol(s.c_str(), &end, 10);
  if (end == s.c_str() || *end != '\0') return false;
  *out = int(v);
  return true;
}

}  // namespace

bool load_ppm(const std::string& path, PlanImage* out, std::string* err) {
  if (err) err->clear();
  std::vector<unsigned char> data;
  if (!read_file(path, &data, err)) return false;
  Tokens t{data.data(), data.data() + data.size()};
  std::string magic, sw, sh, smax;
  int width = 0, height = 0, maxval = 0;
  if (!t.next(&magic) || (magic != "P3" && magic != "P6")) {
    if (err) *err = path + ": expected a P3/P6 PPM";
    return false;
  }
  if (!t.next(&sw) || !parse_int(sw, &width) || !t.next(&sh) ||
      !parse_int(sh, &height) || !t.next(&smax) || !parse_int(smax, &maxval)) {
    if (err) *err = path + ": malformed PPM header";
    return false;
  }
  if (width <= 0 || height <= 0 || maxval <= 0 || maxval > 65535) {
    if (err) *err = path + ": bad PPM dimensions or max value";
    return false;
  }
  const size_t pixels = size_t(width) * size_t(height);
  out->width = width;
  out->height = height;
  out->channels = 3;
  out->rgba.assign(pixels * 4, 1.0f);
  const bool binary = magic == "P6";
  const int sample_bytes = maxval > 255 ? 2 : 1;
  if (binary) {
    if (t.p >= t.end) {
      if (err) *err = path + ": missing PPM pixel data";
      return false;
    }
    ++t.p;  // single whitespace after the header
    if (size_t(t.end - t.p) < pixels * 3 * size_t(sample_bytes)) {
      if (err) *err = path + ": truncated PPM pixel data";
      return false;
    }
    for (size_t i = 0; i < pixels; ++i) {
      int v[3];
      for (int c = 0; c < 3; ++c) {
        if (sample_bytes == 1) {
          v[c] = *t.p++;
        } else {
          v[c] = (int(t.p[0]) << 8) | int(t.p[1]);
          t.p += 2;
        }
      }
      const float inv = 1.0f / float(maxval);
      out->rgba[i * 4 + 0] = float(v[0]) * inv;
      out->rgba[i * 4 + 1] = float(v[1]) * inv;
      out->rgba[i * 4 + 2] = float(v[2]) * inv;
      out->rgba[i * 4 + 3] = 1.0f;
    }
  } else {
    for (size_t i = 0; i < pixels; ++i) {
      for (int c = 0; c < 3; ++c) {
        std::string s;
        int v = 0;
        if (!t.next(&s) || !parse_int(s, &v)) {
          if (err) *err = path + ": truncated PPM pixel data";
          return false;
        }
        out->rgba[i * 4 + size_t(c)] = float(v) / float(maxval);
      }
    }
  }
  return true;
}

bool load_hdr(const std::string& path, PlanImage* out, std::string* err) {
  if (err) err->clear();
  std::vector<unsigned char> data;
  if (!read_file(path, &data, err)) return false;
  size_t pos = 0;
  auto line = [&]() {
    size_t begin = pos;
    while (pos < data.size() && data[pos] != '\n') ++pos;
    std::string s(reinterpret_cast<const char*>(data.data() + begin), pos - begin);
    if (pos < data.size()) ++pos;
    if (!s.empty() && s.back() == '\r') s.pop_back();
    return s;
  };
  const std::string magic = line();
  if (magic.rfind("#?", 0) != 0) {
    if (err) *err = path + ": not a Radiance HDR file";
    return false;
  }
  bool format_ok = false;
  std::string l;
  while (pos < data.size()) {
    l = line();
    if (l.empty()) {
      format_ok = true;
      break;
    }
    if (l.rfind("FORMAT=", 0) == 0 && l != "FORMAT=32-bit_rle_rgbe") {
      if (err) *err = path + ": unsupported HDR format " + l;
      return false;
    }
  }
  if (!format_ok) {
    if (err) *err = path + ": truncated HDR header";
    return false;
  }
  const std::string res = line();
  int width = 0, height = 0;
  bool top_down = true;
  if (std::sscanf(res.c_str(), "-Y %d +X %d", &height, &width) == 2) {
    top_down = true;
  } else if (std::sscanf(res.c_str(), "+Y %d +X %d", &height, &width) == 2) {
    top_down = false;
  } else {
    if (err) *err = path + ": unsupported HDR resolution line '" + res + "'";
    return false;
  }
  if (width <= 0 || height <= 0 || width > 32768 || height > 32768) {
    if (err) *err = path + ": invalid HDR dimensions";
    return false;
  }
  out->width = width;
  out->height = height;
  out->channels = 3;
  out->rgba.assign(size_t(width) * size_t(height) * 4, 1.0f);
  std::vector<unsigned char> scan(size_t(width) * 4);
  for (int y = 0; y < height; ++y) {
    if (pos + 4 > data.size()) {
      if (err) *err = path + ": truncated HDR scanline";
      return false;
    }
    const bool rle = width >= 8 && width <= 32767 && data[pos] == 2 &&
                     data[pos + 1] == 2 && (data[pos + 2] & 0x80) == 0;
    if (rle) {
      const int line_width = (int(data[pos + 2]) << 8) | int(data[pos + 3]);
      pos += 4;
      if (line_width != width) {
        if (err) *err = path + ": HDR scanline width mismatch";
        return false;
      }
      for (int c = 0; c < 4; ++c) {
        int x = 0;
        while (x < width) {
          if (pos >= data.size()) {
            if (err) *err = path + ": truncated HDR RLE packet";
            return false;
          }
          const int count = data[pos++];
          if (count > 128) {
            const int n = count - 128;
            if (pos >= data.size() || x + n > width) {
              if (err) *err = path + ": invalid HDR RLE run";
              return false;
            }
            const unsigned char v = data[pos++];
            for (int i = 0; i < n; ++i) scan[size_t(x++) * 4 + size_t(c)] = v;
          } else {
            if (count == 0 || pos + size_t(count) > data.size() ||
                x + count > width) {
              if (err) *err = path + ": invalid HDR RLE literal";
              return false;
            }
            for (int i = 0; i < count; ++i)
              scan[size_t(x++) * 4 + size_t(c)] = data[pos++];
          }
        }
      }
    } else {
      if (pos + scan.size() > data.size()) {
        if (err) *err = path + ": truncated HDR pixels";
        return false;
      }
      std::memcpy(scan.data(), data.data() + pos, scan.size());
      pos += scan.size();
    }
    const int row = top_down ? y : (height - 1 - y);
    for (int x = 0; x < width; ++x) {
      const unsigned char* px = scan.data() + size_t(x) * 4;
      float rgb[3] = {0, 0, 0};
      if (px[3] != 0) {
        const float f = std::ldexp(1.0f, int(px[3]) - (128 + 8));
        rgb[0] = (float(px[0]) + 0.5f) * f;
        rgb[1] = (float(px[1]) + 0.5f) * f;
        rgb[2] = (float(px[2]) + 0.5f) * f;
      }
      const size_t i = (size_t(row) * size_t(width) + size_t(x)) * 4;
      out->rgba[i + 0] = rgb[0];
      out->rgba[i + 1] = rgb[1];
      out->rgba[i + 2] = rgb[2];
      out->rgba[i + 3] = 1.0f;
    }
  }
  return true;
}

namespace {

bool load_stb(const std::string& path, PlanImage* out, std::string* err,
              const char* label) {
  if (err) err->clear();
  std::vector<unsigned char> data;
  if (!read_file(path, &data, err)) return false;
  if (data.size() > static_cast<size_t>(std::numeric_limits<int>::max())) {
    if (err) *err = path + ": " + label + " file is too large";
    return false;
  }
  int width = 0;
  int height = 0;
  int channels = 0;
  stbi_uc* pixels = stbi_load_from_memory(
      data.data(), static_cast<int>(data.size()), &width, &height, &channels, 4);
  if (!pixels) {
    const char* reason = stbi_failure_reason();
    if (err) *err = path + ": " + (reason ? reason : "image decode failed");
    return false;
  }
  if (width <= 0 || height <= 0) {
    stbi_image_free(pixels);
    if (err) *err = path + ": image has no pixels";
    return false;
  }
  const size_t count = size_t(width) * size_t(height);
  out->width = width;
  out->height = height;
  out->channels = channels;
  out->rgba.resize(count * 4);
  for (size_t i = 0; i < count * 4; ++i) {
    out->rgba[i] = float(pixels[i]) / 255.0f;
  }
  stbi_image_free(pixels);
  return true;
}

}  // namespace

bool load_png(const std::string& path, PlanImage* out, std::string* err) {
  return load_stb(path, out, err, "PNG");
}

bool load_jpeg(const std::string& path, PlanImage* out, std::string* err) {
  return load_stb(path, out, err, "JPEG");
}

bool load_image(const std::string& path, PlanImage* out, std::string* err) {
  const std::string ext = lower_suffix(path);
  if (ext == ".tga") return load_tga(path, out, err);
  if (ext == ".png") return load_png(path, out, err);
  if (ext == ".jpg" || ext == ".jpeg") return load_jpeg(path, out, err);
  if (ext == ".ppm") return load_ppm(path, out, err);
  if (ext == ".hdr" || ext == ".rgbe") return load_hdr(path, out, err);
  if (err)
    *err = "unsupported image format: " + path +
           " (expects .tga, .png, .jpg, .ppm or .hdr; .tvox volumes use "
           "load_volume)";
  return false;
}

bool is_volume_image(const std::string& path) {
  return lower_suffix(path) == ".tvox";
}

bool load_volume(const std::string& path, PlanImage* out, std::string* err) {
  if (err) err->clear();
  if (!out) {
    if (err) *err = path + ": null image destination";
    return false;
  }
  std::vector<unsigned char> data;
  if (!read_file(path, &data, err)) return false;

  static const char kMagic[] = "TETOPATH-VOX 1\n";
  const size_t magic_size = sizeof(kMagic) - 1;
  if (data.size() < magic_size ||
      std::memcmp(data.data(), kMagic, magic_size) != 0) {
    if (err) *err = path + ": not a TETOPATH-VOX volume";
    return false;
  }

  size_t cursor = magic_size;
  const size_t line_start = cursor;
  while (cursor < data.size() && data[cursor] != '\n') ++cursor;
  if (cursor >= data.size()) {
    if (err) *err = path + ": truncated volume header";
    return false;
  }
  const std::string header(
      reinterpret_cast<const char*>(data.data() + line_start),
      cursor - line_start);
  ++cursor;

  int width = 0, height = 0, depth = 0, channels = 0;
  char extra = '\0';
  if (std::sscanf(header.c_str(), "%d %d %d %d %c", &width, &height, &depth,
                  &channels, &extra) != 4) {
    if (err)
      *err = path + ": volume header expects '<width> <height> <depth> "
                   "<channels>'";
    return false;
  }
  if (width <= 0 || height <= 0 || depth <= 1) {
    if (err)
      *err = path + ": volume extent must be positive with depth > 1 (got " +
             std::to_string(width) + "x" + std::to_string(height) + "x" +
             std::to_string(depth) + ")";
    return false;
  }
  if (channels != 1 && channels != 3 && channels != 4) {
    if (err)
      *err = path + ": unsupported volume channel count " +
             std::to_string(channels) + " (expects 1, 3 or 4)";
    return false;
  }

  const size_t texels =
      size_t(width) * size_t(height) * size_t(depth);
  const size_t bytes = texels * size_t(channels) * sizeof(float);
  if (data.size() < cursor || data.size() - cursor != bytes) {
    if (err)
      *err = path + ": volume payload is " +
             std::to_string(data.size() - cursor) + " B, expected " +
             std::to_string(bytes) + " B";
    return false;
  }

  auto read_f32 = [](const unsigned char* p) -> float {
    const std::uint32_t bits =
        std::uint32_t(p[0]) | (std::uint32_t(p[1]) << 8) |
        (std::uint32_t(p[2]) << 16) | (std::uint32_t(p[3]) << 24);
    float value = 0;
    std::memcpy(&value, &bits, sizeof(value));
    return value;
  };

  out->width = width;
  out->height = height;
  out->depth = depth;
  out->channels = channels;
  out->rgba.assign(texels * 4, 1.0f);
  const unsigned char* src = data.data() + cursor;
  for (size_t t = 0; t < texels; ++t) {
    const unsigned char* texel = src + t * size_t(channels) * sizeof(float);
    float value[4] = {0.0f, 0.0f, 0.0f, 1.0f};
    for (int c = 0; c < channels; ++c)
      value[c] = read_f32(texel + size_t(c) * sizeof(float));
    if (channels == 1) {
      value[1] = value[0];
      value[2] = value[0];
    }
    const size_t dst = t * 4;
    out->rgba[dst + 0] = value[0];
    out->rgba[dst + 1] = value[1];
    out->rgba[dst + 2] = value[2];
    out->rgba[dst + 3] = value[3];
  }
  return true;
}

namespace {

void put_u32_be(std::vector<unsigned char>* out, std::uint32_t v) {
  out->push_back(static_cast<unsigned char>((v >> 24) & 0xff));
  out->push_back(static_cast<unsigned char>((v >> 16) & 0xff));
  out->push_back(static_cast<unsigned char>((v >> 8) & 0xff));
  out->push_back(static_cast<unsigned char>(v & 0xff));
}

std::uint32_t crc32_update(std::uint32_t crc, const unsigned char* data,
                           size_t size) {
  static std::uint32_t table[256];
  static bool ready = false;
  if (!ready) {
    for (std::uint32_t i = 0; i < 256; ++i) {
      std::uint32_t c = i;
      for (int k = 0; k < 8; ++k)
        c = (c & 1) ? 0xedb88320u ^ (c >> 1) : c >> 1;
      table[i] = c;
    }
    ready = true;
  }
  for (size_t i = 0; i < size; ++i)
    crc = table[(crc ^ data[i]) & 0xff] ^ (crc >> 8);
  return crc;
}

void png_chunk(std::vector<unsigned char>* out, const char type[4],
               const std::vector<unsigned char>& data) {
  put_u32_be(out, static_cast<std::uint32_t>(data.size()));
  const size_t start = out->size();
  out->insert(out->end(), type, type + 4);
  out->insert(out->end(), data.begin(), data.end());
  const std::uint32_t crc =
      crc32_update(0xffffffffu, out->data() + start, out->size() - start) ^
      0xffffffffu;
  put_u32_be(out, crc);
}

std::uint32_t adler32(const unsigned char* data, size_t size) {
  std::uint32_t a = 1, b = 0;
  for (size_t i = 0; i < size; ++i) {
    a = (a + data[i]) % 65521u;
    b = (b + a) % 65521u;
  }
  return (b << 16) | a;
}

}  // namespace

bool write_ppm(const std::string& path, int w, int h,
               const unsigned char* rgb, std::string* err) {
  if (err) err->clear();
  if (w <= 0 || h <= 0 || !rgb) {
    if (err) *err = path + ": invalid PPM extent or pixels";
    return false;
  }
  std::FILE* f = std::fopen(path.c_str(), "wb");
  if (!f) {
    if (err) *err = "cannot write " + path;
    return false;
  }
  const int header = std::fprintf(f, "P6\n%d %d\n255\n", w, h);
  const size_t bytes = size_t(w) * size_t(h) * 3;
  const bool ok = header > 0 && std::fwrite(rgb, 1, bytes, f) == bytes;
  const bool closed = std::fclose(f) == 0;
  if (!ok || !closed) {
    if (err) *err = "cannot write " + path;
    return false;
  }
  return true;
}

bool write_png(const std::string& path, int w, int h,
               const unsigned char* rgb, std::string* err) {
  if (err) err->clear();
  if (w <= 0 || h <= 0 || !rgb) {
    if (err) *err = path + ": invalid PNG extent or pixels";
    return false;
  }
  // Raw scanlines: one filter byte (0 = none) per row, then RGB triples.
  std::vector<unsigned char> raw;
  raw.reserve(size_t(h) * (size_t(w) * 3 + 1));
  for (int y = 0; y < h; ++y) {
    raw.push_back(0);
    const unsigned char* row = rgb + size_t(y) * size_t(w) * 3;
    raw.insert(raw.end(), row, row + size_t(w) * 3);
  }

  // zlib stream with stored (uncompressed) deflate blocks.
  std::vector<unsigned char> z;
  z.reserve(raw.size() + raw.size() / 65535 * 5 + 16);
  z.push_back(0x78);
  z.push_back(0x01);
  size_t at = 0;
  while (at < raw.size()) {
    const size_t n = std::min<size_t>(65535, raw.size() - at);
    const bool last = at + n == raw.size();
    z.push_back(last ? 1 : 0);  // BFINAL + BTYPE 00
    z.push_back(static_cast<unsigned char>(n & 0xff));
    z.push_back(static_cast<unsigned char>((n >> 8) & 0xff));
    z.push_back(static_cast<unsigned char>((~n) & 0xff));
    z.push_back(static_cast<unsigned char>(((~n) >> 8) & 0xff));
    z.insert(z.end(), raw.begin() + at, raw.begin() + at + n);
    at += n;
  }
  const std::uint32_t adler = adler32(raw.data(), raw.size());
  put_u32_be(&z, adler);

  std::vector<unsigned char> out = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1a,
                                     '\n'};
  std::vector<unsigned char> ihdr;
  put_u32_be(&ihdr, static_cast<std::uint32_t>(w));
  put_u32_be(&ihdr, static_cast<std::uint32_t>(h));
  ihdr.push_back(8);  // bit depth
  ihdr.push_back(2);  // color type: RGB
  ihdr.push_back(0);  // compression
  ihdr.push_back(0);  // filter
  ihdr.push_back(0);  // interlace
  png_chunk(&out, "IHDR", ihdr);
  png_chunk(&out, "IDAT", z);
  png_chunk(&out, "IEND", {});

  std::FILE* f = std::fopen(path.c_str(), "wb");
  if (!f) {
    if (err) *err = "cannot write " + path;
    return false;
  }
  const bool ok = std::fwrite(out.data(), 1, out.size(), f) == out.size();
  const bool closed = std::fclose(f) == 0;
  if (!ok || !closed) {
    if (err) *err = "cannot write " + path;
    return false;
  }
  return true;
}

}  // namespace tetopath
