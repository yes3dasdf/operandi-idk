// tetopath — render-ready multi-field volume payload (TV0, doc 69 §5).
//
// `.tpvol` is the renderer's dense-grid container. It is deliberately close to
// `tetosim`'s `.tetov` frame so an adapter can translate a plume cache by
// renaming and validating fields, not by resampling. Unlike `.tvox` (the OSL
// `texture3d` image format) it carries *named* fields and MAC sampling, so a
// volume is never mistaken for a single RGBA image.
//
// Layout: little-endian, no compression, deterministic.
//
//   magic       "TETOPATHVOL1"     12 bytes
//   version     uint32             1
//   fieldCount  uint32             <= 64
//   per field:
//     nameLength uint32            <= 256, UTF-8, no NUL
//     name       char[nameLength]
//     sampling   uint8             0 center, 1 faceX, 2 faceY, 3 faceZ
//     origin     float64[3]        world position of sample (0,0,0)
//     voxelSize  float64[3]
//     dims       int32[3]
//     values     float32[dims.x*dims.y*dims.z]   x-fastest
//
// `origin` is the sample origin: the center of cell (0,0,0) for center
// sampling, or the center of the first face on the sampled axis for a MAC
// component. It is not the cell corner.
#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "tetopath/vec.h"

namespace tetopath {

constexpr uint32_t kVolumePayloadVersion = 1;
constexpr size_t kVolumeMaxFields = 64;
constexpr size_t kVolumeMaxNameLength = 256;

// Sampling codes mirror tetosim::Sampling and the `.tetov` wire values.
enum VolumeSampling {
  kVolumeSamplingCenter = 0,
  kVolumeSamplingFaceX = 1,
  kVolumeSamplingFaceY = 2,
  kVolumeSamplingFaceZ = 3,
};

struct VolumeField {
  std::string name;
  int sampling = kVolumeSamplingCenter;
  Vec3 origin;
  Vec3 voxel_size{1, 1, 1};
  int dims[3] = {0, 0, 0};
  std::vector<float> values;  // x-fastest

  size_t sample_count() const {
    if (dims[0] <= 0 || dims[1] <= 0 || dims[2] <= 0) return 0;
    return size_t(dims[0]) * size_t(dims[1]) * size_t(dims[2]);
  }
};

struct PlanVolumePayload {
  std::string source;  // resolved path, reported in plan/stats but never read again
  std::vector<VolumeField> fields;
  // Derived from the first field while loading. Fields with MAC sampling have
  // their own bounds; call `volume_field_bounds` for those.
  Vec3 bounds_min, bounds_max;

  int find_field(const std::string& name) const {
    for (size_t i = 0; i < fields.size(); ++i)
      if (fields[i].name == name) return int(i);
    return -1;
  }

  const VolumeField* field(const std::string& name) const {
    const int i = find_field(name);
    return i >= 0 ? &fields[size_t(i)] : nullptr;
  }
};

// World-space box occupied by a field's samples. Center axes extend half a
// voxel on either side of sample 0; a MAC axis starts at the first face and
// ends at the last face. Values outside the box are empty (never wrapped).
void volume_field_bounds(const VolumeField& field, Vec3* bounds_min,
                         Vec3* bounds_max);

// ── TV1 sampling helpers (docs/design/69 §7.1) ─────────────────────────────
//
// These are the exactness gates TV2 mirrors in MSL. They operate on a field's
// own grid, so a center-sampled role and a MAC role are never confused:
//
//   g = (p - origin) / voxel_size      // continuous grid coordinates
//
// `volume_sample` is trilinear in `g` and returns 0 for a point outside
// `[0, n-1]` on any axis. At the last valid cell the upper neighbour is clamped
// to the last sample, so the sample is continuous without wrap-around.
float volume_sample(const VolumeField& field, const Vec3& p);

// Slab clip of a ray against `[lo, hi]`. On success `t0`/`t1` bound the
// overlapping open interval; the caller clamps `t0` to 0 for a camera inside
// the box. Returns false when the ray misses or the box is entirely behind the
// origin (`t1 <= 0`). A zero direction component is treated as an inside/outside
// test on that axis.
bool volume_ray_box(const Vec3& origin, const Vec3& dir, const Vec3& lo,
                    const Vec3& hi, double* t0, double* t1);

// Planckian RGB (linear, normalized at 6500 K), clamped to 1000..40000 K.
// Shared by light temperature and volume emission; TV2 mirrors this curve.
Vec3 volume_planckian_rgb(double kelvin);

// Deterministic write/read pair. Both refuse malformed input loudly: bad
// magic/version, too many fields, empty or overlong names, unsupported
// sampling, non-positive dims/voxels, a value count that disagrees with dims,
// and trailing bytes. `err` is cleared on success.
bool write_volume_payload(const std::string& path,
                          const PlanVolumePayload& payload, std::string* err);
bool load_volume_payload(const std::string& path, PlanVolumePayload* out,
                         std::string* err);

bool is_volume_payload(const std::string& path);

// Substitute `%04d`/`%d` (and `%%`) in a payload path template. `frame` is the
// resolved frame index; an unknown placeholder is a loud error. A template
// with no placeholder is copied unchanged.
bool resolve_volume_frame_path(const std::string& templ, int frame,
                               std::string* out, std::string* err);

}  // namespace tetopath
