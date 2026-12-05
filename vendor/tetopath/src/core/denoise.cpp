// tetopath — Intel Open Image Denoise backend (optional).
//
// OIDN is a runtime dependency, never a build requirement: the root CMake
// option TETO_ENABLE_OIDN defines TETOPATH_HAVE_OIDN and links the imported
// target. Without it this file is a stub and post.cpp keeps its bilateral
// fallback. The device/filter are created once per (device, quality, size,
// guide-set) and reused across progressive publishes.
#include "tetopath/denoise.h"

#include <chrono>
#include <cstring>
#include <mutex>

#if defined(TETOPATH_HAVE_OIDN) && TETOPATH_HAVE_OIDN
#include <OpenImageDenoise/oidn.h>
#endif

namespace tetopath {

bool denoise_available() {
#if defined(TETOPATH_HAVE_OIDN) && TETOPATH_HAVE_OIDN
  return true;
#else
  return false;
#endif
}

#if defined(TETOPATH_HAVE_OIDN) && TETOPATH_HAVE_OIDN

namespace {

struct Context {
  OIDNDevice device = nullptr;
  OIDNFilter filter = nullptr;
  OIDNBuffer image = nullptr;
  OIDNBuffer albedo = nullptr;
  OIDNBuffer normal = nullptr;
  int width = 0;
  int height = 0;
  bool guides = false;
  std::string key;
  std::string actual_device;
  std::string failed_key;
  std::string failed_error;
};

Context& context() {
  static Context c;
  return c;
}

std::mutex& context_mutex() {
  static std::mutex m;
  return m;
}

void release(Context* c) {
  if (c->filter) oidnReleaseFilter(c->filter);
  if (c->image) oidnReleaseBuffer(c->image);
  if (c->albedo) oidnReleaseBuffer(c->albedo);
  if (c->normal) oidnReleaseBuffer(c->normal);
  if (c->device) oidnReleaseDevice(c->device);
  c->filter = nullptr;
  c->image = nullptr;
  c->albedo = nullptr;
  c->normal = nullptr;
  c->device = nullptr;
  c->width = c->height = 0;
  c->guides = false;
  c->key.clear();
  c->actual_device.clear();
}

bool device_error(OIDNDevice device, const char* stage, std::string* err) {
  const char* message = nullptr;
  const OIDNError code = oidnGetDeviceError(device, &message);
  if (code == OIDN_ERROR_NONE) return true;
  if (err) {
    *err = std::string("OIDN ") + stage + ": " +
           (message && *message ? message : "unknown error");
  }
  return false;
}

bool device_type(const std::string& name, OIDNDeviceType* out, std::string* err) {
  if (name == "auto") {
    *out = OIDN_DEVICE_TYPE_DEFAULT;
  } else if (name == "cpu") {
    *out = OIDN_DEVICE_TYPE_CPU;
  } else if (name == "metal") {
    *out = OIDN_DEVICE_TYPE_METAL;
  } else {
    if (err) *err = "denoise.device: expected auto, cpu, or metal";
    return false;
  }
  return true;
}

bool quality_value(const std::string& name, int* out, std::string* err) {
  if (name == "fast") {
    *out = OIDN_QUALITY_FAST;
  } else if (name == "balanced") {
    *out = OIDN_QUALITY_BALANCED;
  } else if (name == "high") {
    *out = OIDN_QUALITY_HIGH;
  } else {
    if (err) *err = "denoise.quality: expected fast, balanced, or high";
    return false;
  }
  return true;
}

bool create_device(OIDNDeviceType type, OIDNDevice* out, std::string* err) {
  OIDNDevice device = oidnNewDevice(type);
  if (!device) {
    // A null device still leaves the last global error readable. Surface it:
    // release builds may omit a device family (the official macOS ARM64
    // package is Metal-only), and "unsupported device type" is actionable
    // where a bare "could not create" is not.
    const char* message = nullptr;
    (void)oidnGetDeviceError(nullptr, &message);
    if (err) {
      *err = "OIDN: could not create a device";
      if (message && *message) *err += std::string(": ") + message;
    }
    return false;
  }
  oidnSetDeviceInt(device, "verbose", 0);
  oidnCommitDevice(device);
  if (!device_error(device, "commit device", err)) {
    oidnReleaseDevice(device);
    return false;
  }
  *out = device;
  return true;
}

bool build(Context* c, const DenoiseSettings& settings, int w, int h,
           bool guides, std::string* err) {
  OIDNDeviceType type = OIDN_DEVICE_TYPE_DEFAULT;
  if (!device_type(settings.device, &type, err)) return false;
  int quality = OIDN_QUALITY_FAST;
  if (!quality_value(settings.quality, &quality, err)) return false;

  if (!create_device(type, &c->device, err)) {
    // "auto" is a preference, not a promise: if the fastest device cannot be
    // created, fall back to the CPU and report that fact in the status line.
    if (settings.device == "auto" && type != OIDN_DEVICE_TYPE_CPU) {
      if (!create_device(OIDN_DEVICE_TYPE_CPU, &c->device, err)) return false;
    } else {
      return false;
    }
  }

  const int actual_type = oidnGetDeviceInt(c->device, "type");
  c->actual_device = actual_type == OIDN_DEVICE_TYPE_METAL
                         ? "metal"
                         : (actual_type == OIDN_DEVICE_TYPE_CPU ? "cpu" : "gpu");

  const size_t bytes = size_t(w) * size_t(h) * 3 * sizeof(float);
  c->image = oidnNewBuffer(c->device, bytes);
  if (!c->image) {
    if (err) *err = "OIDN: could not allocate the image buffer";
    return false;
  }
  if (guides) {
    c->albedo = oidnNewBuffer(c->device, bytes);
    c->normal = oidnNewBuffer(c->device, bytes);
    if (!c->albedo || !c->normal) {
      if (err) *err = "OIDN: could not allocate the guide buffers";
      return false;
    }
  }

  c->filter = oidnNewFilter(c->device, "RT");
  if (!c->filter) {
    if (err) *err = "OIDN: could not create the RT filter";
    return false;
  }
  oidnSetFilterImage(c->filter, "color", c->image, OIDN_FORMAT_FLOAT3, w, h, 0, 0, 0);
  if (guides) {
    oidnSetFilterImage(c->filter, "albedo", c->albedo, OIDN_FORMAT_FLOAT3, w, h, 0, 0, 0);
    oidnSetFilterImage(c->filter, "normal", c->normal, OIDN_FORMAT_FLOAT3, w, h, 0, 0, 0);
    oidnSetFilterBool(c->filter, "cleanAux", false);
  }
  oidnSetFilterImage(c->filter, "output", c->image, OIDN_FORMAT_FLOAT3, w, h, 0, 0, 0);
  oidnSetFilterBool(c->filter, "hdr", true);
  oidnSetFilterInt(c->filter, "quality", quality);
  oidnCommitFilter(c->filter);
  if (!device_error(c->device, "commit filter", err)) return false;

  c->width = w;
  c->height = h;
  c->guides = guides;
  return true;
}

bool ensure(const DenoiseSettings& settings, int w, int h, bool guides,
            Context* c, std::string* err) {
  const std::string key = settings.device + "|" + settings.quality + "|" +
                          std::to_string(w) + "x" + std::to_string(h) + "|" +
                          (guides ? "guides" : "color");
  if (c->device && c->key == key) return true;
  if (key == c->failed_key) {
    if (err) *err = c->failed_error;
    return false;
  }

  release(c);
  if (!build(c, settings, w, h, guides, err)) {
    c->failed_key = key;
    c->failed_error = err ? *err : "OIDN setup failed";
    release(c);
    return false;
  }
  c->key = key;
  return true;
}

}  // namespace

bool denoise_apply(const float* color, int w, int h, const float* albedo,
                   const float* normal, const DenoiseSettings& settings,
                   float* out, std::string* status, std::string* err) {
  if (!color || !out || w <= 0 || h <= 0) {
    if (err) *err = "denoise: invalid image";
    return false;
  }
  const bool guides = albedo != nullptr && normal != nullptr;
  const size_t bytes = size_t(w) * size_t(h) * 3 * sizeof(float);

  std::lock_guard<std::mutex> lock(context_mutex());
  Context& c = context();
  if (!ensure(settings, w, h, guides, &c, err)) return false;

  std::memcpy(oidnGetBufferData(c.image), color, bytes);
  if (guides) {
    std::memcpy(oidnGetBufferData(c.albedo), albedo, bytes);
    std::memcpy(oidnGetBufferData(c.normal), normal, bytes);
  }

  const auto start = std::chrono::steady_clock::now();
  oidnExecuteFilter(c.filter);
  const auto end = std::chrono::steady_clock::now();
  if (!device_error(c.device, "execute", err)) {
    // A failed execution can leave the filter unusable; rebuild next time.
    release(&c);
    return false;
  }

  std::memcpy(out, oidnGetBufferData(c.image), bytes);
  if (status) {
    const double ms =
        std::chrono::duration<double, std::milli>(end - start).count();
    *status = c.actual_device + " " + settings.quality + " " +
              std::to_string(ms) + " ms" + (guides ? " +guides" : "");
  }
  return true;
}

#else  // !TETOPATH_HAVE_OIDN

bool denoise_apply(const float* color, int w, int h, const float* albedo,
                   const float* normal, const DenoiseSettings& settings,
                   float* out, std::string* status, std::string* err) {
  (void)color;
  (void)w;
  (void)h;
  (void)albedo;
  (void)normal;
  (void)settings;
  (void)out;
  (void)status;
  if (err) *err = "OIDN support was not compiled in";
  return false;
}

#endif

}  // namespace tetopath
