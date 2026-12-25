#pragma once

/// @file
/// @brief Cached 2x HiDPI RGBA8 PNG gutter icons for breakpoints and the active debug execution line.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <huxerui/resource.h>

namespace huxerui::ide::ui {

namespace gutter_png {

inline ImageAsset EncodeRgbaPngAsset(
    std::uint32_t width,
    std::uint32_t height,
    const std::vector<std::uint8_t>& rgba,
    float scale
) {
  auto crc32_calc = [](const std::uint8_t* data, std::size_t len) -> std::uint32_t {
    std::uint32_t c = 0xFFFFFFFFU;
    for (std::size_t i = 0; i < len; ++i) {
      c ^= data[i];
      for (int k = 0; k < 8; ++k) {
        c = (c & 1U) ? (0xEDB88320U ^ (c >> 1)) : (c >> 1);
      }
    }
    return c ^ 0xFFFFFFFFU;
  };
  auto push_be32 = [](std::vector<std::uint8_t>& out, std::uint32_t v) {
    out.push_back(static_cast<std::uint8_t>((v >> 24) & 0xFFU));
    out.push_back(static_cast<std::uint8_t>((v >> 16) & 0xFFU));
    out.push_back(static_cast<std::uint8_t>((v >> 8) & 0xFFU));
    out.push_back(static_cast<std::uint8_t>(v & 0xFFU));
  };
  auto push_chunk = [&](std::vector<std::uint8_t>& out, const char type[4], const std::vector<std::uint8_t>& payload) {
    push_be32(out, static_cast<std::uint32_t>(payload.size()));
    const std::size_t type_start = out.size();
    out.insert(out.end(), type, type + 4);
    out.insert(out.end(), payload.begin(), payload.end());
    const std::uint32_t crc = crc32_calc(out.data() + type_start, out.size() - type_start);
    push_be32(out, crc);
  };

  std::vector<std::uint8_t> raw;
  raw.reserve(height * (1 + width * 4));
  for (std::uint32_t y = 0; y < height; ++y) {
    raw.push_back(0);
    const std::size_t row_off = static_cast<std::size_t>(y) * width * 4;
    raw.insert(raw.end(), rgba.begin() + static_cast<std::ptrdiff_t>(row_off),
               rgba.begin() + static_cast<std::ptrdiff_t>(row_off + width * 4));
  }

  std::vector<std::uint8_t> zlib;
  zlib.reserve(raw.size() + 16);
  zlib.push_back(0x78);
  zlib.push_back(0x01);
  zlib.push_back(0x01);
  const std::uint16_t len16 = static_cast<std::uint16_t>(raw.size());
  const std::uint16_t nlen16 = static_cast<std::uint16_t>(~len16);
  zlib.push_back(static_cast<std::uint8_t>(len16 & 0xFFU));
  zlib.push_back(static_cast<std::uint8_t>((len16 >> 8) & 0xFFU));
  zlib.push_back(static_cast<std::uint8_t>(nlen16 & 0xFFU));
  zlib.push_back(static_cast<std::uint8_t>((nlen16 >> 8) & 0xFFU));
  zlib.insert(zlib.end(), raw.begin(), raw.end());
  std::uint32_t s1 = 1;
  std::uint32_t s2 = 0;
  for (std::uint8_t b : raw) {
    s1 = (s1 + b) % 65521U;
    s2 = (s2 + s1) % 65521U;
  }
  push_be32(zlib, (s2 << 16) | s1);

  std::vector<std::uint8_t> png = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};
  std::vector<std::uint8_t> ihdr;
  push_be32(ihdr, width);
  push_be32(ihdr, height);
  ihdr.push_back(8);
  ihdr.push_back(6);
  ihdr.push_back(0);
  ihdr.push_back(0);
  ihdr.push_back(0);
  push_chunk(png, "IHDR", ihdr);
  push_chunk(png, "IDAT", zlib);
  push_chunk(png, "IEND", {});

  return ImageAsset::CopyEncoded(
      std::span<const std::byte>(reinterpret_cast<const std::byte*>(png.data()), png.size()), scale);
}

} // namespace gutter_png

/// Resolves a cached 2x HiDPI gutter marker `ImageAsset` for CodeEditor's `EditorIconProvider`.
inline std::optional<ImageAsset> ResolveDebugGutterImageAsset(std::string_view icon_id) {
  static const std::map<std::string, ImageAsset, std::less<>> kCache = [] {
    constexpr std::uint32_t kS = 28;
    constexpr float kC = 14.0F;
    auto make_icon = [&](const std::function<void(float, float, float&, float&, float&, float&)>& shader) {
      std::vector<std::uint8_t> rgba(kS * kS * 4, 0);
      for (std::uint32_t y = 0; y < kS; ++y) {
        for (std::uint32_t x = 0; x < kS; ++x) {
          float r = 0.0F, g = 0.0F, b = 0.0F, a = 0.0F;
          shader(static_cast<float>(x) + 0.5F, static_cast<float>(y) + 0.5F, r, g, b, a);
          const std::size_t off = (static_cast<std::size_t>(y) * kS + x) * 4;
          rgba[off + 0] = static_cast<std::uint8_t>(std::clamp(r, 0.0F, 1.0F) * 255.0F + 0.5F);
          rgba[off + 1] = static_cast<std::uint8_t>(std::clamp(g, 0.0F, 1.0F) * 255.0F + 0.5F);
          rgba[off + 2] = static_cast<std::uint8_t>(std::clamp(b, 0.0F, 1.0F) * 255.0F + 0.5F);
          rgba[off + 3] = static_cast<std::uint8_t>(std::clamp(a, 0.0F, 1.0F) * 255.0F + 0.5F);
        }
      }
      return gutter_png::EncodeRgbaPngAsset(kS, kS, rgba, 2.0F);
    };

    auto smooth_step = [](float edge, float val) { return std::clamp(edge - val + 0.5F, 0.0F, 1.0F); };
    auto blend = [](float& dr, float& dg, float& db, float& da, float sr, float sg, float sb, float sa) {
      const float inv = 1.0F - sa;
      const float out_a = sa + da * inv;
      if (out_a > 1e-4F) {
        dr = (sr * sa + dr * da * inv) / out_a;
        dg = (sg * sa + dg * da * inv) / out_a;
        db = (sb * sa + db * da * inv) / out_a;
        da = out_a;
      }
    };
    auto in_arrow = [](float x, float y, float x0, float x_mid, float x1) -> bool {
      const float dy = std::abs(y - kC);
      if (x >= x0 && x < x_mid) {
        return dy <= 4.2F;
      }
      if (x >= x_mid && x <= x1) {
        const float t = (x - x_mid) / std::max(0.1F, x1 - x_mid);
        return dy <= (1.0F - t) * 8.6F;
      }
      return false;
    };

    std::map<std::string, ImageAsset, std::less<>> out;
    out.emplace("debug.bp.verified", make_icon([&](float x, float y, float& r, float& g, float& b, float& a) {
                  const float d = std::hypot(x - kC, y - kC);
                  const float cov = smooth_step(8.8F, d);
                  if (cov > 0.0F) {
                    const bool rim = d > 7.4F;
                    blend(r, g, b, a, rim ? 0.75F : 0.90F, rim ? 0.14F : 0.22F, rim ? 0.14F : 0.21F, cov);
                  }
                }));
    out.emplace("debug.bp.unverified", make_icon([&](float x, float y, float& r, float& g, float& b, float& a) {
                  const float d = std::hypot(x - kC, y - kC);
                  const float fill_cov = smooth_step(8.4F, d);
                  if (fill_cov > 0.0F) {
                    blend(r, g, b, a, 0.58F, 0.64F, 0.72F, fill_cov * 0.18F);
                  }
                  const float ring = std::clamp(1.6F - std::abs(d - 7.3F), 0.0F, 1.0F);
                  if (ring > 0.0F) {
                    blend(r, g, b, a, 0.58F, 0.64F, 0.72F, ring * 0.95F);
                  }
                }));
    out.emplace("debug.bp.disabled", make_icon([&](float x, float y, float& r, float& g, float& b, float& a) {
                  const float d = std::hypot(x - kC, y - kC);
                  const float cov = smooth_step(8.4F, d);
                  if (cov > 0.0F) {
                    blend(r, g, b, a, 0.58F, 0.64F, 0.72F, cov * 0.52F);
                  }
                }));
    out.emplace("debug.bp.conditional", make_icon([&](float x, float y, float& r, float& g, float& b, float& a) {
                  const float d = std::hypot(x - kC, y - kC);
                  const float cov = smooth_step(9.2F, d);
                  if (cov > 0.0F) {
                    blend(r, g, b, a, 0.90F, 0.22F, 0.21F, cov);
                  }
                  if (x >= 9.0F && x <= 19.0F && (std::abs(y - 11.8F) <= 1.25F || std::abs(y - 16.2F) <= 1.25F)) {
                    blend(r, g, b, a, 1.0F, 1.0F, 1.0F, 0.96F);
                  }
                }));
    out.emplace("debug.bp.logpoint", make_icon([&](float x, float y, float& r, float& g, float& b, float& a) {
                  const float md = std::abs(x - kC) + std::abs(y - kC);
                  const float cov = smooth_step(9.8F, md);
                  if (cov > 0.0F) {
                    blend(r, g, b, a, 0.58F, 0.20F, 0.92F, cov);
                  }
                }));
    out.emplace("debug.pc", make_icon([&](float x, float y, float& r, float& g, float& b, float& a) {
                  if (in_arrow(x, y, 4.0F, 14.5F, 24.5F)) {
                    blend(r, g, b, a, 0.96F, 0.62F, 0.05F, 0.98F);
                  }
                }));
    out.emplace("debug.pc.bp", make_icon([&](float x, float y, float& r, float& g, float& b, float& a) {
                  const float d = std::hypot(x - 12.2F, y - kC);
                  const float cov = smooth_step(8.8F, d);
                  if (cov > 0.0F) {
                    blend(r, g, b, a, 0.90F, 0.22F, 0.21F, cov);
                  }
                  if (in_arrow(x, y, 7.5F, 15.8F, 25.0F)) {
                    blend(r, g, b, a, 0.98F, 0.80F, 0.08F, 0.98F);
                  }
                }));
    return out;
  }();

  if (const auto it = kCache.find(icon_id); it != kCache.end()) {
    return it->second;
  }
  return std::nullopt;
}

} // namespace huxerui::ide::ui
