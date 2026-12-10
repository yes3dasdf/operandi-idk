// tetopath — image-texture gate: TGA/PNG/JPEG/PPM intake, bilinear sampling,
// wrap and color-space semantics, TexImage plan resolution, and a CPU UV
// render.
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "tetopath/aov.h"
#include "tetopath/image.h"
#include "tetopath/material.h"
#include "tetopath/nodegraph.h"
#include "tetopath/plan.h"
#include "tetopath/render.h"
#include "tetopath/scene.h"

using namespace tetopath;

namespace {

int checks = 0;
void ok(bool condition, const std::string& what) {
  ++checks;
  if (!condition) {
    std::printf("FAIL %d: %s\n", checks, what.c_str());
    std::exit(1);
  }
}

bool near(double a, double b, double eps) { return std::fabs(a - b) <= eps; }

Channel cflt(double v) {
  Channel c;
  c.type = Channel::kFloat;
  c.f = v;
  return c;
}

Channel ccol(Vec3 v) {
  Channel c;
  c.type = Channel::kColor;
  c.v = v;
  return c;
}

Channel cstr(const std::string& v) {
  Channel c;
  c.type = Channel::kString;
  c.s = v;
  return c;
}

void write_text(const char* path, const char* text) {
  std::FILE* f = std::fopen(path, "wb");
  if (!f) {
    std::printf("FAIL: cannot write %s\n", path);
    std::exit(1);
  }
  std::fputs(text, f);
  std::fclose(f);
}

void put16(std::vector<unsigned char>* out, int v) {
  out->push_back(static_cast<unsigned char>(v & 0xff));
  out->push_back(static_cast<unsigned char>((v >> 8) & 0xff));
}

// `rgb_top_left` is row-major, top-to-bottom, three bytes per pixel. The
// on-disk row order and RLE packetisation are chosen by the flags so the gate
// exercises both paths.
void write_tga_rgb(const char* path, int w, int h,
                   const std::vector<unsigned char>& rgb_top_left,
                   bool top_left, bool rle) {
  std::vector<unsigned char> file;
  file.push_back(0);  // id length
  file.push_back(0);  // color map type
  file.push_back(static_cast<unsigned char>(rle ? 10 : 2));
  put16(&file, 0);
  put16(&file, 0);
  file.push_back(0);  // color map depth
  put16(&file, 0);
  put16(&file, 0);
  put16(&file, w);
  put16(&file, h);
  file.push_back(24);
  file.push_back(static_cast<unsigned char>(top_left ? 0x20 : 0x00));

  std::vector<unsigned char> pixels;
  for (int y = 0; y < h; ++y) {
    const int sy = top_left ? y : h - 1 - y;
    for (int x = 0; x < w; ++x) {
      const size_t i = (size_t(sy) * size_t(w) + size_t(x)) * 3;
      pixels.push_back(rgb_top_left[i + 2]);  // B
      pixels.push_back(rgb_top_left[i + 1]);  // G
      pixels.push_back(rgb_top_left[i + 0]);  // R
    }
  }
  if (!rle) {
    file.insert(file.end(), pixels.begin(), pixels.end());
  } else {
    size_t i = 0;
    while (i < pixels.size()) {
      size_t run = 1;
      while (i + run * 3 < pixels.size() && run < 128 &&
             std::memcmp(&pixels[i], &pixels[i + run * 3], 3) == 0)
        ++run;
      file.push_back(static_cast<unsigned char>(0x80 | (run - 1)));
      file.insert(file.end(), pixels.begin() + long(i),
                  pixels.begin() + long(i + 3));
      i += run * 3;
    }
  }
  std::FILE* f = std::fopen(path, "wb");
  if (!f) {
    std::printf("FAIL: cannot write %s\n", path);
    std::exit(1);
  }
  std::fwrite(file.data(), 1, file.size(), f);
  std::fclose(f);
}

void write_tga_gray(const char* path, int w, int h,
                    const std::vector<unsigned char>& gray_top_left) {
  std::vector<unsigned char> file;
  file.push_back(0);
  file.push_back(0);
  file.push_back(3);  // uncompressed grayscale
  put16(&file, 0);
  put16(&file, 0);
  file.push_back(0);
  put16(&file, 0);
  put16(&file, 0);
  put16(&file, w);
  put16(&file, h);
  file.push_back(8);
  file.push_back(0x20);  // top-left
  file.insert(file.end(), gray_top_left.begin(), gray_top_left.end());
  std::FILE* f = std::fopen(path, "wb");
  if (!f) {
    std::printf("FAIL: cannot write %s\n", path);
    std::exit(1);
  }
  std::fwrite(file.data(), 1, file.size(), f);
  std::fclose(f);
}

void write_ppm(const char* path, int w, int h, int maxval,
               const std::vector<unsigned char>& rgb, bool binary) {
  std::FILE* f = std::fopen(path, "wb");
  if (!f) {
    std::printf("FAIL: cannot write %s\n", path);
    std::exit(1);
  }
  if (binary) {
    std::fprintf(f, "P6\n%d %d\n%d\n", w, h, maxval);
    std::fwrite(rgb.data(), 1, rgb.size(), f);
  } else {
    std::fprintf(f, "P3\n%d %d\n%d\n", w, h, maxval);
    for (size_t i = 0; i + 2 < rgb.size(); i += 3)
      std::fprintf(f, "%d %d %d\n", rgb[i], rgb[i + 1], rgb[i + 2]);
  }
  std::fclose(f);
}

bool build(const Scene& scene, EnginePlan* plan, std::string* err) {
  err->clear();
  build_engine_plan(scene, "", plan, err);
  return err->empty() && plan->error.empty();
}

void rebuild(Scene& s) {
  s.by_id.clear();
  for (auto& it : s.items) s.by_id[it.id] = &it;
}

PlanTexture uv_texture(int image, int wrap, int color_space) {
  PlanTexture t;
  t.kind = kTextureImage;
  t.projection = kProjectionUV;
  t.wrap = wrap;
  t.color_space = color_space;
  t.image = image;
  return t;
}

}  // namespace

void write_tvox(const char* path, int w, int h, int d, int channels,
                const std::vector<float>& values) {
  std::vector<unsigned char> bytes;
  const char magic[] = "TETOPATH-VOX 1\n";
  bytes.insert(bytes.end(), magic, magic + sizeof(magic) - 1);
  char header[96];
  const int n = std::snprintf(header, sizeof(header), "%d %d %d %d\n", w, h,
                              d, channels);
  bytes.insert(bytes.end(), header, header + n);
  for (float value : values) {
    std::uint32_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    bytes.push_back(static_cast<unsigned char>(bits & 0xffu));
    bytes.push_back(static_cast<unsigned char>((bits >> 8) & 0xffu));
    bytes.push_back(static_cast<unsigned char>((bits >> 16) & 0xffu));
    bytes.push_back(static_cast<unsigned char>((bits >> 24) & 0xffu));
  }
  std::FILE* f = std::fopen(path, "wb");
  if (!f) {
    std::printf("FAIL: cannot write %s\n", path);
    std::exit(1);
  }
  std::fwrite(bytes.data(), 1, bytes.size(), f);
  std::fclose(f);
}

int main() {
  // 1 — TGA true-color: top-left and bottom-left origins both decode to the
  // same top-left pixel table.
  {
    const std::vector<unsigned char> rgb = {
        255, 0, 0, 0, 255, 0,  // top: red green
        0, 0, 255, 255, 255, 255  // bottom: blue white
    };
    write_tga_rgb("build/texture_top.tga", 2, 2, rgb, true, false);
    write_tga_rgb("build/texture_bottom.tga", 2, 2, rgb, false, false);

    PlanImage top, bottom;
    std::string err;
    ok(load_tga("build/texture_top.tga", &top, &err), "top-left TGA loads");
    ok(load_tga("build/texture_bottom.tga", &bottom, &err),
       "bottom-left TGA loads");
    ok(top.width == 2 && top.height == 2, "TGA dimensions");
    ok(bottom.width == 2 && bottom.height == 2, "bottom TGA dimensions");
    ok(top.rgba.size() == 16 && bottom.rgba.size() == 16, "RGBA table size");
    for (int i = 0; i < 4; ++i) {
      ok(near(top.rgba[size_t(i) * 4 + 0], bottom.rgba[size_t(i) * 4 + 0], 1e-6),
         "TGA origin flip red");
      ok(near(top.rgba[size_t(i) * 4 + 1], bottom.rgba[size_t(i) * 4 + 1], 1e-6),
         "TGA origin flip green");
      ok(near(top.rgba[size_t(i) * 4 + 2], bottom.rgba[size_t(i) * 4 + 2], 1e-6),
         "TGA origin flip blue");
    }
    ok(near(top.rgba[0], 1.0, 1e-6) && near(top.rgba[1], 0.0, 1e-6),
       "top-left texel is red");
    ok(near(top.rgba[12], 1.0, 1e-6) && near(top.rgba[14], 1.0, 1e-6),
       "bottom-right texel is white");
  }

  // 2 — RLE true-color and grayscale.
  {
    const std::vector<unsigned char> rgb(2 * 2 * 3, 0);
    std::vector<unsigned char> red = rgb;
    for (size_t i = 0; i < red.size(); i += 3) red[i] = 200;
    write_tga_rgb("build/texture_rle.tga", 2, 2, red, true, true);
    PlanImage img;
    std::string err;
    ok(load_tga("build/texture_rle.tga", &img, &err), "RLE TGA loads");
    for (int i = 0; i < 4; ++i)
      ok(near(img.rgba[size_t(i) * 4 + 0], 200.0 / 255.0, 1e-6),
         "RLE run decodes");

    const std::vector<unsigned char> gray = {128};
    write_tga_gray("build/texture_gray.tga", 1, 1, gray);
    PlanImage g;
    err.clear();
    ok(load_tga("build/texture_gray.tga", &g, &err), "gray TGA loads");
    ok(g.width == 1 && g.height == 1, "gray TGA dimensions");
    ok(near(g.rgba[0], 128.0 / 255.0, 1e-6) &&
           near(g.rgba[1], 128.0 / 255.0, 1e-6) &&
           near(g.rgba[2], 128.0 / 255.0, 1e-6),
       "gray TGA expands to RGB");
  }

  // 3 — PPM P6 and P3 share the same normalized pixel table.
  {
    const std::vector<unsigned char> rgb = {255, 0, 0, 0, 128, 255};
    write_ppm("build/texture_p6.ppm", 2, 1, 255, rgb, true);
    write_ppm("build/texture_p3.ppm", 2, 1, 255, rgb, false);
    PlanImage a, b;
    std::string err;
    ok(load_ppm("build/texture_p6.ppm", &a, &err), "P6 PPM loads");
    ok(load_ppm("build/texture_p3.ppm", &b, &err), "P3 PPM loads");
    ok(a.width == 2 && a.height == 1, "PPM dimensions");
    for (size_t i = 0; i < 8; ++i)
      ok(near(a.rgba[i], b.rgba[i], 1e-6), "P3/P6 pixel parity");
    ok(near(a.rgba[4], 0.0, 1e-6) && near(a.rgba[5], 128.0 / 255.0, 1e-6) &&
           near(a.rgba[6], 1.0, 1e-6),
       "PPM channel order");

    // The library writer emits binary P6; the loader reads it back.
    const std::vector<unsigned char> pixels = {10,  20,  30,  40,  50,  60,
                                               70,  80,  90,  100, 110, 120};
    err.clear();
    ok(tetopath::write_ppm("build/texture_written.ppm", 2, 2, pixels.data(),
                           &err),
       "write_ppm writes P6");
    PlanImage written;
    ok(load_ppm("build/texture_written.ppm", &written, &err),
       "written PPM loads");
    ok(written.width == 2 && written.height == 2, "written PPM dimensions");
    for (size_t i = 0; i < 4; ++i)
      ok(near(written.rgba[i * 4 + 0], pixels[i * 3 + 0] / 255.0, 1e-6) &&
             near(written.rgba[i * 4 + 1], pixels[i * 3 + 1] / 255.0, 1e-6) &&
             near(written.rgba[i * 4 + 2], pixels[i * 3 + 2] / 255.0, 1e-6),
         "written PPM round-trips");
    ok(!tetopath::write_ppm("build/texture_bad_write.ppm", 0, 2,
                            pixels.data(), &err),
       "write_ppm rejects a zero width");
  }

  // 4 — PNG/JPEG intake and malformed inputs fail loudly.
  {
    PlanImage img;
    std::string err;
    ok(load_image("tests/fixtures/texture.png", &img, &err), "PNG loads");
    ok(img.width == 2 && img.height == 1, "PNG dimensions");
    ok(near(img.rgba[0], 1.0, 1e-6) && near(img.rgba[1], 0.0, 1e-6) &&
           near(img.rgba[2], 0.0, 1e-6) && near(img.rgba[3], 1.0, 1e-6),
       "PNG left pixel is red");
    ok(near(img.rgba[4], 0.0, 1e-6) && near(img.rgba[5], 1.0, 1e-6) &&
           near(img.rgba[6], 0.0, 1e-6),
       "PNG right pixel is green");

    PlanImage jpeg;
    err.clear();
    ok(load_image("tests/fixtures/texture.jpg", &jpeg, &err), "JPEG loads");
    ok(jpeg.width == 4 && jpeg.height == 4, "JPEG dimensions");
    ok(jpeg.rgba[0] > 0.75 && jpeg.rgba[1] < 0.25 && jpeg.rgba[2] < 0.25,
       "JPEG color channels decode");

    err.clear();
    ok(!load_image("build/texture_missing.tga", &img, &err),
       "missing image fails");
    ok(err.find("cannot open") != std::string::npos, "missing image error");

    write_text("build/texture_unsupported.bmp", "not an image");
    err.clear();
    ok(!load_image("build/texture_unsupported.bmp", &img, &err),
       "unsupported extension fails");
    ok(err.find("unsupported image format") != std::string::npos,
       "unsupported extension error");

    write_text("build/texture_bad.ppm", "P6\n2 2\n255\n\x01\x02");
    err.clear();
    ok(!load_ppm("build/texture_bad.ppm", &img, &err), "truncated PPM fails");
    ok(err.find("truncated") != std::string::npos, "truncated PPM error");

    write_text("build/texture_bad.tga", "not a tga");
    err.clear();
    ok(!load_tga("build/texture_bad.tga", &img, &err), "truncated TGA fails");
    ok(err.find("truncated") != std::string::npos, "truncated TGA error");

    write_text("build/texture_bad.png", "not a png");
    err.clear();
    ok(!load_png("build/texture_bad.png", &img, &err), "malformed PNG fails");
    ok(err.find("texture_bad.png") != std::string::npos,
       "malformed PNG error names the file");
  }

  // 5 — `.tvox` 3D volume intake (OSL texture3d).
  {
    std::vector<float> rgba;
    for (int z = 0; z < 2; ++z)
      for (int y = 0; y < 2; ++y)
        for (int x = 0; x < 2; ++x) {
          rgba.push_back(0.1f * float(x + 1));
          rgba.push_back(0.1f * float(y + 1));
          rgba.push_back(0.1f * float(z + 1));
          rgba.push_back(0.25f * float(1 + x + 2 * y + 4 * z));
        }
    write_tvox("build/texture_volume.tvox", 2, 2, 2, 4, rgba);
    ok(is_volume_image("build/texture_volume.tvox") &&
           is_volume_image("build/VOLUME.TVOX") &&
           !is_volume_image("build/texture_volume.ppm"),
       "volume extension test is case-insensitive");

    PlanImage volume;
    std::string err;
    ok(load_volume("build/texture_volume.tvox", &volume, &err),
       "TVOX volume loads: " + err);
    ok(volume.width == 2 && volume.height == 2 && volume.depth == 2,
       "volume extent is width/height/depth");
    ok(volume.channels == 4 && volume.rgba.size() == 32,
       "volume keeps RGBA channels and table size");
    ok(near(volume.rgba[0], 0.1, 1e-6) &&
           near(volume.rgba[1], 0.1, 1e-6) &&
           near(volume.rgba[2], 0.1, 1e-6) &&
           near(volume.rgba[3], 0.25, 1e-6),
       "volume texel 0 decodes in z/y/x order");
    const size_t last = 28;
    ok(near(volume.rgba[last + 0], 0.2, 1e-6) &&
           near(volume.rgba[last + 1], 0.2, 1e-6) &&
           near(volume.rgba[last + 2], 0.2, 1e-6) &&
           near(volume.rgba[last + 3], 2.0, 1e-6),
       "volume texel 7 is the last z slice");

    // One- and three-channel volumes expand to RGB(A) with opaque alpha.
    write_tvox("build/texture_volume_gray.tvox", 1, 1, 2, 1, {0.25f, 0.75f});
    PlanImage gray;
    err.clear();
    ok(load_volume("build/texture_volume_gray.tvox", &gray, &err),
       "one-channel volume loads: " + err);
    ok(gray.channels == 1 && near(gray.rgba[0], 0.25, 1e-6) &&
           near(gray.rgba[1], 0.25, 1e-6) &&
           near(gray.rgba[2], 0.25, 1e-6) && near(gray.rgba[3], 1.0, 1e-6),
       "gray volume expands to opaque RGB");
    ok(near(gray.rgba[4], 0.75, 1e-6) && near(gray.rgba[7], 1.0, 1e-6),
       "gray volume second slice");

    write_tvox("build/texture_volume_rgb.tvox", 1, 1, 2, 3,
               {0.1f, 0.2f, 0.3f, 0.4f, 0.5f, 0.6f});
    PlanImage rgb;
    err.clear();
    ok(load_volume("build/texture_volume_rgb.tvox", &rgb, &err),
       "three-channel volume loads: " + err);
    ok(rgb.channels == 3 && near(rgb.rgba[0], 0.1, 1e-6) &&
           near(rgb.rgba[1], 0.2, 1e-6) && near(rgb.rgba[2], 0.3, 1e-6) &&
           near(rgb.rgba[3], 1.0, 1e-6),
       "RGB volume gains opaque alpha");

    // The 2D entry point must not silently bind a volume.
    PlanImage two_d;
    err.clear();
    ok(!load_image("build/texture_volume.tvox", &two_d, &err),
       "2D load_image rejects a volume");
    ok(err.find("load_volume") != std::string::npos,
       "2D volume error points at load_volume");

    write_text("build/texture_volume_bad.tvox", "not a volume\n");
    err.clear();
    ok(!load_volume("build/texture_volume_bad.tvox", &two_d, &err),
       "bad volume magic fails");
    ok(err.find("TETOPATH-VOX") != std::string::npos,
       "bad magic error names the format");

    write_text("build/texture_volume_flat.tvox",
               "TETOPATH-VOX 1\n2 2 1 4\n");
    err.clear();
    ok(!load_volume("build/texture_volume_flat.tvox", &two_d, &err),
       "one-slice volume fails");
    ok(err.find("depth > 1") != std::string::npos,
       "flat volume error names the depth rule");

    write_text("build/texture_volume_channels.tvox",
               "TETOPATH-VOX 1\n1 1 2 2\n");
    err.clear();
    ok(!load_volume("build/texture_volume_channels.tvox", &two_d, &err),
       "two-channel volume fails");
    ok(err.find("channel count") != std::string::npos,
       "channel error names the channel rule");

    write_text("build/texture_volume_short.tvox",
               "TETOPATH-VOX 1\n1 1 2 4\n\x00");
    err.clear();
    ok(!load_volume("build/texture_volume_short.tvox", &two_d, &err),
       "short volume payload fails");
    ok(err.find("payload") != std::string::npos,
       "short volume error names the payload");
  }

  // 6 — bilinear sampling, wrap modes, and sRGB/linear decode.
  {
    const std::vector<unsigned char> rgb = {
        255, 0, 0, 0, 255, 0,  // top: red green
        0, 0, 255, 255, 255, 255  // bottom: blue white
    };
    write_tga_rgb("build/texture_sample.tga", 2, 2, rgb, true, false);
    PlanImage img;
    std::string err;
    ok(load_tga("build/texture_sample.tga", &img, &err), "sample TGA loads");
    std::vector<PlanImage> images{img};

    PlanTexture t = uv_texture(0, kWrapRepeat, kColorSpaceLinear);
    Vec3 c = eval_texture_color(t, {0, 0, 0}, {0.25, 0.25}, &images);
    ok(near(c.x, 1.0, 1e-6) && near(c.y, 0.0, 1e-6), "UV texel top-left");
    c = eval_texture_color(t, {0, 0, 0}, {0.75, 0.75}, &images);
    ok(near(c.x, 1.0, 1e-6) && near(c.y, 1.0, 1e-6), "UV texel bottom-right");
    c = eval_texture_color(t, {0, 0, 0}, {0.5, 0.5}, &images);
    ok(near(c.x, 0.5, 1e-6) && near(c.y, 0.5, 1e-6) &&
           near(c.z, 0.5, 1e-6),
       "bilinear centre averages four texels");

    // Repeat: u=1.25 lands on the same texel as u=0.25.
    c = eval_texture_color(t, {0, 0, 0}, {1.25, 0.25}, &images);
    ok(near(c.x, 1.0, 1e-6) && near(c.y, 0.0, 1e-6), "repeat wraps u");
    // Clamp: negative u clamps to the left edge; repeat wraps to the right.
    t.wrap = kWrapClamp;
    c = eval_texture_color(t, {0, 0, 0}, {-0.25, 0.25}, &images);
    ok(near(c.x, 1.0, 1e-6) && near(c.y, 0.0, 1e-6), "clamp pins u to left");
    t.wrap = kWrapRepeat;
    c = eval_texture_color(t, {0, 0, 0}, {-0.25, 0.25}, &images);
    ok(near(c.x, 0.0, 1e-6) && near(c.y, 1.0, 1e-6), "repeat wraps negative u");

    // A 1x1 mid-gray texture makes the transfer function observable.
    const std::vector<unsigned char> mid = {128, 128, 128};
    write_tga_rgb("build/texture_mid.tga", 1, 1, mid, true, false);
    PlanImage mid_img;
    err.clear();
    ok(load_tga("build/texture_mid.tga", &mid_img, &err), "mid-gray loads");
    std::vector<PlanImage> mid_images{mid_img};
    PlanTexture linear = uv_texture(0, kWrapClamp, kColorSpaceLinear);
    PlanTexture srgb = uv_texture(0, kWrapClamp, kColorSpaceSRGB);
    const Vec3 lc = eval_texture_color(linear, {0, 0, 0}, {0.5, 0.5}, &mid_images);
    const Vec3 sc = eval_texture_color(srgb, {0, 0, 0}, {0.5, 0.5}, &mid_images);
    ok(near(lc.x, 128.0 / 255.0, 1e-6), "linear leaves the authored value");
    ok(near(sc.x, 0.2158605, 1e-5), "sRGB decodes after sampling");
  }

  // 6 — TexImage resolves through the plan, loads once, and validates wrap and
  // color-space spellings.
  {
    const std::vector<unsigned char> red = {255, 0, 0};
    write_tga_rgb("build/texture_plan_red.tga", 1, 1, red, true, false);
    write_text("build/texture_quad.obj",
               "v -1 -1 0\n"
               "v 1 -1 0\n"
               "v 1 1 0\n"
               "v -1 1 0\n"
               "vt 0 0\n"
               "vt 1 0\n"
               "vt 1 1\n"
               "vt 0 1\n"
               "f 1/1 2/2 3/3\n"
               "f 1/1 3/3 4/4\n");

    Scene s;
    auto& cam = s.add(1, "Camera", "camera");
    cam.channel("position") = ccol({0, 0, 3});
    cam.channel("target") = ccol({0, 0, 0});
    cam.channel("fov") = cflt(60.0);
    auto& sun = s.add(2, "SunLight", "sun");
    sun.channel("direction") = ccol({0, 0, -1});
    auto& mesh = s.add(3, "MeshRef", "quad");
    mesh.channel("meshFile") = cstr("build/texture_quad.obj");
    mesh.channel("material") = cstr("paint");
    auto& mat = s.add(4, "Material", "paint");
    mat.channel("model") = cstr("Diffuse");
    auto& tex = s.add(5, "TexImage", "albedo");
    tex.channel("file") = cstr("build/texture_plan_red.tga");
    tex.channel("projection") = cstr("UV");
    tex.channel("colorSpace") = cstr("Linear");
    Link l;
    l.from = {5, "output"};
    l.to = {4, "albedo"};
    s.links = {l};
    rebuild(s);

    EnginePlan p;
    std::string err;
    ok(build(s, &p, &err), "TexImage plan builds");
    ok(p.images.size() == 1, "one image loaded into the plan");
    ok(p.meshes.size() == 1, "quad mesh loaded");
    const PlanMaterial& m = p.materials[p.meshes[0].material];
    ok(m.texture.kind == kTextureImage, "albedo texture is TexImage");
    ok(m.texture.image == 0, "texture indexes the image table");
    ok(m.texture.projection == kProjectionUV, "UV projection parsed");

    // Primary-hit albedo is the texture, independent of lighting.
    RenderOptions opt;
    opt.spp = 1;
    opt.resolution_over = "16x16";
    opt.aov_mask = kAovBitAlbedo;
    AovBuffers aovs;
    std::vector<float> img;
    RenderStats stats;
    err.clear();
    ok(render_core(s, opt, &img, &stats, &err, &aovs), "textured quad renders");
    const size_t centre = (size_t(8) * size_t(stats.width) + size_t(8)) * 3;
    ok(aovs.albedo[centre + 0] > 0.9f, "UV texture drives primary albedo");
    ok(aovs.albedo[centre + 1] < 0.05f && aovs.albedo[centre + 2] < 0.05f,
       "UV texture keeps its other channels");

    // Plan-time honesty for the image node's own channels.
    Scene bad_wrap = s;
    rebuild(bad_wrap);
    bad_wrap.get(5)->channel("wrap") = cstr("Mirror");
    err.clear();
    ok(!build(bad_wrap, &p, &err), "unsupported wrap fails");
    ok(err.find("wrap") != std::string::npos, "wrap error names the channel");
    Scene bad_cs = s;
    rebuild(bad_cs);
    bad_cs.get(5)->channel("colorSpace") = cstr("Rec709");
    err.clear();
    ok(!build(bad_cs, &p, &err), "unsupported color space fails");
    ok(err.find("colorSpace") != std::string::npos,
       "color-space error names the channel");
    Scene missing = s;
    rebuild(missing);
    missing.get(5)->channel("file") = cstr("build/texture_absent.tga");
    err.clear();
    ok(!build(missing, &p, &err), "missing image fails the plan");
    ok(err.find("image load") != std::string::npos, "plan image error");
  }

  // 7 — the node editor recognises TexImage as a texture node.
  {
    PortKind kind = PortKind::kTexture;
    ok(output_port_kind("TexImage", &kind), "TexImage has an output port");
    ok(kind == PortKind::kTexture, "TexImage output is a texture");
    ok(std::string(family_name("TexImage")) == "texture",
       "TexImage is in the texture family");
  }

  std::printf("texture_smoke: PASS (%d checks)\n", checks);
  return 0;
}
