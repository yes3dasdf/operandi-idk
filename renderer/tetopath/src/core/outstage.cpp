#include "tetopath/outstage.h"

#include <cctype>
#include <vector>

#include "tetopath/atrous.h"
#include "tetopath/exr.h"
#include "tetopath/post.h"
#include "tetopath/render.h"

namespace tetopath {
namespace {

bool ends_with_ci(const std::string& s, const std::string& suffix) {
  if (s.size() < suffix.size()) return false;
  const size_t at = s.size() - suffix.size();
  for (size_t i = 0; i < suffix.size(); ++i) {
    const unsigned char a = static_cast<unsigned char>(s[at + i]);
    const unsigned char b = static_cast<unsigned char>(suffix[i]);
    if (std::tolower(a) != std::tolower(b)) return false;
  }
  return true;
}

bool write_data_pass(const RenderFrame& frame, const AovPass& pass,
                     std::string* err) {
  const int w = frame.width;
  const int h = frame.height;
  const AovBuffers& aovs = *frame.aovs;
  if (pass.channel <= kAovBeauty || pass.channel >= kAovCount) {
    if (err) *err = "unknown AOV channel in plan";
    return false;
  }
  const char* name = aov_channel_name(pass.channel);

  const unsigned bit = 1u << (pass.channel - 1);
  if ((aovs.mask & bit) == 0) {
    if (err)
      *err = std::string("data pass ") + name +
             " was not rendered (mask lacks its bit)";
    return false;
  }

  switch (pass.channel) {
    case kAovNormal:
      return write_exr_rgb(pass.path, w, h, aovs.normal, err);
    case kAovDepth:
      return write_exr_scalar(pass.path, w, h, aovs.depth, "Z", err);
    case kAovMaterial:
      return write_exr_scalar(pass.path, w, h, aovs.material, "material", err);
    case kAovAlbedo:
      return write_exr_rgb(pass.path, w, h, aovs.albedo, err);
    case kAovNoise:
      return write_exr_scalar(pass.path, w, h, aovs.noise, "noise", err);
    case kAovVolumeDepth:
      return write_exr_scalar(pass.path, w, h, aovs.volume_depth,
                              "volumeDepth", err);
    case kAovDensity:
      return write_exr_scalar(pass.path, w, h, aovs.density, "density", err);
    case kAovTemperature:
      return write_exr_scalar(pass.path, w, h, aovs.temperature,
                              "temperature", err);
    case kAovFlame:
      return write_exr_scalar(pass.path, w, h, aovs.flame, "flame", err);
    case kAovMotion: {
      // Screen-space motion is two components; the minimal EXR writer takes
      // RGB, so the y component rides in G and B stays zero. This matches the
      // reference's float4 motion guide (x, y, 0, 0).
      std::vector<float> rgb(size_t(w) * size_t(h) * 3, 0.0f);
      for (size_t i = 0; i < size_t(w) * size_t(h); ++i) {
        rgb[i * 3 + 0] = aovs.motion[i * 2 + 0];
        rgb[i * 3 + 1] = aovs.motion[i * 2 + 1];
      }
      return write_exr_rgb(pass.path, w, h, rgb, err);
    }
    case kAovPosition:
      return write_exr_rgb(pass.path, w, h, aovs.position, err);
    default:
      if (err) *err = "unknown AOV channel in plan";
      return false;
  }
}

}  // namespace

bool write_render_files(const Scene& scene, const AovPlan& plan,
                        const RenderFrame& frame, std::string* display,
                        std::string* err) {
  if (err) err->clear();
  if (display) display->clear();

  if (!frame.linear || frame.width <= 0 || frame.height <= 0) {
    if (err) *err = "render frame is empty or has an invalid size";
    return false;
  }
  if (plan.beauty_path.empty()) {
    if (err) *err = "pass plan has no beauty path";
    return false;
  }

  const int w = frame.width;
  const int h = frame.height;
  const bool beauty_exr = ends_with_ci(plan.beauty_path, ".exr");

  if (beauty_exr) {
    // Raw linear HDR: exposure/display are host settings and must not be baked
    // into a linear plate.
    std::vector<float> linear(frame.linear, frame.linear + size_t(w) * h * 3);
    if (!write_exr_rgb(plan.beauty_path, w, h, linear, err)) return false;
    if (display) *display = "linear EXR";
  } else {
    PostSettings post;
    std::string post_err;
    if (!build_post_settings(scene, &post, &post_err)) {
      if (err) *err = post_err;
      return false;
    }
    // PC4/PC7: fog consumes the depth pass, and height falloff also consumes
    // the world-position pass. The supervisor requests them whenever Fog is
    // enabled; a frame without a matching plane is a named refusal rather than
    // an unfogged image that claims the layer ran.
    AtrousGuides guides;
    if (post_requires_depth(post)) {
      if (!frame.aovs || !(frame.aovs->mask & kAovBitDepth) ||
          frame.aovs->width != w || frame.aovs->height != h) {
        if (err) {
          *err = "Fog requires the depth pass at the film extent; render "
                 "through the supervisor (depth is requested automatically)";
        }
        return false;
      }
      guides.depth = frame.aovs->depth.data();
      guides.width = w;
      guides.height = h;
      if (post_requires_position(post)) {
        if (!(frame.aovs->mask & kAovBitPosition)) {
          if (err) {
            *err = "Fog height falloff requires the world-position pass at "
                   "the film extent; render through the supervisor";
          }
          return false;
        }
        guides.position = frame.aovs->position.data();
      }
    }
    std::vector<unsigned char> bytes(size_t(w) * h * 3);
    apply_post(frame.linear, w, h, post, &guides, bytes.data());
    if (!write_tga(plan.beauty_path, w, h, bytes.data(), err)) return false;
    if (display) *display = "display " + post.display;
  }

  for (const AovPass& pass : plan.passes) {
    if (pass.channel == kAovBeauty) continue;
    if (pass.channel <= kAovBeauty || pass.channel >= kAovCount) {
      if (err) *err = "unknown AOV channel in plan";
      return false;
    }
    if (!frame.aovs) {
      if (err)
        *err = std::string("data pass ") + aov_channel_name(pass.channel) +
               " requested without AOV buffers";
      return false;
    }
    if (frame.aovs->width != w || frame.aovs->height != h) {
      if (err) {
        *err = "AOV buffers are " + std::to_string(frame.aovs->width) + "x" +
               std::to_string(frame.aovs->height) + ", frame is " +
               std::to_string(w) + "x" + std::to_string(h);
      }
      return false;
    }
    if (!write_data_pass(frame, pass, err)) return false;
  }
  return true;
}

}  // namespace tetopath
