// tetopath — `.tpvol` payload IO (TV0, docs/design/69 §5).
#include "tetopath/volume.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <string>

namespace tetopath {
namespace {

constexpr char kMagic[] = "TETOPATHVOL1";
constexpr size_t kMagicSize = sizeof(kMagic) - 1;

std::string lower_suffix(const std::string& path) {
  const size_t dot = path.rfind('.');
  if (dot == std::string::npos) return "";
  std::string s = path.substr(dot);
  for (char& c : s)
    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return s;
}

void push_u32(std::vector<unsigned char>* out, uint32_t v) {
  for (int i = 0; i < 4; ++i)
    out->push_back(static_cast<unsigned char>((v >> (8 * i)) & 0xFFu));
}

void push_i32(std::vector<unsigned char>* out, int32_t v) {
  push_u32(out, static_cast<uint32_t>(v));
}

void push_f64(std::vector<unsigned char>* out, double v) {
  uint64_t bits = 0;
  std::memcpy(&bits, &v, sizeof(bits));
  for (int i = 0; i < 8; ++i)
    out->push_back(static_cast<unsigned char>((bits >> (8 * i)) & 0xFFu));
}

void push_f32(std::vector<unsigned char>* out, float v) {
  uint32_t bits = 0;
  std::memcpy(&bits, &v, sizeof(bits));
  push_u32(out, bits);
}

bool read_file(const std::string& path, std::vector<unsigned char>* out,
               std::string* err) {
  std::FILE* f = std::fopen(path.c_str(), "rb");
  if (!f) {
    if (err) *err = path + ": cannot open volume payload";
    return false;
  }
  if (std::fseek(f, 0, SEEK_END) != 0) {
    std::fclose(f);
    if (err) *err = path + ": cannot seek volume payload";
    return false;
  }
  const long end = std::ftell(f);
  if (end < 0 || std::fseek(f, 0, SEEK_SET) != 0) {
    std::fclose(f);
    if (err) *err = path + ": cannot size volume payload";
    return false;
  }
  out->resize(size_t(end));
  const size_t got = out->empty()
                         ? 0
                         : std::fread(out->data(), 1, out->size(), f);
  const bool ok = std::ferror(f) == 0;
  std::fclose(f);
  if (!ok || got != out->size()) {
    if (err) *err = path + ": short read of volume payload";
    return false;
  }
  return true;
}

class Reader {
 public:
  Reader(const std::vector<unsigned char>& data, const std::string& path,
         std::string* err)
      : data_(data), path_(path), err_(err) {}

  bool fail(const std::string& message) const {
    if (err_) *err_ = path_ + ": " + message;
    return false;
  }

  size_t remaining() const { return data_.size() - cursor_; }

  bool need(size_t n) const {
    return n <= remaining();
  }

  uint32_t u32() {
    uint32_t v = 0;
    for (int i = 0; i < 4; ++i)
      v |= uint32_t(byte()) << (8 * i);
    return v;
  }

  int32_t i32() { return static_cast<int32_t>(u32()); }

  uint8_t u8() { return byte(); }

  double f64() {
    uint64_t bits = 0;
    for (int i = 0; i < 8; ++i)
      bits |= uint64_t(byte()) << (8 * i);
    double v = 0;
    std::memcpy(&v, &bits, sizeof(v));
    return v;
  }

  float f32() {
    const uint32_t bits = u32();
    float v = 0;
    std::memcpy(&v, &bits, sizeof(v));
    return v;
  }

  const unsigned char* bytes(size_t n) {
    const unsigned char* at = data_.data() + cursor_;
    cursor_ += n;
    return at;
  }

 private:
  unsigned char byte() { return data_[cursor_++]; }

  const std::vector<unsigned char>& data_;
  const std::string& path_;
  std::string* err_;
  size_t cursor_ = 0;
};

}  // namespace

void volume_field_bounds(const VolumeField& field, Vec3* bounds_min,
                         Vec3* bounds_max) {
  const double axes[3] = {field.voxel_size.x, field.voxel_size.y,
                          field.voxel_size.z};
  const double origins[3] = {field.origin.x, field.origin.y, field.origin.z};
  double lo[3], hi[3];
  for (int axis = 0; axis < 3; ++axis) {
    const bool face = field.sampling == kVolumeSamplingFaceX + axis;
    if (face) {
      // Sample 0 is the first face on this axis, not a cell center.
      lo[axis] = origins[axis];
      hi[axis] = origins[axis] + double(field.dims[axis] - 1) * axes[axis];
    } else {
      lo[axis] = origins[axis] - 0.5 * axes[axis];
      hi[axis] = origins[axis] +
                 (double(field.dims[axis]) - 0.5) * axes[axis];
    }
  }
  if (bounds_min) *bounds_min = Vec3(lo[0], lo[1], lo[2]);
  if (bounds_max) *bounds_max = Vec3(hi[0], hi[1], hi[2]);
}

bool is_volume_payload(const std::string& path) {
  return lower_suffix(path) == ".tpvol";
}

namespace {

inline size_t field_index(const VolumeField& f, int x, int y, int z) {
  return (size_t(z) * size_t(f.dims[1]) + size_t(y)) * size_t(f.dims[0]) +
         size_t(x);
}

}  // namespace

float volume_sample(const VolumeField& field, const Vec3& p) {
  if (field.dims[0] <= 0 || field.dims[1] <= 0 || field.dims[2] <= 0)
    return 0.0f;
  if (field.values.size() != field.sample_count()) return 0.0f;
  const double gx = (p.x - field.origin.x) / field.voxel_size.x;
  const double gy = (p.y - field.origin.y) / field.voxel_size.y;
  const double gz = (p.z - field.origin.z) / field.voxel_size.z;
  const double hi_x = double(field.dims[0] - 1);
  const double hi_y = double(field.dims[1] - 1);
  const double hi_z = double(field.dims[2] - 1);
  // Outside the sample lattice the medium is empty; never wrap.
  if (!(gx >= 0.0 && gx <= hi_x) || !(gy >= 0.0 && gy <= hi_y) ||
      !(gz >= 0.0 && gz <= hi_z))
    return 0.0f;

  const int x0 = std::min(int(std::floor(gx)), field.dims[0] - 1);
  const int y0 = std::min(int(std::floor(gy)), field.dims[1] - 1);
  const int z0 = std::min(int(std::floor(gz)), field.dims[2] - 1);
  const int x1 = std::min(x0 + 1, field.dims[0] - 1);
  const int y1 = std::min(y0 + 1, field.dims[1] - 1);
  const int z1 = std::min(z0 + 1, field.dims[2] - 1);
  const double fx = gx - double(x0);
  const double fy = gy - double(y0);
  const double fz = gz - double(z0);

  const float* v = field.values.data();
  auto at = [&](int x, int y, int z) -> double {
    return double(v[field_index(field, x, y, z)]);
  };
  const double c00 = at(x0, y0, z0) * (1.0 - fx) + at(x1, y0, z0) * fx;
  const double c10 = at(x0, y1, z0) * (1.0 - fx) + at(x1, y1, z0) * fx;
  const double c01 = at(x0, y0, z1) * (1.0 - fx) + at(x1, y0, z1) * fx;
  const double c11 = at(x0, y1, z1) * (1.0 - fx) + at(x1, y1, z1) * fx;
  const double c0 = c00 * (1.0 - fy) + c10 * fy;
  const double c1 = c01 * (1.0 - fy) + c11 * fy;
  return float(c0 * (1.0 - fz) + c1 * fz);
}

bool volume_ray_box(const Vec3& origin, const Vec3& dir, const Vec3& lo,
                    const Vec3& hi, double* t0, double* t1) {
  const double o[3] = {origin.x, origin.y, origin.z};
  const double d[3] = {dir.x, dir.y, dir.z};
  const double a[3] = {lo.x, lo.y, lo.z};
  const double b[3] = {hi.x, hi.y, hi.z};
  double t_near = -1e300, t_far = 1e300;
  for (int axis = 0; axis < 3; ++axis) {
    if (std::fabs(d[axis]) < 1e-15) {
      // Parallel to this slab: the origin must already be inside it.
      if (o[axis] < a[axis] || o[axis] > b[axis]) return false;
      continue;
    }
    double ta = (a[axis] - o[axis]) / d[axis];
    double tb = (b[axis] - o[axis]) / d[axis];
    if (ta > tb) std::swap(ta, tb);
    t_near = std::max(t_near, ta);
    t_far = std::min(t_far, tb);
    if (t_near > t_far) return false;
  }
  if (t_far <= 0.0) return false;
  if (t0) *t0 = t_near;
  if (t1) *t1 = t_far;
  return true;
}

Vec3 volume_planckian_rgb(double kelvin) {
  const double k = std::max(1000.0, std::min(40000.0, kelvin)) / 100.0;
  auto channel = [&](int which) -> double {
    double v = 0.0;
    if (which == 0)
      v = k <= 66.0
              ? 255.0
              : 329.698727446 * std::pow(std::max(1e-6, k - 60.0), -0.1332047592);
    else if (which == 1)
      v = k <= 66.0
              ? 99.4708025861 * std::log(std::max(1e-6, k)) - 161.1195681661
              : 288.1221695283 * std::pow(std::max(1e-6, k - 60.0), -0.0755148492);
    else
      v = k >= 66.0
              ? 255.0
              : (k <= 19.0 ? 0.0
                           : 138.5177312231 * std::log(std::max(1e-6, k - 10.0)) -
                                 305.0447927307);
    return std::max(0.0, std::min(255.0, v)) / 255.0;
  };
  const Vec3 srgb{channel(0), channel(1), channel(2)};
  auto lin = [](double c) {
    return c <= 0.04045 ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4);
  };
  Vec3 out{lin(srgb.x), lin(srgb.y), lin(srgb.z)};
  // Normalize at 6500 K so a neutral temperature leaves an authored colour
  // exactly alone. The literal must match the light-temperature path.
  const Vec3 white{1.0, 0.979, 0.968};
  out.x /= std::max(1e-6, white.x);
  out.y /= std::max(1e-6, white.y);
  out.z /= std::max(1e-6, white.z);
  return out;
}

bool resolve_volume_frame_path(const std::string& templ, int frame,
                               std::string* out, std::string* err) {
  if (err) err->clear();
  if (!out) {
    if (err) *err = "null frame path destination";
    return false;
  }
  out->clear();
  for (size_t i = 0; i < templ.size(); ++i) {
    if (templ[i] != '%') {
      out->push_back(templ[i]);
      continue;
    }
    if (++i >= templ.size()) {
      if (err) *err = "truncated frame placeholder in '" + templ + "'";
      return false;
    }
    if (templ[i] == '%') {
      out->push_back('%');
      continue;
    }
    int width = 0;
    if (templ[i] == '0') {
      ++i;
      size_t digits = 0;
      while (i < templ.size() && templ[i] >= '0' && templ[i] <= '9') {
        if (width > 64) {
          if (err) *err = "frame placeholder width is too large in '" + templ + "'";
          return false;
        }
        width = width * 10 + (templ[i] - '0');
        ++digits;
        ++i;
      }
      if (digits == 0 || i >= templ.size() || templ[i] != 'd') {
        if (err) *err = "expected '%04d' style placeholder in '" + templ + "'";
        return false;
      }
    } else if (templ[i] == 'd') {
      width = 0;
    } else {
      if (err)
        *err = "unsupported frame placeholder '%" + std::string(1, templ[i]) +
               "' in '" + templ + "' (expects '%04d' or '%d')";
      return false;
    }
    std::string number = std::to_string(frame);
    if (width > int(number.size()))
      out->append(size_t(width - int(number.size())), '0');
    out->append(number);
  }
  return true;
}

bool write_volume_payload(const std::string& path,
                          const PlanVolumePayload& payload, std::string* err) {
  if (err) err->clear();
  if (payload.fields.empty() || payload.fields.size() > kVolumeMaxFields) {
    if (err) *err = path + ": payload expects 1..64 fields";
    return false;
  }
  std::vector<unsigned char> data;
  data.reserve(4096);
  for (size_t i = 0; i < kMagicSize; ++i)
    data.push_back(static_cast<unsigned char>(kMagic[i]));
  push_u32(&data, kVolumePayloadVersion);
  push_u32(&data, static_cast<uint32_t>(payload.fields.size()));
  for (const VolumeField& field : payload.fields) {
    if (field.name.empty() || field.name.size() > kVolumeMaxNameLength ||
        field.name.find('\0') != std::string::npos) {
      if (err) *err = path + ": invalid field name in payload";
      return false;
    }
    if (field.sampling < kVolumeSamplingCenter ||
        field.sampling > kVolumeSamplingFaceZ) {
      if (err) *err = path + ": field '" + field.name +
                           "': unsupported sampling mode";
      return false;
    }
    if (field.dims[0] <= 0 || field.dims[1] <= 0 || field.dims[2] <= 0) {
      if (err) *err = path + ": field '" + field.name +
                           "': dimensions must be positive";
      return false;
    }
    if (!(field.voxel_size.x > 0.0) || !(field.voxel_size.y > 0.0) ||
        !(field.voxel_size.z > 0.0)) {
      if (err) *err = path + ": field '" + field.name +
                           "': voxel size must be positive";
      return false;
    }
    if (field.values.size() != field.sample_count()) {
      if (err) *err = path + ": field '" + field.name +
                           "': sample count does not match dimensions";
      return false;
    }
    push_u32(&data, static_cast<uint32_t>(field.name.size()));
    for (char c : field.name)
      data.push_back(static_cast<unsigned char>(c));
    data.push_back(static_cast<unsigned char>(field.sampling));
    push_f64(&data, field.origin.x);
    push_f64(&data, field.origin.y);
    push_f64(&data, field.origin.z);
    push_f64(&data, field.voxel_size.x);
    push_f64(&data, field.voxel_size.y);
    push_f64(&data, field.voxel_size.z);
    for (int axis = 0; axis < 3; ++axis) push_i32(&data, field.dims[axis]);
    for (float v : field.values) push_f32(&data, v);
  }
  std::FILE* f = std::fopen(path.c_str(), "wb");
  if (!f) {
    if (err) *err = path + ": cannot create volume payload";
    return false;
  }
  const size_t written =
      data.empty() ? 0 : std::fwrite(data.data(), 1, data.size(), f);
  const bool ok = written == data.size() && std::fflush(f) == 0;
  const bool closed = std::fclose(f) == 0;
  if (!ok || !closed) {
    if (err) *err = path + ": failed writing volume payload";
    return false;
  }
  return true;
}

bool load_volume_payload(const std::string& path, PlanVolumePayload* out,
                         std::string* err) {
  if (err) err->clear();
  if (!out) {
    if (err) *err = path + ": null volume payload destination";
    return false;
  }
  std::vector<unsigned char> data;
  if (!read_file(path, &data, err)) return false;
  Reader r(data, path, err);
  if (!r.need(kMagicSize) ||
      std::memcmp(data.data(), kMagic, kMagicSize) != 0)
    return r.fail("not a TETOPATH-VOL 1 volume payload");
  r.bytes(kMagicSize);
  if (!r.need(8)) return r.fail("truncated volume header");
  const uint32_t version = r.u32();
  if (version != kVolumePayloadVersion)
    return r.fail("unsupported volume payload version " +
                  std::to_string(version));
  const uint32_t count = r.u32();
  if (count == 0 || count > kVolumeMaxFields)
    return r.fail("volume field count must be 1..64");

  PlanVolumePayload loaded;
  loaded.source = path;
  for (uint32_t fi = 0; fi < count; ++fi) {
    if (!r.need(4)) return r.fail("truncated field name length");
    const uint32_t name_length = r.u32();
    if (name_length == 0 || name_length > kVolumeMaxNameLength)
      return r.fail("field name length must be 1..256");
    if (!r.need(name_length + 1)) return r.fail("truncated field header");
    const unsigned char* name_bytes = r.bytes(name_length);
    VolumeField field;
    field.name.assign(reinterpret_cast<const char*>(name_bytes), name_length);
    if (field.name.find('\0') != std::string::npos)
      return r.fail("field name contains a NUL byte");
    for (const VolumeField& prior : loaded.fields)
      if (prior.name == field.name)
        return r.fail("duplicate field name '" + field.name + "'");
    field.sampling = r.u8();
    if (field.sampling < kVolumeSamplingCenter ||
        field.sampling > kVolumeSamplingFaceZ)
      return r.fail("field '" + field.name + "': unsupported sampling mode " +
                    std::to_string(field.sampling));
    if (!r.need(6 * 8 + 3 * 4)) return r.fail("truncated field grid header");
    field.origin = Vec3(r.f64(), r.f64(), r.f64());
    field.voxel_size = Vec3(r.f64(), r.f64(), r.f64());
    for (int axis = 0; axis < 3; ++axis) field.dims[axis] = r.i32();
    if (field.dims[0] <= 0 || field.dims[1] <= 0 || field.dims[2] <= 0)
      return r.fail("field '" + field.name + "': dimensions must be positive");
    if (!(field.voxel_size.x > 0.0) || !(field.voxel_size.y > 0.0) ||
        !(field.voxel_size.z > 0.0))
      return r.fail("field '" + field.name + "': voxel size must be positive");
    uint64_t samples = 1;
    for (int axis = 0; axis < 3; ++axis) {
      const uint64_t d = uint64_t(field.dims[axis]);
      if (samples > std::numeric_limits<uint64_t>::max() / d)
        return r.fail("field '" + field.name + "': dimensions overflow");
      samples *= d;
    }
    if (samples > uint64_t(r.remaining() / sizeof(float)))
      return r.fail("field '" + field.name + "': truncated sample values");
    field.values.resize(size_t(samples));
    for (uint64_t i = 0; i < samples; ++i) field.values[size_t(i)] = r.f32();
    loaded.fields.push_back(std::move(field));
  }
  if (r.remaining() != 0)
    return r.fail("payload has " + std::to_string(r.remaining()) +
                  " trailing bytes");
  volume_field_bounds(loaded.fields.front(), &loaded.bounds_min,
                      &loaded.bounds_max);
  *out = std::move(loaded);
  return true;
}

}  // namespace tetopath
