#pragma once

#include "keel/array.h"
#include "keel/math.h"

namespace guikit::native::mipmap_detail {

struct LinPremulPx {
    keel::f32 r{0.0f};
    keel::f32 g{0.0f};
    keel::f32 b{0.0f};
    keel::f32 a{0.0f};
};

struct MipLevel {
    keel::u32 width{0u};
    keel::u32 height{0u};
    keel::Array<keel::u32> premulRgba{};
};

[[nodiscard]] inline keel::f32 SrgbByteToLinear(keel::u8 u) noexcept {
    struct SrgbToLinearLut {
        keel::f32 table[256]{};
        SrgbToLinearLut() noexcept {
            for (keel::u32 i = 0u; i < 256u; ++i) {
                const keel::f32 s = keel::as<keel::f32>(i) / 255.0f;
                table[i] = (s <= 0.04045f)
                    ? (s / 12.92f)
                    : keel::pow((s + 0.055f) / 1.055f, 2.4f);
            }
        }
    };
    static const SrgbToLinearLut kLut{};
    return kLut.table[u];
}

[[nodiscard]] inline keel::f32 LinearToSrgb01(keel::f32 lin) noexcept {
    const keel::f32 c = keel::clamp(lin, 0.0f, 1.0f);
    const keel::f32 s = (c <= 0.0031308f)
        ? (c * 12.92f)
        : (1.055f * keel::pow(c, 1.0f / 2.4f) - 0.055f);
    return keel::clamp(s, 0.0f, 1.0f);
}

[[nodiscard]] inline keel::u32 PackRgba(keel::u8 r, keel::u8 g, keel::u8 b, keel::u8 a) noexcept {
    return keel::as<keel::u32>(r) |
           (keel::as<keel::u32>(g) << 8u) |
           (keel::as<keel::u32>(b) << 16u) |
           (keel::as<keel::u32>(a) << 24u);
}

[[nodiscard]] inline keel::u8 RoundByte01(keel::f32 v) noexcept {
    const keel::f32 c = keel::clamp(v, 0.0f, 1.0f);
    return keel::as<keel::u8>(keel::floor(c * 255.0f + 0.5f));
}

/// Generates a full gamma-correct (linear-light) premultiplied RGBA mipmap chain down to 1x1.
/// Handles both power-of-two and odd non-power-of-two dimensions using exact polyphase box weights.
/// Emits `(level, levelWidth, levelHeight, premulRgbaRef)` for each level starting at 0.
template <typename EmitFn>
inline void GeneratePremultipliedMipChain(
    keel::ArrayRef<keel::u32> srcStraightRgba,
    keel::u32 width,
    keel::u32 height,
    EmitFn&& emitLevel
) {
    const keel::usize srcCount = keel::as<keel::usize>(width) * keel::as<keel::usize>(height);
    if (width == 0u || height == 0u || srcStraightRgba.size() < srcCount) {
        return;
    }

    keel::Array<LinPremulPx> curr;
    curr.resize(srcCount);
    keel::Array<LinPremulPx> next;
    keel::Array<keel::u32> out;
    out.resize(srcCount);

    // Level 0: preserve opaque pixels bit-exact; premultiply translucent pixels in sRGB for upload
    // while seeding the working buffer in linear premultiplied space for mip downsampling.
    for (keel::usize i = 0u; i < srcCount; ++i) {
        const keel::u32 px = srcStraightRgba[i];
        const keel::u8 r = keel::as<keel::u8>(px & 0xFFu);
        const keel::u8 g = keel::as<keel::u8>((px >> 8u) & 0xFFu);
        const keel::u8 b = keel::as<keel::u8>((px >> 16u) & 0xFFu);
        const keel::u8 a = keel::as<keel::u8>((px >> 24u) & 0xFFu);

        const keel::f32 af = keel::as<keel::f32>(a) / 255.0f;
        curr[i] = LinPremulPx{
            SrgbByteToLinear(r) * af,
            SrgbByteToLinear(g) * af,
            SrgbByteToLinear(b) * af,
            af
        };

        if (a == 255u) {
            out[i] = px;
        } else if (a == 0u) {
            out[i] = 0u;
        } else {
            const keel::u8 pr = keel::min(a, keel::as<keel::u8>(keel::floor(keel::as<keel::f32>(r) * af + 0.5f)));
            const keel::u8 pg = keel::min(a, keel::as<keel::u8>(keel::floor(keel::as<keel::f32>(g) * af + 0.5f)));
            const keel::u8 pb = keel::min(a, keel::as<keel::u8>(keel::floor(keel::as<keel::f32>(b) * af + 0.5f)));
            out[i] = PackRgba(pr, pg, pb, a);
        }
    }

    emitLevel(0u, width, height, out.as_ref());

    keel::u32 w = width;
    keel::u32 h = height;
    keel::u32 level = 0u;
    while (w > 1u || h > 1u) {
        const keel::u32 nw = keel::max(1u, w >> 1u);
        const keel::u32 nh = keel::max(1u, h >> 1u);
        ++level;

        const keel::usize dstCount = keel::as<keel::usize>(nw) * keel::as<keel::usize>(nh);
        next.resize(dstCount);
        out.resize(dstCount);

        const bool oddW = (w > 1u) && ((w & 1u) != 0u);
        const bool oddH = (h > 1u) && ((h & 1u) != 0u);
        const keel::f32 invW = 1.0f / keel::as<keel::f32>(w);
        const keel::f32 invH = 1.0f / keel::as<keel::f32>(h);

        for (keel::u32 y = 0u; y < nh; ++y) {
            keel::u32 sy[3]{0u, 0u, 0u};
            keel::f32 wy[3]{0.0f, 0.0f, 0.0f};
            keel::u32 nyTaps = 1u;
            if (h == 1u) {
                sy[0] = 0u;
                wy[0] = 1.0f;
            } else if (!oddH) {
                nyTaps = 2u;
                sy[0] = y * 2u;
                sy[1] = y * 2u + 1u;
                wy[0] = 0.5f;
                wy[1] = 0.5f;
            } else {
                nyTaps = 3u;
                sy[0] = y * 2u;
                sy[1] = y * 2u + 1u;
                sy[2] = y * 2u + 2u;
                wy[0] = keel::as<keel::f32>(nh - y) * invH;
                wy[1] = keel::as<keel::f32>(nh) * invH;
                wy[2] = keel::as<keel::f32>(y + 1u) * invH;
            }

            const keel::usize dstRow = keel::as<keel::usize>(y) * keel::as<keel::usize>(nw);
            for (keel::u32 x = 0u; x < nw; ++x) {
                keel::u32 sx[3]{0u, 0u, 0u};
                keel::f32 wx[3]{0.0f, 0.0f, 0.0f};
                keel::u32 nxTaps = 1u;
                if (w == 1u) {
                    sx[0] = 0u;
                    wx[0] = 1.0f;
                } else if (!oddW) {
                    nxTaps = 2u;
                    sx[0] = x * 2u;
                    sx[1] = x * 2u + 1u;
                    wx[0] = 0.5f;
                    wx[1] = 0.5f;
                } else {
                    nxTaps = 3u;
                    sx[0] = x * 2u;
                    sx[1] = x * 2u + 1u;
                    sx[2] = x * 2u + 2u;
                    wx[0] = keel::as<keel::f32>(nw - x) * invW;
                    wx[1] = keel::as<keel::f32>(nw) * invW;
                    wx[2] = keel::as<keel::f32>(x + 1u) * invW;
                }

                LinPremulPx acc{};
                for (keel::u32 ky = 0u; ky < nyTaps; ++ky) {
                    const keel::usize srcRow = keel::as<keel::usize>(sy[ky]) * keel::as<keel::usize>(w);
                    const keel::f32 wyv = wy[ky];
                    for (keel::u32 kx = 0u; kx < nxTaps; ++kx) {
                        const keel::f32 wt = wyv * wx[kx];
                        const LinPremulPx& p = curr[srcRow + sx[kx]];
                        acc.r += p.r * wt;
                        acc.g += p.g * wt;
                        acc.b += p.b * wt;
                        acc.a += p.a * wt;
                    }
                }

                const keel::usize dstIdx = dstRow + x;
                next[dstIdx] = acc;

                if (acc.a <= 1e-6f) {
                    out[dstIdx] = 0u;
                } else {
                    const keel::f32 invA = 1.0f / acc.a;
                    const keel::f32 rs = LinearToSrgb01(acc.r * invA);
                    const keel::f32 gs = LinearToSrgb01(acc.g * invA);
                    const keel::f32 bs = LinearToSrgb01(acc.b * invA);
                    const keel::u8 pa = RoundByte01(acc.a);
                    const keel::u8 pr = keel::min(pa, RoundByte01(rs * acc.a));
                    const keel::u8 pg = keel::min(pa, RoundByte01(gs * acc.a));
                    const keel::u8 pb = keel::min(pa, RoundByte01(bs * acc.a));
                    out[dstIdx] = PackRgba(pr, pg, pb, pa);
                }
            }
        }

        emitLevel(level, nw, nh, out.as_ref());
        keel::swap(curr, next);
        w = nw;
        h = nh;
    }
}

[[nodiscard]] inline keel::Array<MipLevel> BuildPremultipliedMipChain(
    keel::ArrayRef<keel::u32> srcStraightRgba,
    keel::u32 width,
    keel::u32 height
) {
    keel::Array<MipLevel> levels;
    GeneratePremultipliedMipChain(
        srcStraightRgba,
        width,
        height,
        [&](keel::u32 /*level*/, keel::u32 lw, keel::u32 lh, keel::ArrayRef<keel::u32> px) {
            MipLevel entry{};
            entry.width = lw;
            entry.height = lh;
            entry.premulRgba.resize(px.size());
            if (!px.empty()) {
                keel::mem_copy(entry.premulRgba.data(), px.data(), px.size() * sizeof(keel::u32));
            }
            levels.push_back(keel::move(entry));
        }
    );
    return levels;
}

} // namespace guikit::native::mipmap_detail
