#include "guikit/native/gl_es3_canvas.hpp"

#include "gl_es3_loader.hpp"
#include "image_mipmap.hpp"
#include "guikit/backend/text_compositor.hpp"
#include "guikit/backend/vector_backend.hpp"
#include "guikit/core/assets.hpp"
#include "guikit/graphics/draw_list.hpp"
#include "guikit/graphics/image_cache.hpp"
#include "guikit/text/text_util.hpp"
#include "guikit/style/metrics.hpp"
#if (defined(GUIKIT_HAS_TEXT_ENGINE) && GUIKIT_HAS_TEXT_ENGINE) || (defined(GUIKIT_HAS_FREETYPE) && GUIKIT_HAS_FREETYPE)
#define GUIKIT_HAS_TEXT_RASTERIZER 1
#include "guikit/backend/text_engine.hpp"
#else
#define GUIKIT_HAS_TEXT_RASTERIZER 0
#endif
#include "keel/array.h"
#include "keel/format.h"
#include "keel/fs.h"
#include "keel/hash_map.h"
#include "keel/math.h"
#include "keel/small_array.h"
#include "keel/string.h"
#include "keel/utf8.h"

namespace guikit::native {

namespace {

using namespace detail;

struct QuadInstance {
    keel::f32 rx, ry, rw, rh;        // location 0: physical pixel rect (x, y, w, h)
    keel::f32 u0, v0, u1, v1;        // location 1: UVs (or p1.xy, p2.xy for Line mode)
    keel::f32 fr, fg, fb, fa;        // location 2: fill / tint RGBA [0..1]
    keel::f32 sr, sg, sb, sa;        // location 3: stroke RGBA [0..1]
    keel::f32 radius, strokeW, mode, extra; // location 4: params
};

struct TriVertex {
    keel::f32 x, y;
    keel::f32 r, g, b, a;
};

struct Tri3DGpu {
    keel::f32 x, y, depth;
    keel::u8 r, g, b, a;
};

struct Line3DGpu {
    keel::f32 x0, y0, z0, x1;
    keel::f32 y1, z1, widthPx;
    keel::u32 rgba; // Packed R | (G << 8) | (B << 16) | (A << 24)
};

[[nodiscard]] static inline keel::u32 PackColorRgba32(Color c) noexcept {
    return keel::u32(c.r) | (keel::u32(c.g) << 8u) | (keel::u32(c.b) << 16u) | (keel::u32(c.a) << 24u);
}

static constexpr keel::f32 kModeRoundRect   = 0.0f;
static constexpr keel::f32 kModeLine        = 1.0f;
static constexpr keel::f32 kModeTexture     = 2.0f;
static constexpr keel::f32 kModeGlyphR8     = 3.0f;
static constexpr keel::f32 kModeGlyphLcdRgb = 4.0f;
static constexpr keel::f32 kModeGlyphLcdBgr = 5.0f;
static constexpr keel::f32 kModeArc         = 6.0f;
static constexpr keel::f32 kModeShadow      = 7.0f;
static constexpr keel::f32 kModeTriangle    = 8.0f;

static constexpr keel::f32 kTexModeStraight = 0.0f;
static constexpr keel::f32 kTexModeMask     = 1.0f;
static constexpr keel::f32 kTexModePremul   = 2.0f;

static constexpr keel::u32 kAtlasSize    = 2048u;
static constexpr keel::u32 kLcdAtlasSize = 1024u;

static constexpr const char* kRectVertBody = R"GLSL(
layout(location = 0) in vec4 a_Rect;
layout(location = 2) in vec4 a_Fill;
layout(location = 3) in vec4 a_Stroke;
layout(location = 4) in vec4 a_Params;

uniform vec2 u_Viewport;

out vec2 v_LocalPx;
out vec2 v_HalfSize;
out vec2 v_ScreenPx;
out vec4 v_Fill;
out vec4 v_Stroke;
out vec2 v_RectParams;

void main() {
    vec2 corner;
    if (gl_VertexID == 0)      corner = vec2(0.0, 0.0);
    else if (gl_VertexID == 1) corner = vec2(1.0, 0.0);
    else if (gl_VertexID == 2) corner = vec2(1.0, 1.0);
    else if (gl_VertexID == 3) corner = vec2(0.0, 0.0);
    else if (gl_VertexID == 4) corner = vec2(1.0, 1.0);
    else                       corner = vec2(0.0, 1.0);

    float pad = (a_Params.x > 0.0 || a_Params.y > 0.0) ? 1.5 : 0.0;
    vec2 rectMin = a_Rect.xy - vec2(pad);
    vec2 rectSize = a_Rect.zw + vec2(pad * 2.0);
    vec2 posPx = rectMin + corner * rectSize;

    vec2 center = a_Rect.xy + a_Rect.zw * 0.5;
    v_HalfSize = a_Rect.zw * 0.5;
    v_LocalPx = posPx - center;
    v_ScreenPx = posPx;
    v_Fill = a_Fill;
    v_Stroke = a_Stroke;
    v_RectParams = a_Params.xy;

    vec2 ndc = (posPx / max(u_Viewport, vec2(1.0))) * 2.0 - 1.0;
    ndc.y = -ndc.y;
    gl_Position = vec4(ndc, 0.0, 1.0);
}
)GLSL";

static constexpr const char* kRectFragBody = R"GLSL(
in vec2 v_LocalPx;
in vec2 v_HalfSize;
in vec2 v_ScreenPx;
in vec4 v_Fill;
in vec4 v_Stroke;
in vec2 v_RectParams;

uniform int u_ClipCount;
uniform vec4 u_ClipRects[4];
uniform vec4 u_ClipRadii;

out vec4 FragColor;

float sdRoundedBox(vec2 p, vec2 b, float r) {
    float rr = min(r, min(b.x, b.y));
    vec2 q = abs(p) - b + vec2(rr);
    return min(max(q.x, q.y), 0.0) + length(max(q, 0.0)) - rr;
}

float clipRadiusAt(int idx) {
    if (idx == 0) return u_ClipRadii.x;
    if (idx == 1) return u_ClipRadii.y;
    if (idx == 2) return u_ClipRadii.z;
    return u_ClipRadii.w;
}

float computeRoundedClipCov() {
    float cov = 1.0;
    for (int i = 0; i < 4; ++i) {
        if (i >= u_ClipCount) break;
        float d = sdRoundedBox(v_ScreenPx - u_ClipRects[i].xy, u_ClipRects[i].zw, clipRadiusAt(i));
        cov = min(cov, 1.0 - smoothstep(-0.65, 0.65, d));
    }
    return cov;
}

void main() {
    float clipCov = 1.0;
    if (u_ClipCount > 0) {
        clipCov = computeRoundedClipCov();
        if (clipCov <= 0.001) discard;
    }

    float radius = v_RectParams.x;
    float strokeW = v_RectParams.y;
    if (radius <= 0.0 && strokeW <= 0.0) {
        FragColor = vec4(v_Fill.rgb, v_Fill.a * clipCov);
        return;
    }

    float d = sdRoundedBox(v_LocalPx, v_HalfSize, radius);
    float aa = 0.65;
    float outerCov = 1.0 - smoothstep(-aa, aa, d);
    if (outerCov <= 0.001) discard;

    if (strokeW > 0.0 && v_Stroke.a > 0.0) {
        float innerD = d + strokeW;
        float fillCov = 1.0 - smoothstep(-aa, aa, innerD);
        float borderCov = clamp(outerCov - fillCov, 0.0, 1.0);

        vec4 fillLayer = vec4(v_Fill.rgb * v_Fill.a, v_Fill.a) * fillCov;
        vec4 borderLayer = vec4(v_Stroke.rgb * v_Stroke.a, v_Stroke.a) * borderCov;
        vec4 combined = borderLayer + fillLayer * (1.0 - borderLayer.a);
        float finalA = combined.a * clipCov;
        if (finalA <= 0.001) discard;
        FragColor = vec4(combined.rgb / combined.a, finalA);
        return;
    }

    float alpha = v_Fill.a * outerCov * clipCov;
    if (alpha <= 0.001) discard;
    FragColor = vec4(v_Fill.rgb, alpha);
}
)GLSL";

static constexpr const char* kQuadVertBody = R"GLSL(
layout(location = 0) in vec4 a_Rect;
layout(location = 1) in vec4 a_Uv;
layout(location = 2) in vec4 a_Fill;
layout(location = 3) in vec4 a_Stroke;
layout(location = 4) in vec4 a_Params;

uniform vec2 u_Viewport;

out vec2 v_LocalPx;
out vec2 v_HalfSize;
out vec2 v_ScreenPx;
out vec4 v_Uv;
out vec4 v_Fill;
out vec4 v_Stroke;
out vec4 v_Params;

void main() {
    vec2 corner;
    if (gl_VertexID == 0)      corner = vec2(0.0, 0.0);
    else if (gl_VertexID == 1) corner = vec2(1.0, 0.0);
    else if (gl_VertexID == 2) corner = vec2(1.0, 1.0);
    else if (gl_VertexID == 3) corner = vec2(0.0, 0.0);
    else if (gl_VertexID == 4) corner = vec2(1.0, 1.0);
    else                       corner = vec2(0.0, 1.0);

    float mode = a_Params.z;
    vec2 posPx;
    if (mode > 2.5 && mode < 5.5) {
        // Modes 3..5 (FreeType Glyphs): a_Rect=(localX,localY,w,h), a_Stroke.xy=pivotPx, a_Params.xy=(cosA,sinA)
        vec2 pLocal = a_Rect.xy + corner * a_Rect.zw;
        vec2 rot = vec2(pLocal.x * a_Params.x - pLocal.y * a_Params.y,
                        pLocal.x * a_Params.y + pLocal.y * a_Params.x);
        posPx = a_Stroke.xy + rot;
    } else {
        float pad = (mode < 1.5 || mode > 5.5) ? 1.5 : 0.0;
        vec2 rectMin = a_Rect.xy - vec2(pad);
        vec2 rectSize = a_Rect.zw + vec2(pad * 2.0);
        posPx = rectMin + corner * rectSize;
    }

    vec2 center = a_Rect.xy + a_Rect.zw * 0.5;
    v_HalfSize = a_Rect.zw * 0.5;
    v_LocalPx = (mode > 0.5 && mode < 1.5) ? posPx : (posPx - center);
    v_ScreenPx = posPx;
    v_Uv = ((mode > 0.5 && mode < 1.5) || mode > 5.5) ? a_Uv : vec4(mix(a_Uv.xy, a_Uv.zw, corner), 0.0, 0.0);
    v_Fill = a_Fill;
    v_Stroke = a_Stroke;
    v_Params = a_Params;

    vec2 ndc = (posPx / max(u_Viewport, vec2(1.0))) * 2.0 - 1.0;
    ndc.y = -ndc.y;
    gl_Position = vec4(ndc, 0.0, 1.0);
}
)GLSL";

static constexpr const char* kQuadFragBody = R"GLSL(
in vec2 v_LocalPx;
in vec2 v_HalfSize;
in vec2 v_ScreenPx;
in vec4 v_Uv;
in vec4 v_Fill;
in vec4 v_Stroke;
in vec4 v_Params;

uniform sampler2D u_Tex;
uniform int u_ClipCount;
uniform vec4 u_ClipRects[4];
uniform vec4 u_ClipRadii;

#ifdef GUIKIT_DUAL_SOURCE_LCD
layout(location = 0, index = 0) out vec4 FragColor;
layout(location = 0, index = 1) out vec4 FragMask;
void emitQuadOut(vec3 rgb, float a) {
    FragColor = vec4(rgb, a);
    FragMask  = vec4(a);
}
#else
out vec4 FragColor;
void emitQuadOut(vec3 rgb, float a) {
    FragColor = vec4(rgb, a);
}
#endif

float sdRoundedBox(vec2 p, vec2 b, float r) {
    float rr = min(r, min(b.x, b.y));
    vec2 q = abs(p) - b + vec2(rr);
    return min(max(q.x, q.y), 0.0) + length(max(q, 0.0)) - rr;
}

float clipRadiusAt(int idx) {
    if (idx == 0) return u_ClipRadii.x;
    if (idx == 1) return u_ClipRadii.y;
    if (idx == 2) return u_ClipRadii.z;
    return u_ClipRadii.w;
}

float computeRoundedClipCov() {
    float cov = 1.0;
    for (int i = 0; i < 4; ++i) {
        if (i >= u_ClipCount) break;
        float d = sdRoundedBox(v_ScreenPx - u_ClipRects[i].xy, u_ClipRects[i].zw, clipRadiusAt(i));
        cov = min(cov, 1.0 - smoothstep(-0.65, 0.65, d));
    }
    return cov;
}

float sdSegment(vec2 p, vec2 a, vec2 b) {
    vec2 pa = p - a;
    vec2 ba = b - a;
    float denom = max(dot(ba, ba), 1e-6);
    float h = clamp(dot(pa, ba) / denom, 0.0, 1.0);
    return length(pa - ba * h);
}

float sdTriangle(vec2 p, vec2 p0, vec2 p1, vec2 p2) {
    vec2 e0 = p1 - p0;
    vec2 e1 = p2 - p1;
    vec2 e2 = p0 - p2;
    vec2 v0 = p - p0;
    vec2 v1 = p - p1;
    vec2 v2 = p - p2;
    vec2 pq0 = v0 - e0 * clamp(dot(v0, e0) / max(dot(e0, e0), 1e-6), 0.0, 1.0);
    vec2 pq1 = v1 - e1 * clamp(dot(v1, e1) / max(dot(e1, e1), 1e-6), 0.0, 1.0);
    vec2 pq2 = v2 - e2 * clamp(dot(v2, e2) / max(dot(e2, e2), 1e-6), 0.0, 1.0);
    float cross2 = e0.x * e2.y - e0.y * e2.x;
    if (abs(cross2) < 1e-5) {
        return min(min(length(pq0), length(pq1)), length(pq2));
    }
    float s = sign(cross2);
    vec2 d = min(min(
        vec2(dot(pq0, pq0), s * (v0.x * e0.y - v0.y * e0.x)),
        vec2(dot(pq1, pq1), s * (v1.x * e1.y - v1.y * e1.x))),
        vec2(dot(pq2, pq2), s * (v2.x * e2.y - v2.y * e2.x)));
    return -sqrt(d.x) * sign(d.y);
}

vec4 erfApprox(vec4 x) {
    vec4 s = sign(x);
    vec4 a = abs(x);
    x = 1.0 + (0.278393 + (0.230389 + 0.078108 * (a * a)) * a) * a;
    x *= x;
    return s - s / (x * x);
}

float roundedBoxShadowX(float x, float y, float sigma, float corner, vec2 halfSize) {
    float delta = min(halfSize.y - corner - abs(y), 0.0);
    float curved = halfSize.x - corner + sqrt(max(0.0, corner * corner - delta * delta));
    vec4 integral = 0.5 + 0.5 * erfApprox((x + vec4(-curved, curved, 0.0, 0.0)) * (0.70710678 / sigma));
    return integral.y - integral.x;
}

float roundedBoxShadow(vec2 p, vec2 halfSize, float sigma, float corner) {
    float r = min(corner, min(halfSize.x, halfSize.y));
    if (sigma < 0.5) {
        float d = sdRoundedBox(p, halfSize, r);
        return 1.0 - smoothstep(-0.65, 0.65, d);
    }
    vec2 inner = halfSize - vec2(r + 3.0 * sigma);
    if (abs(p.x) < inner.x && abs(p.y) < inner.y) {
        return 1.0;
    }
    float low = p.y - halfSize.y;
    float high = p.y + halfSize.y;
    float start = clamp(-3.0 * sigma, low, high);
    float end = clamp(3.0 * sigma, low, high);
    float step = (end - start) * 0.25;
    float y = start + step * 0.5;
    float value = 0.0;
    for (int i = 0; i < 4; ++i) {
        value += roundedBoxShadowX(p.x, p.y - y, sigma, r, halfSize)
               * exp(-(y * y) / (2.0 * sigma * sigma)) * (0.39894228 / sigma) * step;
        y += step;
    }
    return clamp(value, 0.0, 1.0);
}

void main() {
    float clipCov = 1.0;
    if (u_ClipCount > 0) {
        clipCov = computeRoundedClipCov();
        if (clipCov <= 0.001) discard;
    }

    float radius = v_Params.x;
    float strokeW = v_Params.y;
    float mode = v_Params.z;

    if (mode < 1.5) {
        // Mode 1: Anti-aliased line capsule
        float halfW = max(strokeW * 0.5, 0.5);
        float d = sdSegment(v_LocalPx, v_Uv.xy, v_Uv.zw) - halfW;
        float cov = 1.0 - smoothstep(-0.65, 0.65, d);
        float alpha = v_Fill.a * cov * clipCov;
        if (alpha <= 0.001) discard;
        emitQuadOut(v_Fill.rgb, alpha);
        return;
    }

    if (mode < 2.5) {
        // Mode 2: RGBA texture / DrawPixels / alpha-mask (v_Params.w > 0.5) / premultiplied DrawImage (v_Params.w > 1.5)
        vec4 texel = texture(u_Tex, v_Uv.xy);
        float mask = 1.0;
        if (radius > 0.0) {
            float d = sdRoundedBox(v_LocalPx, v_HalfSize, radius);
            mask = 1.0 - smoothstep(-0.65, 0.65, d);
        }
        vec4 col;
        if (v_Params.w > 1.5) {
            vec3 rgb = (texel.a > 0.0001) ? min(texel.rgb / texel.a, vec3(1.0)) : vec3(0.0);
            col = vec4(rgb, texel.a) * v_Fill;
        } else if (v_Params.w > 0.5) {
            col = vec4(v_Fill.rgb, texel.a * v_Fill.a);
        } else {
            col = texel * v_Fill;
        }
        col.a *= mask * clipCov;
        if (col.a <= 0.001) discard;
        emitQuadOut(col.rgb, col.a);
        return;
    }

    if (mode > 7.5) {
        // Mode 8: Analytical SDF anti-aliased filled triangle (v_Uv.xy = p0, v_Uv.zw = p1, v_Stroke.xy = p2)
        float d = sdTriangle(v_ScreenPx, v_Uv.xy, v_Uv.zw, v_Stroke.xy);
        float cov = 1.0 - smoothstep(-0.5, 0.5, d);
        float alpha = v_Fill.a * cov * clipCov;
        if (alpha <= 0.001) discard;
        emitQuadOut(v_Fill.rgb, alpha);
        return;
    }

    if (mode > 6.5) {
        // Mode 7: Analytical Gaussian drop shadow for a rounded rectangle (single quad)
        // v_LocalPx = offset from shadow caster center, v_Uv.xy = caster halfSizePx
        // v_Params = (cornerRadiusPx, sigmaPx, 7.0, 0.0)
        float cov = roundedBoxShadow(v_LocalPx, v_Uv.xy, strokeW, radius);
        float alpha = v_Fill.a * cov * clipCov;
        if (alpha <= 0.001) discard;
        emitQuadOut(v_Fill.rgb, alpha);
        return;
    }

    if (mode > 5.5) {
        // Mode 6: Analytical circular arc SDF (exact circle + integrated round/flat caps, 256-level AA)
        // v_LocalPx = offset from arc center in physical pixels
        // v_Uv = (cosMid, sinMid, cosHalfAperture, sinHalfAperture)
        // v_Params = (arcRadiusPx, strokeWidthPx, 6.0, capMode: 0=flat, 1=round, 2=fullRing)
        float ra = radius;
        float rb = max(strokeW * 0.5, 0.5);
        float capMode = v_Params.w;
        float d;
        if (capMode > 1.5) {
            d = abs(length(v_LocalPx) - ra) - rb;
        } else {
            vec2 q = vec2(
                v_LocalPx.x * v_Uv.x + v_LocalPx.y * v_Uv.y,
                abs(-v_LocalPx.x * v_Uv.y + v_LocalPx.y * v_Uv.x)
            );
            vec2 sc = v_Uv.zw;
            float tang = q.y * sc.x - q.x * sc.y;
            float ringD = abs(length(q) - ra) - rb;
            if (capMode > 0.5) {
                d = (tang <= 0.0) ? ringD : (length(q - sc * ra) - rb);
            } else if (tang <= 0.0) {
                d = max(ringD, tang);
            } else {
                float rad = dot(q, sc);
                float radDist = max(abs(rad - ra) - rb, 0.0);
                d = length(vec2(radDist, tang));
            }
        }
        float cov = 1.0 - smoothstep(-0.65, 0.65, d);
        float alpha = v_Fill.a * cov * clipCov;
        if (alpha <= 0.001) discard;
        emitQuadOut(v_Fill.rgb, alpha);
        return;
    }

    // Modes 3..5: FreeType glyph atlas (3=Grayscale R8, 4=LCD RGB, 5=LCD BGR)
    // v_Stroke.z = invContrast, v_Stroke.w = gammaCorrectFlag, v_Params.w = effStemDarkening
    float invContrast = v_Stroke.z;
    float gammaFlag = v_Stroke.w;
    float effDarken = v_Params.w;

    if (mode < 3.5) {
        float cov = texture(u_Tex, v_Uv.xy).r;
        if (cov <= 0.002) discard;
        if (abs(invContrast - 1.0) > 0.002) {
            cov = pow(cov, invContrast);
        }
        float luma = dot(v_Fill.rgb, vec3(0.2126, 0.7152, 0.0722));
        float polDarken = (gammaFlag > 0.5)
            ? mix(clamp(effDarken * 1.85 + 0.14 * clamp(effDarken / 0.15, 0.0, 1.0), 0.0, 0.50), effDarken * 0.25, luma)
            : effDarken;
        if (polDarken > 0.001) {
            cov = clamp(cov + polDarken * cov * (1.0 - cov) * (1.5 - 0.5 * cov), 0.0, 1.0);
        }
        if (gammaFlag > 0.5) {
            // DirectWrite / Skia calibrated 1.8 text gamma compensation (matches CPU TextCompositor)
            float darkOnLight = 1.0 - pow(max(1.0 - cov, 0.0), 1.0 / 1.8);
            float lightOnDark = pow(cov, 1.0 / 1.8);
            cov = mix(darkOnLight, lightOnDark, luma);
        }
        emitQuadOut(v_Fill.rgb, v_Fill.a * cov * clipCov);
        return;
    }

    // Modes 4 & 5: Per-channel LCD subpixel RGB/BGR (Desktop GL 3.3 dual-source GL_SRC1_COLOR, GLES 3.0 GL_CONSTANT_COLOR)
    vec3 cov3 = texture(u_Tex, v_Uv.xy).rgb;
    if (mode >= 4.5) {
        cov3 = cov3.bgr;
    }
    if (max(cov3.r, max(cov3.g, cov3.b)) <= 0.002) discard;
    if (abs(invContrast - 1.0) > 0.002) {
        cov3 = pow(max(cov3, vec3(0.0)), vec3(invContrast));
    }
    float luma = dot(v_Fill.rgb, vec3(0.2126, 0.7152, 0.0722));
    float polDarken = (gammaFlag > 0.5)
        ? mix(clamp(effDarken * 1.85 + 0.14 * clamp(effDarken / 0.15, 0.0, 1.0), 0.0, 0.50), effDarken * 0.25, luma)
        : effDarken;
    if (polDarken > 0.001) {
        cov3 = clamp(cov3 + polDarken * cov3 * (vec3(1.0) - cov3) * (vec3(1.5) - 0.5 * cov3), vec3(0.0), vec3(1.0));
    }
    // Saturation-aware & dark-backdrop LCD chroma damping (matches CPU TextCompositor)
    float maxC = max(v_Fill.r, max(v_Fill.g, v_Fill.b));
    float minC = min(v_Fill.r, min(v_Fill.g, v_Fill.b));
    float sat = (maxC > 0.001) ? ((maxC - minC) / maxC) : 0.0;
    float chromaKeep = clamp((1.0 - 0.85 * sat) * mix(1.0, 0.72, luma), 0.10, 1.0);
    float avgCov = (cov3.r + cov3.g + cov3.b) * (1.0 / 3.0);
    cov3 = mix(vec3(avgCov), cov3, chromaKeep);
    if (gammaFlag > 0.5) {
        // DirectWrite / Skia 1.8 text gamma compensation (uniform luma polarity across R/G/B)
        vec3 darkOnLight = vec3(1.0) - pow(max(vec3(1.0) - cov3, vec3(0.0)), vec3(1.0 / 1.8));
        vec3 lightOnDark = pow(max(cov3, vec3(0.0)), vec3(1.0 / 1.8));
        cov3 = mix(darkOnLight, lightOnDark, luma);
    }
    vec3 effCov = cov3 * (v_Fill.a * clipCov);
    float maxCov = max(effCov.r, max(effCov.g, effCov.b));
#ifdef GUIKIT_DUAL_SOURCE_LCD
    FragColor = vec4(v_Fill.rgb * effCov, maxCov);
    FragMask  = vec4(effCov, maxCov);
#else
    FragColor = vec4(effCov, maxCov);
#endif
}
)GLSL";

static constexpr const char* kTriVertBody = R"GLSL(
layout(location = 0) in vec2 a_Pos;
layout(location = 1) in vec4 a_Color;

uniform vec2 u_Viewport;

out vec2 v_ScreenPx;
out vec4 v_Color;

void main() {
    vec2 ndc = (a_Pos / max(u_Viewport, vec2(1.0))) * 2.0 - 1.0;
    ndc.y = -ndc.y;
    gl_Position = vec4(ndc, 0.0, 1.0);
    v_ScreenPx = a_Pos;
    v_Color = a_Color;
}
)GLSL";

static constexpr const char* kTriFragBody = R"GLSL(
in vec2 v_ScreenPx;
in vec4 v_Color;

uniform int u_ClipCount;
uniform vec4 u_ClipRects[4];
uniform vec4 u_ClipRadii;

out vec4 FragColor;

float sdRoundedBox(vec2 p, vec2 b, float r) {
    float rr = min(r, min(b.x, b.y));
    vec2 q = abs(p) - b + vec2(rr);
    return min(max(q.x, q.y), 0.0) + length(max(q, 0.0)) - rr;
}

float clipRadiusAt(int idx) {
    if (idx == 0) return u_ClipRadii.x;
    if (idx == 1) return u_ClipRadii.y;
    if (idx == 2) return u_ClipRadii.z;
    return u_ClipRadii.w;
}

void main() {
    float clipCov = 1.0;
    if (u_ClipCount > 0) {
        for (int i = 0; i < 4; ++i) {
            if (i >= u_ClipCount) break;
            float d = sdRoundedBox(v_ScreenPx - u_ClipRects[i].xy, u_ClipRects[i].zw, clipRadiusAt(i));
            clipCov = min(clipCov, 1.0 - smoothstep(-0.65, 0.65, d));
        }
    }
    float alpha = v_Color.a * clipCov;
    if (alpha <= 0.001) discard;
    FragColor = vec4(v_Color.rgb, alpha);
}
)GLSL";

static constexpr const char* kTri3dVertBody = R"GLSL(
layout(location = 0) in vec3 a_PosDepth;
layout(location = 1) in vec4 a_Color;

uniform vec2 u_Viewport3D;

out vec4 v_Color;

void main() {
    vec2 ndc = (a_PosDepth.xy / max(u_Viewport3D, vec2(1.0))) * 2.0 - 1.0;
    ndc.y = -ndc.y;
    gl_Position = vec4(ndc, -clamp(a_PosDepth.z, -0.999, 0.999), 1.0);
    v_Color = a_Color;
}
)GLSL";

static constexpr const char* kTri3dFragBody = R"GLSL(
in vec4 v_Color;
out vec4 FragColor;

void main() {
    if (v_Color.a <= 0.002) discard;
    FragColor = v_Color;
}
)GLSL";

static constexpr const char* kLine3dVertBody = R"GLSL(
layout(location = 0) in vec4 a_A; // x0, y0, z0, x1
layout(location = 1) in vec3 a_B; // y1, z1, widthPx
layout(location = 2) in vec4 a_Color;

uniform vec2 u_Viewport3D;

out vec2 v_PosPx;
out vec2 v_P0;
out vec2 v_P1;
out float v_HalfW;
out vec4 v_Color;

void main() {
    vec2 p0 = a_A.xy;
    vec2 p1 = vec2(a_A.w, a_B.x);
    float z0 = a_A.z;
    float z1 = a_B.y;
    float halfW = max(a_B.z * 0.5, 0.35);
    float pad = halfW + 1.25;

    vec2 seg = p1 - p0;
    float len = length(seg);
    vec2 dir = (len > 1e-4) ? (seg / len) : vec2(1.0, 0.0);
    vec2 nrm = vec2(-dir.y, dir.x);

    float along = (gl_VertexID == 1 || gl_VertexID == 2 || gl_VertexID == 4) ? 1.0 : 0.0;
    float side  = (gl_VertexID == 2 || gl_VertexID == 4 || gl_VertexID == 5) ? 1.0 : -1.0;

    float extAlong = mix(-pad, len + pad, along);
    vec2 posPx = p0 + dir * extAlong + nrm * (side * pad);
    float t = (len > 1e-4) ? clamp(extAlong / len, 0.0, 1.0) : 0.0;
    float depth = mix(z0, z1, t);

    vec2 ndc = (posPx / max(u_Viewport3D, vec2(1.0))) * 2.0 - 1.0;
    ndc.y = -ndc.y;
    gl_Position = vec4(ndc, -clamp(depth, -0.999, 0.999), 1.0);

    v_PosPx = posPx;
    v_P0 = p0;
    v_P1 = p1;
    v_HalfW = halfW;
    v_Color = a_Color;
}
)GLSL";

static constexpr const char* kLine3dFragBody = R"GLSL(
in vec2 v_PosPx;
in vec2 v_P0;
in vec2 v_P1;
in float v_HalfW;
in vec4 v_Color;

out vec4 FragColor;

float sdSeg(vec2 p, vec2 a, vec2 b) {
    vec2 pa = p - a;
    vec2 ba = b - a;
    float denom = max(dot(ba, ba), 1e-6);
    float h = clamp(dot(pa, ba) / denom, 0.0, 1.0);
    return length(pa - ba * h);
}

void main() {
    float d = sdSeg(v_PosPx, v_P0, v_P1) - max(v_HalfW, 0.5);
    float cov = 1.0 - smoothstep(-0.65, 0.65, d);
    float alpha = v_Color.a * cov;
    if (alpha <= 0.004) discard;
    FragColor = vec4(v_Color.rgb, alpha);
}
)GLSL";

static constexpr const char* kFullscreenVertBody = R"GLSL(
out vec2 v_Uv;
void main() {
    vec2 p = vec2((gl_VertexID == 1) ? 3.0 : -1.0, (gl_VertexID == 2) ? 3.0 : -1.0);
    v_Uv = p * 0.5 + 0.5;
    gl_Position = vec4(p, 0.0, 1.0);
}
)GLSL";

static constexpr const char* kKawaseDownFragBody = R"GLSL(
uniform sampler2D u_Tex;
uniform vec2 u_HalfPixel;
uniform float u_Offset;
uniform vec4 u_UvClamp; // xy=minUv, zw=maxUv

in vec2 v_Uv;
out vec4 FragColor;

void main() {
    vec2 o = u_HalfPixel * u_Offset;
    vec2 lo = u_UvClamp.xy;
    vec2 hi = u_UvClamp.zw;
    vec4 sum = texture(u_Tex, clamp(v_Uv, lo, hi)) * 4.0;
    sum += texture(u_Tex, clamp(v_Uv - o, lo, hi));
    sum += texture(u_Tex, clamp(v_Uv + o, lo, hi));
    sum += texture(u_Tex, clamp(v_Uv + vec2(o.x, -o.y), lo, hi));
    sum += texture(u_Tex, clamp(v_Uv - vec2(o.x, -o.y), lo, hi));
    FragColor = sum * 0.125;
}
)GLSL";

static constexpr const char* kKawaseUpFragBody = R"GLSL(
uniform sampler2D u_Tex;
uniform vec2 u_HalfPixel;
uniform float u_Offset;
uniform vec4 u_UvClamp; // xy=minUv, zw=maxUv

in vec2 v_Uv;
out vec4 FragColor;

void main() {
    vec2 o = u_HalfPixel * u_Offset;
    vec2 lo = u_UvClamp.xy;
    vec2 hi = u_UvClamp.zw;
    vec4 sum = texture(u_Tex, clamp(v_Uv + vec2(-o.x * 2.0, 0.0), lo, hi));
    sum += texture(u_Tex, clamp(v_Uv + vec2(-o.x, o.y), lo, hi)) * 2.0;
    sum += texture(u_Tex, clamp(v_Uv + vec2(0.0, o.y * 2.0), lo, hi));
    sum += texture(u_Tex, clamp(v_Uv + vec2(o.x, o.y), lo, hi)) * 2.0;
    sum += texture(u_Tex, clamp(v_Uv + vec2(o.x * 2.0, 0.0), lo, hi));
    sum += texture(u_Tex, clamp(v_Uv + vec2(o.x, -o.y), lo, hi)) * 2.0;
    sum += texture(u_Tex, clamp(v_Uv + vec2(0.0, -o.y * 2.0), lo, hi));
    sum += texture(u_Tex, clamp(v_Uv + vec2(-o.x, -o.y), lo, hi)) * 2.0;
    FragColor = sum * (1.0 / 12.0);
}
)GLSL";

static constexpr const char* kBlitFragBody = R"GLSL(
uniform sampler2D u_Tex;
uniform vec2 u_UvScale;

in vec2 v_Uv;
out vec4 FragColor;

void main() {
    FragColor = texture(u_Tex, v_Uv * u_UvScale);
}
)GLSL";

static constexpr const char* kGlassVertBody = R"GLSL(
uniform vec2 u_Viewport;
uniform vec4 u_Rect;

out vec2 v_LocalPx;
out vec2 v_HalfSize;
out vec2 v_ScreenPx;

void main() {
    vec2 corner = vec2(
        (gl_VertexID == 1 || gl_VertexID == 2 || gl_VertexID == 4) ? 1.0 : 0.0,
        (gl_VertexID == 2 || gl_VertexID == 4 || gl_VertexID == 5) ? 1.0 : 0.0
    );
    float pad = 2.0;
    vec2 pos = u_Rect.xy - vec2(pad) + corner * (u_Rect.zw + vec2(pad * 2.0));
    vec2 center = u_Rect.xy + u_Rect.zw * 0.5;
    v_LocalPx = pos - center;
    v_HalfSize = u_Rect.zw * 0.5;
    v_ScreenPx = pos;
    vec2 ndc = vec2(
        (pos.x / max(u_Viewport.x, 1.0)) * 2.0 - 1.0,
        1.0 - (pos.y / max(u_Viewport.y, 1.0)) * 2.0
    );
    gl_Position = vec4(ndc, 0.0, 1.0);
}
)GLSL";

static constexpr const char* kGlassFragBody = R"GLSL(
uniform sampler2D u_SceneTex;
uniform sampler2D u_BlurTex;
uniform vec2 u_Viewport;
uniform vec2 u_TexCap;
uniform vec4 u_Tint;
uniform vec4 u_TintEnd;
uniform vec4 u_TintAxis; // xy=startUV, zw=deltaUV
uniform float u_TintRadial;
uniform vec4 u_BorderColor;
uniform vec4 u_BorderColorEnd;
uniform vec4 u_RimColor;
uniform vec4 u_GlassA; // x=radiusPx, y=borderWidthPx, z=refraction, w=dispersion
uniform vec4 u_GlassB; // x=rimLight, y=saturation, z=frost, w=dpiScale
uniform int u_ClipCount;
uniform vec4 u_ClipRects[4];
uniform vec4 u_ClipRadii;

in vec2 v_LocalPx;
in vec2 v_HalfSize;
in vec2 v_ScreenPx;

out vec4 FragColor;

float sdRoundedBox(vec2 p, vec2 b, float r) {
    float rr = min(r, min(b.x, b.y));
    vec2 q = abs(p) - b + vec2(rr);
    return min(max(q.x, q.y), 0.0) + length(max(q, 0.0)) - rr;
}

float clipRadiusAt(int idx) {
    if (idx == 0) return u_ClipRadii.x;
    if (idx == 1) return u_ClipRadii.y;
    if (idx == 2) return u_ClipRadii.z;
    return u_ClipRadii.w;
}

float computeRoundedClipCov() {
    float cov = 1.0;
    for (int i = 0; i < 4; ++i) {
        if (i >= u_ClipCount) break;
        float d = sdRoundedBox(v_ScreenPx - u_ClipRects[i].xy, u_ClipRects[i].zw, clipRadiusAt(i));
        cov = min(cov, 1.0 - smoothstep(-0.65, 0.65, d));
    }
    return cov;
}

void main() {
    float clipCov = 1.0;
    if (u_ClipCount > 0) {
        clipCov = computeRoundedClipCov();
        if (clipCov <= 0.001) discard;
    }

    float r = min(u_GlassA.x, min(v_HalfSize.x, v_HalfSize.y));
    float d = sdRoundedBox(v_LocalPx, v_HalfSize, r);
    float fillCov = 1.0 - smoothstep(-0.65, 0.65, d);
    float outAlpha = fillCov * clipCov;
    if (outAlpha <= 0.001) discard;

    // Analytical outward normal to the rounded-rect perimeter (top-down screen space)
    vec2 q = abs(v_LocalPx) - (v_HalfSize - vec2(r));
    vec2 s = vec2(v_LocalPx.x >= 0.0 ? 1.0 : -1.0, v_LocalPx.y >= 0.0 ? 1.0 : -1.0);
    vec2 grad;
    if (q.x > 0.0 && q.y > 0.0) {
        grad = s * normalize(q + vec2(1e-5));
    } else if (q.x > q.y) {
        grad = vec2(s.x, 0.0);
    } else {
        grad = vec2(0.0, s.y);
    }

    float dpi = max(u_GlassB.w, 0.5);
    float rimPx = clamp(min(v_HalfSize.x, v_HalfSize.y) * 0.42, 4.0, 20.0 * dpi);
    float edgeT = clamp(1.0 + d / rimPx, 0.0, 1.0);
    float lensCurve = edgeT * edgeT * (3.0 - 2.0 * edgeT);

    vec2 invCap = 1.0 / max(u_TexCap, vec2(1.0));
    vec2 activePx = max(u_Viewport, vec2(1.0));
    vec2 sceneMin = vec2(0.5) * invCap;
    vec2 sceneMax = max(sceneMin, (activePx - vec2(0.5)) * invCap);
    vec2 blurMin = vec2(1.0) * invCap;
    vec2 blurMax = max(blurMin, (activePx - vec2(1.0)) * invCap);

    vec2 baseUv = vec2(v_ScreenPx.x, activePx.y - v_ScreenPx.y) * invCap;
    vec2 uvNormal = vec2(grad.x, -grad.y);
    float refractPx = u_GlassA.z * 14.0 * dpi * lensCurve;
    vec2 refractUv = -uvNormal * (refractPx * invCap);
    vec2 dispUv = uvNormal * (u_GlassA.w * 3.5 * dpi * lensCurve * invCap);

    vec2 uvC = baseUv + refractUv;
    vec2 uvR = uvC + dispUv;
    vec2 uvB = uvC - dispUv;

    vec3 sharpCol = vec3(
        texture(u_SceneTex, clamp(uvR, sceneMin, sceneMax)).r,
        texture(u_SceneTex, clamp(uvC, sceneMin, sceneMax)).g,
        texture(u_SceneTex, clamp(uvB, sceneMin, sceneMax)).b
    );
    vec3 blurCol = vec3(
        texture(u_BlurTex, clamp(uvR, blurMin, blurMax)).r,
        texture(u_BlurTex, clamp(uvC, blurMin, blurMax)).g,
        texture(u_BlurTex, clamp(uvB, blurMin, blurMax)).b
    );

    float frost = clamp(u_GlassB.z, 0.0, 1.0);
    vec3 backdrop = mix(sharpCol, blurCol, frost);

    // Saturation boost so frosted backdrop colors stay luminous rather than muddy gray
    float luma = dot(backdrop, vec3(0.2126, 0.7152, 0.0722));
    backdrop = clamp(mix(vec3(luma), backdrop, u_GlassB.y), 0.0, 1.0);

    // Rect-normalized UV [0..1] for optional directional or radial gradient tint & border
    vec2 rectUv = (v_LocalPx + v_HalfSize) / max(v_HalfSize * 2.0, vec2(1.0));
    vec2 axisD = u_TintAxis.zw;
    float linearT = clamp(dot(rectUv - u_TintAxis.xy, axisD) / max(dot(axisD, axisD), 1e-5), 0.0, 1.0);
    float radialT = clamp(length((rectUv - vec2(0.5)) * 2.0), 0.0, 1.0);
    float gradT = (u_TintRadial > 0.5) ? radialT : linearT;

    // Apply palette-derived translucent surface tint (flat, directional, or radial gradient)
    vec4 effTint = (u_TintEnd.a > 0.001) ? mix(u_Tint, u_TintEnd, gradT) : u_Tint;
    vec3 col = mix(backdrop, effTint.rgb, effTint.a);

    // Directional top-left specular rim highlight + soft bottom-right bounce
    vec2 lightDir = normalize(vec2(-0.65, -0.76));
    float ndl = dot(grad, lightDir);
    float rimBand = smoothstep(0.55, 1.0, edgeT);
    float topLeftSpec = pow(max(ndl, 0.0), 1.6) * rimBand;
    float botRightBounce = pow(max(-ndl, 0.0), 2.2) * rimBand * 0.35;
    float specAmt = clamp((topLeftSpec + botRightBounce) * u_GlassB.x * 0.72, 0.0, 0.85);
    col = mix(col, u_RimColor.rgb, specAmt);

    // Crisp hairline glass border (flat or directional luminous gradient)
    float bw = u_GlassA.y;
    vec4 effBorder = (u_BorderColorEnd.a > 0.001) ? mix(u_BorderColor, u_BorderColorEnd, linearT) : u_BorderColor;
    if (bw > 0.0 && effBorder.a > 0.0) {
        float innerD = d + bw;
        float borderCov = clamp(fillCov - (1.0 - smoothstep(-0.65, 0.65, innerD)), 0.0, 1.0);
        col = mix(col, effBorder.rgb, borderCov * effBorder.a);
    }

    FragColor = vec4(col, outAlpha);
}
)GLSL";

static constexpr const char* kGradVertBody = R"GLSL(
uniform vec2 u_Viewport;
uniform highp int u_FirstGrad;
uniform highp sampler2D u_GradData;

out vec2 v_LocalPx;
out vec2 v_HalfSize;
out vec2 v_ScreenPx;
flat out highp int v_GradIdx;

void main() {
    highp int gradIdx = u_FirstGrad + gl_InstanceID;
    highp int row = gradIdx >> 6;
    highp int baseX = (gradIdx & 63) << 4;
    vec4 rect = texelFetch(u_GradData, ivec2(baseX, row), 0);

    vec2 corner = vec2(
        (gl_VertexID == 1 || gl_VertexID == 2 || gl_VertexID == 4) ? 1.0 : 0.0,
        (gl_VertexID == 2 || gl_VertexID == 4 || gl_VertexID == 5) ? 1.0 : 0.0
    );
    float pad = 2.0;
    vec2 pos = rect.xy - vec2(pad) + corner * (rect.zw + vec2(pad * 2.0));
    vec2 center = rect.xy + rect.zw * 0.5;
    v_LocalPx = pos - center;
    v_HalfSize = rect.zw * 0.5;
    v_ScreenPx = pos;
    v_GradIdx = gradIdx;
    vec2 ndc = vec2(
        (pos.x / max(u_Viewport.x, 1.0)) * 2.0 - 1.0,
        1.0 - (pos.y / max(u_Viewport.y, 1.0)) * 2.0
    );
    gl_Position = vec4(ndc, 0.0, 1.0);
}
)GLSL";

static constexpr const char* kGradFragBody = R"GLSL(
uniform highp sampler2D u_GradData;
uniform int u_ClipCount;
uniform vec4 u_ClipRects[4];
uniform vec4 u_ClipRadii;

in vec2 v_LocalPx;
in vec2 v_HalfSize;
in vec2 v_ScreenPx;
flat in highp int v_GradIdx;

out vec4 FragColor;

float sdRoundedBox(vec2 p, vec2 b, float r) {
    float rr = min(r, min(b.x, b.y));
    vec2 q = abs(p) - b + vec2(rr);
    return min(max(q.x, q.y), 0.0) + length(max(q, 0.0)) - rr;
}

float clipRadiusAt(int idx) {
    if (idx == 0) return u_ClipRadii.x;
    if (idx == 1) return u_ClipRadii.y;
    if (idx == 2) return u_ClipRadii.z;
    return u_ClipRadii.w;
}

float computeRoundedClipCov() {
    float cov = 1.0;
    for (int i = 0; i < 4; ++i) {
        if (i >= u_ClipCount) break;
        float d = sdRoundedBox(v_ScreenPx - u_ClipRects[i].xy, u_ClipRects[i].zw, clipRadiusAt(i));
        cov = min(cov, 1.0 - smoothstep(-0.65, 0.65, d));
    }
    return cov;
}

float evalGradT(vec2 uv, vec4 geom, float isRadial) {
    if (isRadial > 0.5) {
        vec2 diff = (uv - geom.xy) * 2.0;
        float rad = max(geom.z, 0.05);
        return clamp(length(diff) / rad, 0.0, 1.0);
    }
    vec2 d = geom.zw - geom.xy;
    return clamp(dot(uv - geom.xy, d) / max(dot(d, d), 1e-5), 0.0, 1.0);
}

vec4 evalStops(float t, vec4 s0, vec4 s1, vec4 s2, vec4 s3, vec4 off, float count) {
    if (count < 1.5) return s0;
    vec4 col = s0;
    if (t <= off.x) return s0;
    if (t <= off.y || count < 2.5) {
        float u = clamp((t - off.x) / max(off.y - off.x, 1e-5), 0.0, 1.0);
        return mix(s0, s1, u);
    }
    if (t <= off.z || count < 3.5) {
        float u = clamp((t - off.y) / max(off.z - off.y, 1e-5), 0.0, 1.0);
        return mix(s1, s2, u);
    }
    float u = clamp((t - off.z) / max(off.w - off.z, 1e-5), 0.0, 1.0);
    col = mix(s2, s3, u);
    return col;
}

float interleavedNoise(vec2 p) {
    return fract(52.9829189 * fract(dot(p, vec2(0.06711056, 0.00583715))));
}

vec4 fetchGrad(highp int baseX, highp int row, highp int slot) {
    return texelFetch(u_GradData, ivec2(baseX + slot, row), 0);
}

void main() {
    float clipCov = 1.0;
    if (u_ClipCount > 0) {
        clipCov = computeRoundedClipCov();
        if (clipCov <= 0.001) discard;
    }

    highp int row = v_GradIdx >> 6;
    highp int baseX = (v_GradIdx & 63) << 4;
    vec4 fillMeta = fetchGrad(baseX, row, 1);

    float r = min(fillMeta.z, min(v_HalfSize.x, v_HalfSize.y));
    float d = sdRoundedBox(v_LocalPx, v_HalfSize, r);
    float outerCov = 1.0 - smoothstep(-0.65, 0.65, d);
    if (outerCov <= 0.001) discard;

    vec4 strokeMeta = fetchGrad(baseX, row, 8);
    float bw = fillMeta.w;
    bool hasFill = (strokeMeta.z > 0.5);
    bool hasStroke = (bw > 0.0 && strokeMeta.w > 0.5);
    float borderCov = 0.0;
    if (hasStroke) {
        float innerCov = 1.0 - smoothstep(-0.65, 0.65, d + bw);
        borderCov = clamp(outerCov - innerCov, 0.0, 1.0);
    }
    if (!hasFill && borderCov <= 0.001) discard;

    vec2 uv = (v_LocalPx + v_HalfSize) / max(v_HalfSize * 2.0, vec2(1.0));
    vec4 fillCol = vec4(0.0);
    if (hasFill) {
        vec4 fillGeom = fetchGrad(baseX, row, 2);
        vec4 fillOff  = fetchGrad(baseX, row, 3);
        vec4 s0       = fetchGrad(baseX, row, 4);
        vec4 s1       = (fillMeta.x > 1.5) ? fetchGrad(baseX, row, 5) : s0;
        vec4 s2       = (fillMeta.x > 2.5) ? fetchGrad(baseX, row, 6) : s1;
        vec4 s3       = (fillMeta.x > 3.5) ? fetchGrad(baseX, row, 7) : s2;
        float ft = evalGradT(uv, fillGeom, fillMeta.y);
        fillCol = evalStops(ft, s0, s1, s2, s3, fillOff, fillMeta.x);
    }

    vec4 outCol = vec4(fillCol.rgb, fillCol.a * outerCov);
    if (borderCov > 0.001) {
        vec4 st0 = fetchGrad(baseX, row, 11);
        vec4 strokeCol = st0;
        if (strokeMeta.x > 1.5) {
            vec4 strokeGeom = fetchGrad(baseX, row, 9);
            vec4 strokeOff  = fetchGrad(baseX, row, 10);
            vec4 st1        = fetchGrad(baseX, row, 12);
            vec4 st2        = (strokeMeta.x > 2.5) ? fetchGrad(baseX, row, 13) : st1;
            vec4 st3        = (strokeMeta.x > 3.5) ? fetchGrad(baseX, row, 14) : st2;
            float st = evalGradT(uv, strokeGeom, strokeMeta.y);
            strokeCol = evalStops(st, st0, st1, st2, st3, strokeOff, strokeMeta.x);
        }
        // Standard premultiplied-alpha Porter-Duff "stroke over fill"
        vec4 src = vec4(strokeCol.rgb * (strokeCol.a * borderCov), strokeCol.a * borderCov);
        vec4 dst = vec4(fillCol.rgb * (fillCol.a * outerCov), fillCol.a * outerCov);
        float compA = src.a + dst.a * (1.0 - src.a);
        vec3 compRgb = (compA > 1e-4) ? ((src.rgb + dst.rgb * (1.0 - src.a)) / compA) : vec3(0.0);
        outCol = vec4(compRgb, compA);
    }

    outCol.a *= clipCov;
    if (outCol.a <= 0.001) discard;

    // Subtle triangular-PDF dither (+/- 0.5/255) eliminates 8-bit banding on dark studio cards
    float dither = (interleavedNoise(v_ScreenPx) - 0.5) / 255.0;
    outCol.rgb = clamp(outCol.rgb + vec3(dither), 0.0, 1.0);
    FragColor = outCol;
}
)GLSL";

static constexpr const char* kPassVertBody = R"GLSL(
layout(location = 0) in vec2 a_uv;
out vec2 v_uv;

uniform vec2 u_Viewport;
uniform vec4 u_PlotRect;

void main() {
    v_uv = a_uv;
    vec2 screenPos = u_PlotRect.xy + a_uv * u_PlotRect.zw;
    vec2 ndc = vec2(
        (screenPos.x / max(u_Viewport.x, 1.0)) * 2.0 - 1.0,
        1.0 - (screenPos.y / max(u_Viewport.y, 1.0)) * 2.0
    );
    gl_Position = vec4(ndc, 0.0, 1.0);
}
)GLSL";

[[nodiscard]] inline keel::u32 PackRG16Norm(keel::f32 norm) noexcept {
    const keel::f32 clamped = keel::clamp(norm, 0.0f, 1.0f);
    const keel::u32 q = keel::as<keel::u32>(keel::round_i32(clamped * 65535.0f));
    const keel::u32 hi = (q >> 8) & 0xFFu;
    const keel::u32 lo = q & 0xFFu;
    return hi | (lo << 8) | 0xFF000000u;
}

[[nodiscard]] GLuint CompileGpuPassProgram(
    const GlEs3Api& gl,
    bool isDesktopGl,
    keel::StringRef glslEs2Frag
) {
    const char* vsHeader = isDesktopGl
        ? "#version 330 core\n"
        : "#version 300 es\nprecision highp float;\n";
    const GLchar* vsSources[2] = {vsHeader, kPassVertBody};
    GLuint vs = gl.CreateShader(kGlVertexShader);
    if (vs == 0u) return 0u;
    gl.ShaderSource(vs, 2, vsSources, nullptr);
    gl.CompileShader(vs);
    GLint status = 0;
    gl.GetShaderiv(vs, kGlCompileStatus, &status);
    if (status == 0) {
        gl.DeleteShader(vs);
        return 0u;
    }

    const char* fsPreamble = isDesktopGl
        ? "#version 330 core\n"
          "#define varying in\n"
          "#define texture2D texture\n"
          "#define gl_FragColor guikit_FragColor\n"
          "out vec4 guikit_FragColor;\n"
        : "#version 300 es\n"
          "precision highp float;\n"
          "#define varying in\n"
          "#define texture2D texture\n"
          "#define gl_FragColor guikit_FragColor\n"
          "out vec4 guikit_FragColor;\n";
    const GLchar* fsSources[2] = {fsPreamble, glslEs2Frag.data()};
    const GLint fsLengths[2] = {-1, keel::as<GLint>(glslEs2Frag.size())};
    GLuint fs = gl.CreateShader(kGlFragmentShader);
    if (fs == 0u) {
        gl.DeleteShader(vs);
        return 0u;
    }
    gl.ShaderSource(fs, 2, fsSources, fsLengths);
    gl.CompileShader(fs);
    status = 0;
    gl.GetShaderiv(fs, kGlCompileStatus, &status);
    if (status == 0) {
        char logBuf[512]{};
        GLsizei logLen = 0;
        gl.GetShaderInfoLog(fs, keel::as<GLsizei>(sizeof(logBuf) - 1), &logLen, logBuf);
        keel::eprintln("[GlEs3Canvas] GPU pass frag compile failed: {}", keel::StringRef(logBuf, keel::as<keel::usize>(keel::max(0, logLen))));
        gl.DeleteShader(vs);
        gl.DeleteShader(fs);
        return 0u;
    }

    GLuint prog = gl.CreateProgram();
    gl.AttachShader(prog, vs);
    gl.AttachShader(prog, fs);
    gl.LinkProgram(prog);
    gl.DeleteShader(vs);
    gl.DeleteShader(fs);

    status = 0;
    gl.GetProgramiv(prog, kGlLinkStatus, &status);
    if (status == 0) {
        char logBuf[512]{};
        GLsizei logLen = 0;
        gl.GetProgramInfoLog(prog, keel::as<GLsizei>(sizeof(logBuf) - 1), &logLen, logBuf);
        keel::eprintln("[GlEs3Canvas] GPU pass link failed: {}", keel::StringRef(logBuf, keel::as<keel::usize>(keel::max(0, logLen))));
        gl.DeleteProgram(prog);
        return 0u;
    }
    return prog;
}

[[nodiscard]] GLuint CompileShader(
    const GlEs3Api& gl,
    GLenum type,
    bool isDesktopGl,
    const char* body,
    const char* extraDefines = nullptr
) {
    const char* header = isDesktopGl
        ? "#version 330 core\n"
        : "#version 300 es\nprecision highp float;\n";
    const GLchar* sources[3] = {header, extraDefines ? extraDefines : "", body};

    GLuint shader = gl.CreateShader(type);
    if (shader == 0u) return 0u;
    gl.ShaderSource(shader, 3, sources, nullptr);
    gl.CompileShader(shader);

    GLint status = 0;
    gl.GetShaderiv(shader, kGlCompileStatus, &status);
    if (status == 0) {
        char logBuf[512]{};
        GLsizei logLen = 0;
        gl.GetShaderInfoLog(shader, keel::as<GLsizei>(sizeof(logBuf) - 1), &logLen, logBuf);
        keel::eprintln("[GlEs3Canvas] Shader compile failed: {}", keel::StringRef(logBuf, keel::as<keel::usize>(keel::max(0, logLen))));
        gl.DeleteShader(shader);
        return 0u;
    }
    return shader;
}

[[nodiscard]] GLuint LinkProgram(
    const GlEs3Api& gl,
    bool isDesktopGl,
    const char* vertBody,
    const char* fragBody,
    const char* fragExtraDefines = nullptr
) {
    GLuint vs = CompileShader(gl, kGlVertexShader, isDesktopGl, vertBody);
    if (vs == 0u) return 0u;
    GLuint fs = CompileShader(gl, kGlFragmentShader, isDesktopGl, fragBody, fragExtraDefines);
    if (fs == 0u) {
        gl.DeleteShader(vs);
        return 0u;
    }

    GLuint prog = gl.CreateProgram();
    gl.AttachShader(prog, vs);
    gl.AttachShader(prog, fs);
    gl.LinkProgram(prog);
    gl.DeleteShader(vs);
    gl.DeleteShader(fs);

    GLint status = 0;
    gl.GetProgramiv(prog, kGlLinkStatus, &status);
    if (status == 0) {
        char logBuf[512]{};
        GLsizei logLen = 0;
        gl.GetProgramInfoLog(prog, keel::as<GLsizei>(sizeof(logBuf) - 1), &logLen, logBuf);
        keel::eprintln("[GlEs3Canvas] Program link failed: {}", keel::StringRef(logBuf, keel::as<keel::usize>(keel::max(0, logLen))));
        gl.DeleteProgram(prog);
        return 0u;
    }
    return prog;
}

[[nodiscard]] keel::usize CountUtf8Codepoints(keel::StringRef text) noexcept {
    keel::usize count = 0;
    for (keel::usize i = 0; i < text.size(); ++i) {
        if ((keel::as<keel::u8>(text[i]) & 0xC0u) != 0x80u) {
            ++count;
        }
    }
    return count;
}

[[nodiscard]] keel::f32 Cross2D(Vec2 a, Vec2 b, Vec2 c) noexcept {
    return (b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x);
}

[[nodiscard]] bool PointInTri(Vec2 p, Vec2 a, Vec2 b, Vec2 c) noexcept {
    const keel::f32 c1 = Cross2D(a, b, p);
    const keel::f32 c2 = Cross2D(b, c, p);
    const keel::f32 c3 = Cross2D(c, a, p);
    const bool hasNeg = (c1 < 0.0f) || (c2 < 0.0f) || (c3 < 0.0f);
    const bool hasPos = (c1 > 0.0f) || (c2 > 0.0f) || (c3 > 0.0f);
    return !(hasNeg && hasPos);
}

void FlattenCubicBezier(
    Vec2 p0,
    Vec2 p1,
    Vec2 p2,
    Vec2 p3,
    keel::Array<Vec2>& outPts,
    keel::f32 flatnessPx = 0.6f
) {
    const keel::f32 dx = p3.x - p0.x;
    const keel::f32 dy = p3.y - p0.y;
    const keel::f32 d1 = keel::abs((p1.x - p3.x) * dy - (p1.y - p3.y) * dx);
    const keel::f32 d2 = keel::abs((p2.x - p3.x) * dy - (p2.y - p3.y) * dx);
    const keel::f32 lenSq = dx * dx + dy * dy;
    const keel::f32 err = (d1 + d2);
    const keel::f32 stepsF = keel::clamp(
        keel::ceil(keel::sqrt(keel::max(err / keel::max(flatnessPx * keel::sqrt(keel::max(lenSq, 1.0f)), 0.5f), 1.0f)) * 2.0f),
        2.0f,
        24.0f
    );
    const keel::i32 steps = keel::as<keel::i32>(stepsF);
    for (keel::i32 i = 1; i <= steps; ++i) {
        const keel::f32 t = keel::as<keel::f32>(i) / keel::as<keel::f32>(steps);
        const keel::f32 u = 1.0f - t;
        const keel::f32 b0 = u * u * u;
        const keel::f32 b1 = 3.0f * u * u * t;
        const keel::f32 b2 = 3.0f * u * t * t;
        const keel::f32 b3 = t * t * t;
        outPts.push_back(Vec2{
            b0 * p0.x + b1 * p1.x + b2 * p2.x + b3 * p3.x,
            b0 * p0.y + b1 * p1.y + b2 * p2.y + b3 * p3.y
        });
    }
}

} // namespace

struct GlEs3Canvas::Impl {
    struct TransformState {
        keel::f32 scale{1.0f};
        Vec2 offset{0.0f, 0.0f};
    };

#if GUIKIT_HAS_TEXT_RASTERIZER
    struct AtlasKey {
        keel::u32 codepoint{0};
        keel::u16 sizeQ4{0};
        keel::u8 style{0};
        keel::u8 flags{0}; // bits [0..1] hinting, [2..3] quarter-px phase (0..3)

        bool operator==(const AtlasKey& o) const noexcept {
            return codepoint == o.codepoint && sizeQ4 == o.sizeQ4 &&
                   style == o.style && flags == o.flags;
        }

        template <typename H>
        friend constexpr void keel_hash(H& h, const AtlasKey& k) noexcept {
            h.add(k.codepoint, k.sizeQ4, k.style, k.flags);
        }
    };

    struct AtlasGlyph {
        keel::f32 u0{0.0f}, v0{0.0f}, u1{0.0f}, v1{0.0f};
        keel::u16 width{0};
        keel::u16 height{0};
        keel::i16 bearingX{0};
        keel::i16 bearingY{0};
        keel::f32 advancePx{0.0f};
        bool empty{true};
    };
#endif

    GlEs3Api gl{};
    bool initialized{false};
    bool isDesktopGl{false};
    bool dualSourceLcd{false};
    keel::i32 msaaSamples{0};
    keel::i32 stencilBits{0};
    keel::String glVersion;
    keel::String glRenderer;

    [[nodiscard]] bool HasStencilOps() const noexcept {
        return stencilBits > 0 && gl.ColorMask && gl.StencilFunc && gl.StencilOp && gl.StencilMask;
    }

    GLuint rectProg{0};
    GLint rectUniformViewport{-1};
    GLint rectUniformClipCount{-1};
    GLint rectUniformClipRects{-1};
    GLint rectUniformClipRadii{-1};

    GLuint quadProg{0};
    GLint quadUniformViewport{-1};
    GLint quadUniformTex{-1};
    GLint quadUniformClipCount{-1};
    GLint quadUniformClipRects{-1};
    GLint quadUniformClipRadii{-1};
    GLuint quadVao{0};
    GLuint quadInstanceVbo{0};
    keel::usize quadVboCapacity{0};

    GLuint triProg{0};
    GLint triUniformViewport{-1};
    GLint triUniformClipCount{-1};
    GLint triUniformClipRects{-1};
    GLint triUniformClipRadii{-1};
    GLuint triVao{0};
    GLuint triVbo{0};
    keel::usize triVboCapacity{0};

    struct CachedImage {
        GLuint texId{0};
        keel::u32 width{0};
        keel::u32 height{0};
        keel::u64 lastUsedFrame{0};
        bool valid{false};
        bool probedOnly{false};
    };

    struct CompiledPassProgram {
        GLuint program{0};
        bool failed{false};
        GLint locViewport{-1};
        GLint locPlotRect{-1};
        GLint locGridDims{-1};
        GLint locBgColor{-1};
        GLint locParams{-1};
        GLint locDataTex{-1};
        GLint locLutTex{-1};
    };

    struct WidgetGpuTextures {
        GLuint dataTex{0};
        keel::u32 texW{0};
        keel::u32 texH{0};
        keel::u64 fullGen{0};
        keel::u64 sliceGen{0};
        keel::u64 lastUsedFrame{0};
        GLuint lutTex{0};
        keel::u8 lutId{255};
        bool lutUploaded{false};
    };

    GLuint passQuadVao{0};
    GLuint passQuadVbo{0};
    bool gpuShadersEnabled{true};
    keel::u32 activeGpuPassesThisFrame{0};
    keel::u64 frameCounter{0};
    keel::HashMap<keel::String, CompiledPassProgram> gpuPrograms;
    keel::HashMap<keel::u64, WidgetGpuTextures> gpuWidgetTex;
    keel::Array<keel::u32> gpuRgbaScratch;
    ImageCache cpuImageCache;
    keel::HashMap<keel::String, CachedImage> imageCache;

    GLuint whiteTex{0};
    GLuint atlasTex{0};
    GLuint atlasLcdTex{0};
    GLuint transientPixelsTex{0};
    keel::u32 transientTexW{0};
    keel::u32 transientTexH{0};

    struct ScissorState {
        bool enabled{false};
        GLint x{0};
        GLint y{0};
        GLsizei w{0};
        GLsizei h{0};

        bool operator==(const ScissorState& o) const noexcept {
            if (enabled != o.enabled) return false;
            return !enabled || (x == o.x && y == o.y && w == o.w && h == o.h);
        }
        bool operator!=(const ScissorState& o) const noexcept { return !(*this == o); }
    };

    struct RoundedClipSnapshot {
        keel::u8 count{0};
        keel::f32 rects[16]{};
        keel::f32 radii[4]{};

        bool operator==(const RoundedClipSnapshot& o) const noexcept {
            if (count != o.count) return false;
            for (keel::u8 i = 0u; i < count; ++i) {
                if (radii[i] != o.radii[i]) return false;
                for (keel::u8 k = 0u; k < 4u; ++k) {
                    if (rects[i * 4u + k] != o.rects[i * 4u + k]) return false;
                }
            }
            return true;
        }
    };

    enum class BatchKind : keel::u8 { Rects = 0, Quads = 1, Tris = 2, Glass = 3, Gradients = 4 };

    struct GlassDrawCmd {
        Rect rectPx{};
        keel::f32 radiusPx{0.0f};
        GlassParams params{};
        keel::f32 effScale{1.0f};
    };

    // Packed GPU gradient payload: 16 RGBA32F texels (64 floats = 256 bytes) per gradient rect,
    // laid out 64 commands per row in a 1024 x H RGBA32F data texture (GL 3.3 / ES 3.0 / WebGL 2.0 core).
    static constexpr keel::u32 kGradTexelsPerCmd   = 16u;
    static constexpr keel::u32 kGradCmdsPerRow     = 64u;
    static constexpr keel::u32 kGradTexWidth       = kGradTexelsPerCmd * kGradCmdsPerRow;
    static constexpr keel::u32 kMaxGradCmdsPerFlush = 16384u;

    struct PackedGradCmd {
        keel::f32 data[kGradTexelsPerCmd * 4u]{};
    };

    struct DrawBatch {
        BatchKind kind{BatchKind::Quads};
        keel::u32 first{0};
        keel::u32 count{0};
        GLuint tex{0};
        bool isLcd{false};
        bool allOpaqueSharp{false};
        keel::u32 lcdRgbKey{0u};
        ScissorState scissor{};
        keel::u16 roundedClipIdx{0u};
        Rect boundsPx{};
    };

    // Lazy GPU backdrop-blur & Glass SDF pipeline resources (0 VRAM / 0 cost when unused)
    static constexpr keel::usize kBlurLevels = 3u;
    static constexpr keel::u32 kMaxBlurCapturesPerFrame = 64u;
    static constexpr keel::u32 kGlassCapStep = 256u;         // Always a multiple of (1 << kBlurLevels) = 8
    static constexpr keel::u32 kGlassShrinkDelayFrames = 90u; // Hysteresis before shrinking oversized FBOs
    static constexpr keel::u32 kGlassIdleReleaseFrames = 180u;
    bool fboSupported{false};
    bool glassInitFailed{false};
    bool usedGlassPrevFrame{false};
    bool usedGlassThisFrame{false};
    bool renderingToSceneFbo{false};
    bool blurValid{false};
    bool backdropDirtyAny{false};
    Rect dirtyBackdropPx{};
    keel::f32 cachedBlurOffset{0.0f};
    keel::u32 blurCapturesThisFrame{0};

    keel::u32 glassCapW{0};
    keel::u32 glassCapH{0};
    keel::u32 glassActiveW{0};
    keel::u32 glassActiveH{0};
    keel::u32 glassShrinkStreak{0};
    keel::u32 glassUnusedStreak{0};
    keel::u32 glassFboAllocCount{0};
    GLuint activeTargetFbo{0};
    GLuint emptyVao{0};

    // Lazy hardware depth-buffered 3D scene pass (4x MSAA + 24-bit depth when supported)
    bool init3dFailed{false};
    bool used3dThisFrame{false};
    keel::u64 last3dUsedFrame{0};
    GLuint tri3dProg{0};
    GLint tri3dLocViewport{-1};
    GLuint tri3dVao{0};
    GLuint tri3dVbo{0};
    GLuint tri3dEbo{0};
    keel::usize tri3dVboCap{0};
    keel::usize tri3dEboCap{0};
    GLuint line3dProg{0};
    GLint line3dLocViewport{-1};
    GLuint line3dVao{0};
    GLuint line3dVbo{0};
    keel::usize line3dVboCap{0};
    GLuint resolveFbo3d{0};
    GLuint colorTex3d{0};
    GLuint depthRbo3d{0};
    GLuint msaaFbo3d{0};
    GLuint msaaColorRbo3d{0};
    GLuint msaaDepthRbo3d{0};
    keel::i32 msaaSamples3d{0};
    keel::u32 fbo3dCapW{0};
    keel::u32 fbo3dCapH{0};
    keel::Array<Tri3DGpu> gpu3dVertScratch;
    keel::Array<Line3DGpu> gpu3dLineScratch;

    // Retained offscreen GPU layer cache (LRU-bounded)
    struct CachedGpuLayer {
        GLuint fbo{0};
        GLuint tex{0};
        keel::u32 capW{0};
        keel::u32 capH{0};
        keel::u32 activeW{0};
        keel::u32 activeH{0};
        keel::u64 stateHash{0};
        keel::u64 lastUsedFrame{0};
        bool valid{false};
    };
    static constexpr keel::usize kMaxCachedLayers = 32u;
    static constexpr keel::u64 kMaxCachedLayerBytes = 256u * 1024u * 1024u;
    static constexpr keel::u64 kCachedLayerIdleFrames = 120u;
    keel::HashMap<keel::u64, CachedGpuLayer> layerCache;

    [[nodiscard]] GLuint CurrentDrawFbo() const noexcept {
        return renderingToSceneFbo ? sceneFbo : activeTargetFbo;
    }
    GLuint sceneFbo{0};
    GLuint sceneTex{0};
    GLuint sceneStencilRbo{0};
    GLuint sceneSnapFbo{0};
    GLuint sceneSnapTex{0};
    GLuint blurFbo[kBlurLevels]{};
    GLuint blurTex[kBlurLevels]{};
    keel::u32 blurCapW[kBlurLevels]{};
    keel::u32 blurCapH[kBlurLevels]{};

    GLuint kawaseDownProg{0};
    GLint kawaseDownLocTex{-1};
    GLint kawaseDownLocHalfPx{-1};
    GLint kawaseDownLocOffset{-1};
    GLint kawaseDownLocUvClamp{-1};

    GLuint kawaseUpProg{0};
    GLint kawaseUpLocTex{-1};
    GLint kawaseUpLocHalfPx{-1};
    GLint kawaseUpLocOffset{-1};
    GLint kawaseUpLocUvClamp{-1};

    GLuint blitProg{0};
    GLint blitLocTex{-1};
    GLint blitLocUvScale{-1};

    GLuint glassProg{0};
    GLint glassLocViewport{-1};
    GLint glassLocTexCap{-1};
    GLint glassLocRect{-1};
    GLint glassLocSceneTex{-1};
    GLint glassLocBlurTex{-1};
    GLint glassLocTint{-1};
    GLint glassLocTintEnd{-1};
    GLint glassLocTintAxis{-1};
    GLint glassLocTintRadial{-1};
    GLint glassLocBorderColor{-1};
    GLint glassLocBorderColorEnd{-1};
    GLint glassLocRimColor{-1};
    GLint glassLocA{-1};
    GLint glassLocB{-1};
    GLint glassLocClipCount{-1};
    GLint glassLocClipRects{-1};
    GLint glassLocClipRadii{-1};

    // Lazy instanced GPU gradient rounded-rect pipeline (3-slot RGBA32F data-texture ring + texelFetch)
    static constexpr keel::u32 kGradTexRingSize = 3u;
    bool gradInitFailed{false};
    bool gradReadyThisFlush{false};
    GLuint gradProg{0};
    GLuint gradDataTex[kGradTexRingSize]{};
    keel::u32 gradDataTexHeight[kGradTexRingSize]{};
    keel::u32 gradDataTexSlot{0u};
    GLuint activeGradDataTex{0u};
    GLint gradLocViewport{-1};
    GLint gradLocFirst{-1};
    GLint gradLocData{-1};
    GLint gradLocClipCount{-1};
    GLint gradLocClipRects{-1};
    GLint gradLocClipRadii{-1};

    static constexpr keel::usize kTimerQueryCount = 4u;
    bool timerQueriesSupported{false};
    bool timerQueryInFlight{false};
    GLuint timerQueries[kTimerQueryCount]{};
    bool timerQueryPending[kTimerQueryCount]{};
    keel::usize timerQueryWriteIdx{0};
    keel::usize timerQueryReadIdx{0};
    keel::f32 lastGpuFrameTimeMs{0.0f};
    bool hasLastGpuFrameTime{false};

    keel::Array<QuadInstance> frameQuads;
    keel::Array<TriVertex> frameTris;
    keel::Array<GlassDrawCmd> frameGlass;
    keel::Array<PackedGradCmd> frameGrads;
    keel::Array<DrawBatch> drawBatches;
    keel::Array<RoundedClipSnapshot> roundedClipTable;
    ScissorState curScissor{};
    keel::u16 curRoundedClipIdx{0u};

    keel::u32 fbWidth{0};
    keel::u32 fbHeight{0};
    keel::f32 scale{1.0f};
    keel::f32 xfScale{1.0f};
    Vec2 xfOffset{0.0f, 0.0f};
    struct RoundedClipEntry {
        Rect rect{};
        keel::f32 radius{0.0f};
        keel::usize depth{0};
    };

    keel::SmallArray<TransformState, 8> transformStack;
    keel::SmallArray<Rect, 16> clipStack;
    keel::SmallArray<RoundedClipEntry, 8> roundedClipStack;
    TextRenderSettings textSettings{};

#if GUIKIT_HAS_TEXT_RASTERIZER
    TextEngine ft;
    keel::HashMap<AtlasKey, AtlasGlyph> atlasMap;
    keel::u32 shelfX{1};
    keel::u32 shelfY{1};
    keel::u32 shelfH{0};

    keel::HashMap<AtlasKey, AtlasGlyph> atlasLcdMap;
    keel::u32 lcdShelfX{1};
    keel::u32 lcdShelfY{1};
    keel::u32 lcdShelfH{0};
    keel::Array<keel::u8> lcdUploadScratch;
#endif

    [[nodiscard]] keel::f32 EffScale() const noexcept { return scale * xfScale; }

    [[nodiscard]] Vec2 PxPt(Vec2 p) const noexcept {
        return Vec2{
            (p.x * xfScale + xfOffset.x) * scale,
            (p.y * xfScale + xfOffset.y) * scale
        };
    }

    [[nodiscard]] Rect PxRect(Rect r) const noexcept {
        const keel::f32 eff = EffScale();
        return Rect(
            (r.x * xfScale + xfOffset.x) * scale,
            (r.y * xfScale + xfOffset.y) * scale,
            r.w * eff,
            r.h * eff
        );
    }

    bool Init(GlProcAddressFn procLoader, bool loadDefaultFonts) {
#if GUIKIT_HAS_TEXT_RASTERIZER
        if (loadDefaultFonts && ft.IsAvailable()) {
            keel::discard(ft.LoadDefaultEmbeddedFonts());
        }
#else
        keel::unused(loadDefaultFonts);
#endif
        if (!gl.Load(procLoader)) {
            return false;
        }

        if (const GLubyte* ver = gl.GetString(kGlVersion)) {
            glVersion = keel::String::from(reinterpret_cast<const char*>(ver));
            isDesktopGl = (glVersion.as_ref().find("OpenGL ES") == keel::StringRef::npos);
        }
        if (const GLubyte* ren = gl.GetString(kGlRenderer)) {
            glRenderer = keel::String::from(reinterpret_cast<const char*>(ren));
        }

        dualSourceLcd = false;
        if (isDesktopGl && gl.GetIntegerv) {
            while (gl.GetError() != 0u) {}
            GLint maxDual = 0;
            gl.GetIntegerv(kGlMaxDualSourceDrawBuffers, &maxDual);
            if (gl.GetError() == 0u && maxDual >= 1) {
                dualSourceLcd = true;
            }
        }

        rectProg = LinkProgram(gl, isDesktopGl, kRectVertBody, kRectFragBody);
        quadProg = LinkProgram(
            gl,
            isDesktopGl,
            kQuadVertBody,
            kQuadFragBody,
            dualSourceLcd ? "#define GUIKIT_DUAL_SOURCE_LCD 1\n" : nullptr
        );
        if (quadProg == 0u && dualSourceLcd) {
            dualSourceLcd = false;
            quadProg = LinkProgram(gl, isDesktopGl, kQuadVertBody, kQuadFragBody);
        }
        triProg = LinkProgram(gl, isDesktopGl, kTriVertBody, kTriFragBody);
        if (rectProg == 0u || quadProg == 0u || triProg == 0u) {
            Shutdown();
            return false;
        }

        rectUniformViewport = gl.GetUniformLocation(rectProg, "u_Viewport");
        rectUniformClipCount = gl.GetUniformLocation(rectProg, "u_ClipCount");
        rectUniformClipRects = gl.GetUniformLocation(rectProg, "u_ClipRects[0]");
        if (rectUniformClipRects < 0) {
            rectUniformClipRects = gl.GetUniformLocation(rectProg, "u_ClipRects");
        }
        rectUniformClipRadii = gl.GetUniformLocation(rectProg, "u_ClipRadii");

        quadUniformViewport = gl.GetUniformLocation(quadProg, "u_Viewport");
        quadUniformTex = gl.GetUniformLocation(quadProg, "u_Tex");
        quadUniformClipCount = gl.GetUniformLocation(quadProg, "u_ClipCount");
        quadUniformClipRects = gl.GetUniformLocation(quadProg, "u_ClipRects[0]");
        if (quadUniformClipRects < 0) {
            quadUniformClipRects = gl.GetUniformLocation(quadProg, "u_ClipRects");
        }
        quadUniformClipRadii = gl.GetUniformLocation(quadProg, "u_ClipRadii");
        triUniformViewport = gl.GetUniformLocation(triProg, "u_Viewport");
        triUniformClipCount = gl.GetUniformLocation(triProg, "u_ClipCount");
        triUniformClipRects = gl.GetUniformLocation(triProg, "u_ClipRects[0]");
        if (triUniformClipRects < 0) {
            triUniformClipRects = gl.GetUniformLocation(triProg, "u_ClipRects");
        }
        triUniformClipRadii = gl.GetUniformLocation(triProg, "u_ClipRadii");

        // Setup Quad Instanced VAO + VBO
        gl.GenVertexArrays(1, &quadVao);
        gl.GenBuffers(1, &quadInstanceVbo);
        gl.BindVertexArray(quadVao);
        gl.BindBuffer(kGlArrayBuffer, quadInstanceVbo);

        const GLsizei stride = keel::as<GLsizei>(sizeof(QuadInstance));
        for (GLuint loc = 0; loc < 5; ++loc) {
            gl.EnableVertexAttribArray(loc);
            const auto offset = keel::as<keel::usize>(loc) * 4u * sizeof(keel::f32);
            gl.VertexAttribPointer(loc, 4, kGlFloat, kGlFalse, stride, reinterpret_cast<const void*>(offset));
            gl.VertexAttribDivisor(loc, 1);
        }

        // Setup Triangle VAO + VBO
        gl.GenVertexArrays(1, &triVao);
        gl.GenBuffers(1, &triVbo);
        gl.BindVertexArray(triVao);
        gl.BindBuffer(kGlArrayBuffer, triVbo);
        gl.EnableVertexAttribArray(0);
        gl.VertexAttribPointer(0, 2, kGlFloat, kGlFalse, keel::as<GLsizei>(sizeof(TriVertex)), reinterpret_cast<const void*>(0));
        gl.EnableVertexAttribArray(1);
        gl.VertexAttribPointer(1, 4, kGlFloat, kGlFalse, keel::as<GLsizei>(sizeof(TriVertex)), reinterpret_cast<const void*>(2u * sizeof(keel::f32)));

        // Setup GPU Shader Pass unit-quad VAO + VBO
        static constexpr keel::f32 kUnitQuadUvs[12] = {
            0.0f, 0.0f, 1.0f, 0.0f, 1.0f, 1.0f,
            0.0f, 0.0f, 1.0f, 1.0f, 0.0f, 1.0f
        };
        gl.GenVertexArrays(1, &passQuadVao);
        gl.GenBuffers(1, &passQuadVbo);
        gl.BindVertexArray(passQuadVao);
        gl.BindBuffer(kGlArrayBuffer, passQuadVbo);
        gl.BufferData(kGlArrayBuffer, keel::as<GLsizeiptr>(sizeof(kUnitQuadUvs)), kUnitQuadUvs, kGlStaticDraw);
        gl.EnableVertexAttribArray(0);
        gl.VertexAttribPointer(0, 2, kGlFloat, kGlFalse, keel::as<GLsizei>(2u * sizeof(keel::f32)), reinterpret_cast<const void*>(0));
        gl.BindVertexArray(0);

        // 1x1 white fallback texture
        gl.GenTextures(1, &whiteTex);
        gl.BindTexture(kGlTexture2D, whiteTex);
        gl.TexParameteri(kGlTexture2D, kGlTextureMinFilter, keel::as<GLint>(kGlNearest));
        gl.TexParameteri(kGlTexture2D, kGlTextureMagFilter, keel::as<GLint>(kGlNearest));
        gl.TexParameteri(kGlTexture2D, kGlTextureWrapS, keel::as<GLint>(kGlClampToEdge));
        gl.TexParameteri(kGlTexture2D, kGlTextureWrapT, keel::as<GLint>(kGlClampToEdge));
        const keel::u32 whitePx = 0xFFFFFFFFu;
        gl.TexImage2D(kGlTexture2D, 0, keel::as<GLint>(kGlRgba8), 1, 1, 0, kGlRgba, kGlUnsignedByte, &whitePx);

        // 1024x1024 R8 glyph atlas texture (GL_NEAREST for bit-exact 1:1 pixel-snapped UI glyphs)
        gl.GenTextures(1, &atlasTex);
        gl.BindTexture(kGlTexture2D, atlasTex);
        gl.TexParameteri(kGlTexture2D, kGlTextureMinFilter, keel::as<GLint>(kGlNearest));
        gl.TexParameteri(kGlTexture2D, kGlTextureMagFilter, keel::as<GLint>(kGlNearest));
        gl.TexParameteri(kGlTexture2D, kGlTextureWrapS, keel::as<GLint>(kGlClampToEdge));
        gl.TexParameteri(kGlTexture2D, kGlTextureWrapT, keel::as<GLint>(kGlClampToEdge));
        gl.PixelStorei(kGlUnpackAlignment, 1);
        keel::Array<keel::u8> zeroAtlas(keel::as<keel::usize>(kAtlasSize) * kAtlasSize, 0u);
        gl.TexImage2D(
            kGlTexture2D,
            0,
            keel::as<GLint>(kGlR8),
            keel::as<GLsizei>(kAtlasSize),
            keel::as<GLsizei>(kAtlasSize),
            0,
            kGlRed,
            kGlUnsignedByte,
            zeroAtlas.data()
        );

        gl.GenTextures(1, &transientPixelsTex);
        gl.BindTexture(kGlTexture2D, transientPixelsTex);
        gl.TexParameteri(kGlTexture2D, kGlTextureMinFilter, keel::as<GLint>(kGlLinear));
        gl.TexParameteri(kGlTexture2D, kGlTextureMagFilter, keel::as<GLint>(kGlLinear));
        gl.TexParameteri(kGlTexture2D, kGlTextureWrapS, keel::as<GLint>(kGlClampToEdge));
        gl.TexParameteri(kGlTexture2D, kGlTextureWrapT, keel::as<GLint>(kGlClampToEdge));

        gl.BindTexture(kGlTexture2D, 0);
        roundedClipTable.clear();
        roundedClipTable.push_back(RoundedClipSnapshot{});

        // Query active MSAA sample count & default framebuffer stencil bit depth
        if (gl.GetIntegerv) {
            while (gl.GetError() != 0u) {}
            GLint samples = 0;
            gl.GetIntegerv(kGlSamples, &samples);
            if (gl.GetError() == 0u && samples > 0) {
                msaaSamples = keel::as<keel::i32>(samples);
            }
        }
#if !defined(__EMSCRIPTEN__)
        if (gl.GetFramebufferAttachmentParameteriv) {
            while (gl.GetError() != 0u) {}
            GLint bits = 0;
            gl.GetFramebufferAttachmentParameteriv(
                kGlFramebuffer, kGlStencil, kGlFramebufferAttachmentStencilSize, &bits
            );
            if (gl.GetError() == 0u && bits > 0) {
                stencilBits = keel::as<keel::i32>(bits);
            }
        }
#endif
        if (stencilBits == 0 && gl.GetIntegerv) {
            while (gl.GetError() != 0u) {}
            GLint bits = 0;
            gl.GetIntegerv(kGlStencilBits, &bits);
            if (gl.GetError() == 0u && bits > 0) {
                stencilBits = keel::as<keel::i32>(bits);
            }
        }
        if (stencilBits > 0 && gl.ClearStencil) {
            gl.ClearStencil(0);
        }

        if (isDesktopGl && gl.GenQueries && gl.DeleteQueries && gl.BeginQuery && gl.EndQuery &&
            gl.GetQueryObjectiv && gl.GetQueryObjectui64v) {
            gl.GenQueries(keel::as<GLsizei>(kTimerQueryCount), timerQueries);
            timerQueriesSupported = (timerQueries[0] != 0u);
        }

        fboSupported = gl.HasFramebufferOps();
        initialized = true;
        return true;
    }

    static Rect UnionRect(Rect a, Rect b) noexcept {
        if (b.w <= 0.0f || b.h <= 0.0f) return a;
        if (a.w <= 0.0f || a.h <= 0.0f) return b;
        const keel::f32 x0 = keel::min(a.x, b.x);
        const keel::f32 y0 = keel::min(a.y, b.y);
        const keel::f32 x1 = keel::max(a.Right(), b.Right());
        const keel::f32 y1 = keel::max(a.Bottom(), b.Bottom());
        return Rect(x0, y0, x1 - x0, y1 - y0);
    }

    static bool RectsOverlap(Rect a, Rect b) noexcept {
        if (a.w <= 0.0f || a.h <= 0.0f || b.w <= 0.0f || b.h <= 0.0f) return false;
        return a.x < b.Right() && a.Right() > b.x && a.y < b.Bottom() && a.Bottom() > b.y;
    }

    static keel::f32 ComputeKawaseOffset(keel::f32 blurRadiusPx) noexcept {
        return keel::clamp(blurRadiusPx * 0.14f, 0.85f, 2.8f);
    }

    void MarkBackdropDirty(Rect r) noexcept {
        if (!renderingToSceneFbo) return;
        dirtyBackdropPx = UnionRect(dirtyBackdropPx, r);
        backdropDirtyAny = (dirtyBackdropPx.w > 0.0f && dirtyBackdropPx.h > 0.0f);
    }

    void MarkBackdropDirtyFull() noexcept {
        if (!renderingToSceneFbo) return;
        dirtyBackdropPx = Rect(0.0f, 0.0f, keel::as<keel::f32>(fbWidth), keel::as<keel::f32>(fbHeight));
        backdropDirtyAny = true;
        blurValid = false;
        cachedBlurOffset = 0.0f;
    }

    void ReleaseGlassFbos() noexcept {
        if (gl.DeleteFramebuffers) {
            if (sceneFbo != 0u) gl.DeleteFramebuffers(1, &sceneFbo);
            if (sceneSnapFbo != 0u) gl.DeleteFramebuffers(1, &sceneSnapFbo);
            for (keel::usize i = 0u; i < kBlurLevels; ++i) {
                if (blurFbo[i] != 0u) gl.DeleteFramebuffers(1, &blurFbo[i]);
                blurFbo[i] = 0u;
            }
        }
        if (gl.DeleteRenderbuffers && sceneStencilRbo != 0u) {
            gl.DeleteRenderbuffers(1, &sceneStencilRbo);
        }
        if (gl.DeleteTextures) {
            if (sceneTex != 0u) gl.DeleteTextures(1, &sceneTex);
            if (sceneSnapTex != 0u) gl.DeleteTextures(1, &sceneSnapTex);
            for (keel::usize i = 0u; i < kBlurLevels; ++i) {
                if (blurTex[i] != 0u) gl.DeleteTextures(1, &blurTex[i]);
                blurTex[i] = 0u;
                blurCapW[i] = 0u;
                blurCapH[i] = 0u;
            }
        }
        sceneFbo = sceneTex = sceneStencilRbo = sceneSnapFbo = sceneSnapTex = 0u;
        glassCapW = glassCapH = 0u;
        glassActiveW = glassActiveH = 0u;
        glassShrinkStreak = 0u;
        blurValid = false;
        cachedBlurOffset = 0.0f;
    }

    void ReleaseGlassAll() noexcept {
        ReleaseGlassFbos();
        if (gl.DeleteProgram) {
            if (kawaseDownProg != 0u) gl.DeleteProgram(kawaseDownProg);
            if (kawaseUpProg != 0u) gl.DeleteProgram(kawaseUpProg);
            if (blitProg != 0u) gl.DeleteProgram(blitProg);
            if (glassProg != 0u) gl.DeleteProgram(glassProg);
        }
        kawaseDownProg = kawaseUpProg = blitProg = glassProg = 0u;
    }

    void ReleaseGradResources() noexcept {
        if (gl.DeleteTextures) {
            for (keel::u32 i = 0u; i < kGradTexRingSize; ++i) {
                if (gradDataTex[i] != 0u) {
                    gl.DeleteTextures(1, &gradDataTex[i]);
                }
                gradDataTex[i] = 0u;
                gradDataTexHeight[i] = 0u;
            }
        }
        if (gl.DeleteProgram && gradProg != 0u) {
            gl.DeleteProgram(gradProg);
        }
        gradDataTexSlot = 0u;
        activeGradDataTex = 0u;
        gradProg = 0u;
        gradReadyThisFlush = false;
    }

    [[nodiscard]] bool EnsureGradProgram() noexcept {
        if (!initialized || gradInitFailed) return false;
        if (emptyVao == 0u) {
            gl.GenVertexArrays(1, &emptyVao);
        }
        if (gradProg == 0u) {
            gradProg = LinkProgram(gl, isDesktopGl, kGradVertBody, kGradFragBody);
            if (gradProg == 0u) {
                gradInitFailed = true;
                return false;
            }
            gradLocViewport = gl.GetUniformLocation(gradProg, "u_Viewport");
            gradLocFirst = gl.GetUniformLocation(gradProg, "u_FirstGrad");
            gradLocData = gl.GetUniformLocation(gradProg, "u_GradData");
            gradLocClipCount = gl.GetUniformLocation(gradProg, "u_ClipCount");
            gradLocClipRects = gl.GetUniformLocation(gradProg, "u_ClipRects[0]");
            if (gradLocClipRects < 0) gradLocClipRects = gl.GetUniformLocation(gradProg, "u_ClipRects");
            gradLocClipRadii = gl.GetUniformLocation(gradProg, "u_ClipRadii");
        }
        if (gradDataTex[0] == 0u) {
            gl.GenTextures(keel::as<GLsizei>(kGradTexRingSize), gradDataTex);
            gl.ActiveTexture(kGlTexture0);
            for (keel::u32 i = 0u; i < kGradTexRingSize; ++i) {
                gl.BindTexture(kGlTexture2D, gradDataTex[i]);
                gl.TexParameteri(kGlTexture2D, kGlTextureMinFilter, keel::as<GLint>(kGlNearest));
                gl.TexParameteri(kGlTexture2D, kGlTextureMagFilter, keel::as<GLint>(kGlNearest));
                gl.TexParameteri(kGlTexture2D, kGlTextureWrapS, keel::as<GLint>(kGlClampToEdge));
                gl.TexParameteri(kGlTexture2D, kGlTextureWrapT, keel::as<GLint>(kGlClampToEdge));
                gradDataTexHeight[i] = 0u;
            }
            gl.BindTexture(kGlTexture2D, 0u);
        }
        return true;
    }

    [[nodiscard]] bool UploadGradDataTexture() noexcept {
        if (frameGrads.empty()) {
            activeGradDataTex = 0u;
            return false;
        }
        if (!EnsureGradProgram()) {
            activeGradDataTex = 0u;
            return false;
        }
        gradDataTexSlot = (gradDataTexSlot + 1u) % kGradTexRingSize;
        const GLuint dstTex = gradDataTex[gradDataTexSlot];
        if (dstTex == 0u) {
            activeGradDataTex = 0u;
            return false;
        }
        keel::u32& dstHeight = gradDataTexHeight[gradDataTexSlot];
        const keel::u32 count = keel::as<keel::u32>(frameGrads.size());
        const keel::u32 rowsNeeded = (count + kGradCmdsPerRow - 1u) / kGradCmdsPerRow;
        gl.ActiveTexture(kGlTexture0);
        gl.BindTexture(kGlTexture2D, dstTex);
        gl.PixelStorei(kGlUnpackAlignment, 4);
        if (rowsNeeded > dstHeight) {
            const keel::u32 newH = keel::max<keel::u32>(rowsNeeded, keel::max<keel::u32>(4u, dstHeight * 2u));
            gl.TexImage2D(
                kGlTexture2D,
                0,
                keel::as<GLint>(kGlRgba32f),
                keel::as<GLsizei>(kGradTexWidth),
                keel::as<GLsizei>(newH),
                0,
                kGlRgba,
                kGlFloat,
                nullptr
            );
            dstHeight = newH;
        }
        const keel::u32 fullRows = count / kGradCmdsPerRow;
        if (fullRows > 0u) {
            gl.TexSubImage2D(
                kGlTexture2D,
                0,
                0,
                0,
                keel::as<GLsizei>(kGradTexWidth),
                keel::as<GLsizei>(fullRows),
                kGlRgba,
                kGlFloat,
                frameGrads.data()
            );
        }
        const keel::u32 rem = count % kGradCmdsPerRow;
        if (rem > 0u) {
            gl.TexSubImage2D(
                kGlTexture2D,
                0,
                0,
                keel::as<GLint>(fullRows),
                keel::as<GLsizei>(rem * kGradTexelsPerCmd),
                1,
                kGlRgba,
                kGlFloat,
                frameGrads.data() + keel::as<keel::usize>(fullRows) * kGradCmdsPerRow
            );
        }
        gl.BindTexture(kGlTexture2D, 0u);
        activeGradDataTex = dstTex;
        return true;
    }

    [[nodiscard]] bool CreateColorFbo(GLuint& outFbo, GLuint& outTex, keel::u32 w, keel::u32 h, GLuint* outStencilRbo = nullptr) noexcept {
        gl.GenTextures(1, &outTex);
        gl.ActiveTexture(kGlTexture0);
        gl.BindTexture(kGlTexture2D, outTex);
        gl.TexParameteri(kGlTexture2D, kGlTextureMinFilter, keel::as<GLint>(kGlLinear));
        gl.TexParameteri(kGlTexture2D, kGlTextureMagFilter, keel::as<GLint>(kGlLinear));
        gl.TexParameteri(kGlTexture2D, kGlTextureWrapS, keel::as<GLint>(kGlClampToEdge));
        gl.TexParameteri(kGlTexture2D, kGlTextureWrapT, keel::as<GLint>(kGlClampToEdge));
        gl.TexImage2D(
            kGlTexture2D,
            0,
            keel::as<GLint>(kGlRgba8),
            keel::as<GLsizei>(w),
            keel::as<GLsizei>(h),
            0,
            kGlRgba,
            kGlUnsignedByte,
            nullptr
        );

        gl.GenFramebuffers(1, &outFbo);
        gl.BindFramebuffer(kGlFramebuffer, outFbo);
        gl.FramebufferTexture2D(kGlFramebuffer, kGlColorAttachment0, kGlTexture2D, outTex, 0);

        if (outStencilRbo != nullptr && stencilBits > 0) {
            gl.GenRenderbuffers(1, outStencilRbo);
            gl.BindRenderbuffer(kGlRenderbuffer, *outStencilRbo);
            gl.RenderbufferStorage(kGlRenderbuffer, kGlStencilIndex8, keel::as<GLsizei>(w), keel::as<GLsizei>(h));
            gl.FramebufferRenderbuffer(kGlFramebuffer, kGlStencilAttachment, kGlRenderbuffer, *outStencilRbo);
            gl.BindRenderbuffer(kGlRenderbuffer, 0u);
        }

        const GLenum status = gl.CheckFramebufferStatus(kGlFramebuffer);
        gl.BindFramebuffer(kGlFramebuffer, 0u);
        gl.BindTexture(kGlTexture2D, 0u);
        return status == kGlFramebufferComplete;
    }

    [[nodiscard]] static constexpr keel::u32 AlignUpGlassCap(keel::u32 v) noexcept {
        const keel::u32 clamped = (v < 64u) ? 64u : v;
        return (clamped + (kGlassCapStep - 1u)) & ~(kGlassCapStep - 1u);
    }

    [[nodiscard]] bool EnsureGlassResources() noexcept {
        if (!initialized || !fboSupported || glassInitFailed || fbWidth == 0u || fbHeight == 0u) {
            return false;
        }
        if (emptyVao == 0u) {
            gl.GenVertexArrays(1, &emptyVao);
        }
        if (glassProg == 0u) {
            kawaseDownProg = LinkProgram(gl, isDesktopGl, kFullscreenVertBody, kKawaseDownFragBody);
            kawaseUpProg = LinkProgram(gl, isDesktopGl, kFullscreenVertBody, kKawaseUpFragBody);
            blitProg = LinkProgram(gl, isDesktopGl, kFullscreenVertBody, kBlitFragBody);
            glassProg = LinkProgram(gl, isDesktopGl, kGlassVertBody, kGlassFragBody);
            if (kawaseDownProg == 0u || kawaseUpProg == 0u || blitProg == 0u || glassProg == 0u) {
                ReleaseGlassAll();
                glassInitFailed = true;
                return false;
            }
            kawaseDownLocTex = gl.GetUniformLocation(kawaseDownProg, "u_Tex");
            kawaseDownLocHalfPx = gl.GetUniformLocation(kawaseDownProg, "u_HalfPixel");
            kawaseDownLocOffset = gl.GetUniformLocation(kawaseDownProg, "u_Offset");
            kawaseDownLocUvClamp = gl.GetUniformLocation(kawaseDownProg, "u_UvClamp");

            kawaseUpLocTex = gl.GetUniformLocation(kawaseUpProg, "u_Tex");
            kawaseUpLocHalfPx = gl.GetUniformLocation(kawaseUpProg, "u_HalfPixel");
            kawaseUpLocOffset = gl.GetUniformLocation(kawaseUpProg, "u_Offset");
            kawaseUpLocUvClamp = gl.GetUniformLocation(kawaseUpProg, "u_UvClamp");

            blitLocTex = gl.GetUniformLocation(blitProg, "u_Tex");
            blitLocUvScale = gl.GetUniformLocation(blitProg, "u_UvScale");

            glassLocViewport = gl.GetUniformLocation(glassProg, "u_Viewport");
            glassLocTexCap = gl.GetUniformLocation(glassProg, "u_TexCap");
            glassLocRect = gl.GetUniformLocation(glassProg, "u_Rect");
            glassLocSceneTex = gl.GetUniformLocation(glassProg, "u_SceneTex");
            glassLocBlurTex = gl.GetUniformLocation(glassProg, "u_BlurTex");
            glassLocTint = gl.GetUniformLocation(glassProg, "u_Tint");
            glassLocTintEnd = gl.GetUniformLocation(glassProg, "u_TintEnd");
            glassLocTintAxis = gl.GetUniformLocation(glassProg, "u_TintAxis");
            glassLocTintRadial = gl.GetUniformLocation(glassProg, "u_TintRadial");
            glassLocBorderColor = gl.GetUniformLocation(glassProg, "u_BorderColor");
            glassLocBorderColorEnd = gl.GetUniformLocation(glassProg, "u_BorderColorEnd");
            glassLocRimColor = gl.GetUniformLocation(glassProg, "u_RimColor");
            glassLocA = gl.GetUniformLocation(glassProg, "u_GlassA");
            glassLocB = gl.GetUniformLocation(glassProg, "u_GlassB");
            glassLocClipCount = gl.GetUniformLocation(glassProg, "u_ClipCount");
            glassLocClipRects = gl.GetUniformLocation(glassProg, "u_ClipRects[0]");
            if (glassLocClipRects < 0) {
                glassLocClipRects = gl.GetUniformLocation(glassProg, "u_ClipRects");
            }
            glassLocClipRadii = gl.GetUniformLocation(glassProg, "u_ClipRadii");
        }

        const keel::u32 wantCapW = AlignUpGlassCap(fbWidth);
        const keel::u32 wantCapH = AlignUpGlassCap(fbHeight);
        const bool needGrow = (sceneFbo == 0u) || (fbWidth > glassCapW) || (fbHeight > glassCapH);
        bool needShrink = false;
        if (!needGrow && (wantCapW < glassCapW || wantCapH < glassCapH)) {
            const keel::u64 wantArea = keel::as<keel::u64>(wantCapW) * keel::as<keel::u64>(wantCapH);
            const keel::u64 curArea  = keel::as<keel::u64>(glassCapW) * keel::as<keel::u64>(glassCapH);
            if (wantArea * 2u <= curArea) {
                ++glassShrinkStreak;
                needShrink = (glassShrinkStreak >= kGlassShrinkDelayFrames);
            } else {
                glassShrinkStreak = 0u;
            }
        } else {
            glassShrinkStreak = 0u;
        }

        if (needGrow || needShrink) {
            ReleaseGlassFbos();
            bool ok = CreateColorFbo(sceneFbo, sceneTex, wantCapW, wantCapH, &sceneStencilRbo);
            ok = ok && CreateColorFbo(sceneSnapFbo, sceneSnapTex, wantCapW, wantCapH, nullptr);
            keel::u32 lw = wantCapW;
            keel::u32 lh = wantCapH;
            for (keel::usize i = 0u; i < kBlurLevels && ok; ++i) {
                lw = keel::max<keel::u32>(1u, lw >> 1u);
                lh = keel::max<keel::u32>(1u, lh >> 1u);
                blurCapW[i] = lw;
                blurCapH[i] = lh;
                ok = CreateColorFbo(blurFbo[i], blurTex[i], lw, lh, nullptr);
            }
            if (!ok) {
                ReleaseGlassFbos();
                glassInitFailed = true;
                return false;
            }
            glassCapW = wantCapW;
            glassCapH = wantCapH;
            ++glassFboAllocCount;
        }

        if (glassActiveW != fbWidth || glassActiveH != fbHeight) {
            glassActiveW = fbWidth;
            glassActiveH = fbHeight;
            blurValid = false;
            cachedBlurOffset = 0.0f;
        }
        return true;
    }

    [[nodiscard]] bool EnsureSceneFboActive(bool blitExistingFromDefault) noexcept {
        if (renderingToSceneFbo) {
            return true;
        }
        if (!EnsureGlassResources()) {
            return false;
        }
        if (blitExistingFromDefault) {
            gl.Disable(kGlScissorTest);
            gl.BindFramebuffer(kGlReadFramebuffer, activeTargetFbo);
            gl.BindFramebuffer(kGlDrawFramebuffer, sceneFbo);
            gl.BlitFramebuffer(
                0, 0, keel::as<GLint>(fbWidth), keel::as<GLint>(fbHeight),
                0, 0, keel::as<GLint>(fbWidth), keel::as<GLint>(fbHeight),
                kGlColorBufferBit,
                kGlNearest
            );
        }
        gl.BindFramebuffer(kGlFramebuffer, sceneFbo);
        gl.Viewport(0, 0, keel::as<GLsizei>(fbWidth), keel::as<GLsizei>(fbHeight));
        renderingToSceneFbo = true;
        dirtyBackdropPx = Rect(0.0f, 0.0f, keel::as<keel::f32>(fbWidth), keel::as<keel::f32>(fbHeight));
        backdropDirtyAny = true;
        blurValid = false;
        cachedBlurOffset = 0.0f;
        return true;
    }

    bool RunDualKawaseBlur(Rect regionPx, keel::f32 blurRadiusPx, bool fullScreen) noexcept {
        if (!renderingToSceneFbo || sceneFbo == 0u || sceneSnapFbo == 0u) return false;

        const keel::f32 fbWf = keel::as<keel::f32>(fbWidth);
        const keel::f32 fbHf = keel::as<keel::f32>(fbHeight);
        const keel::f32 padPx = keel::max(24.0f, blurRadiusPx * 2.0f);
        Rect snapPx = fullScreen
            ? Rect(0.0f, 0.0f, fbWf, fbHf)
            : Rect(
                keel::max(0.0f, regionPx.x - padPx),
                keel::max(0.0f, regionPx.y - padPx),
                0.0f,
                0.0f
            );
        if (!fullScreen) {
            const keel::f32 x1 = keel::min(fbWf, regionPx.Right() + padPx);
            const keel::f32 y1 = keel::min(fbHf, regionPx.Bottom() + padPx);
            snapPx.w = keel::max(1.0f, x1 - snapPx.x);
            snapPx.h = keel::max(1.0f, y1 - snapPx.y);
        }

        // 1. Copy clean backdrop snapshot from sceneFbo -> sceneSnapFbo (zero texture feedback loop)
        const GLint bx0 = keel::max(0, keel::floor_i32(snapPx.x));
        const GLint bx1 = keel::min(keel::as<GLint>(fbWidth), keel::ceil_i32(snapPx.Right()));
        const GLint by0 = keel::max(0, keel::as<GLint>(fbHeight) - keel::ceil_i32(snapPx.Bottom()));
        const GLint by1 = keel::min(keel::as<GLint>(fbHeight), keel::as<GLint>(fbHeight) - keel::floor_i32(snapPx.y));
        if (bx1 <= bx0 || by1 <= by0) return false;

        gl.Disable(kGlScissorTest);
        gl.Disable(kGlBlend);
        gl.Disable(kGlStencilTest);

        gl.BindFramebuffer(kGlReadFramebuffer, sceneFbo);
        gl.BindFramebuffer(kGlDrawFramebuffer, sceneSnapFbo);
        gl.BlitFramebuffer(bx0, by0, bx1, by1, bx0, by0, bx1, by1, kGlColorBufferBit, kGlNearest);

        const keel::f32 offset = ComputeKawaseOffset(blurRadiusPx);
        gl.BindVertexArray(emptyVao);
        gl.ActiveTexture(kGlTexture0);

        auto applyLevelScissor = [&](keel::usize lvlIdx, keel::f32 extraTexels) noexcept {
            const keel::u32 capW = blurCapW[lvlIdx];
            const keel::u32 capH = blurCapH[lvlIdx];
            const keel::f32 lvlScale = 1.0f / keel::as<keel::f32>(1u << (lvlIdx + 1u));
            const GLint maxActW = keel::min(keel::as<GLint>(capW), keel::ceil_i32(fbWf * lvlScale) + 2);
            const GLint maxActH = keel::min(keel::as<GLint>(capH), keel::ceil_i32(fbHf * lvlScale) + 2);
            gl.Enable(kGlScissorTest);
            if (fullScreen) {
                gl.Scissor(0, 0, keel::max(1, maxActW), keel::max(1, maxActH));
                return;
            }
            const GLint x0 = keel::max(0, keel::floor_i32(snapPx.x * lvlScale - extraTexels));
            const GLint x1 = keel::min(maxActW, keel::ceil_i32(snapPx.Right() * lvlScale + extraTexels));
            const GLint glY0 = keel::max(0, keel::floor_i32((fbHf - snapPx.Bottom()) * lvlScale - extraTexels));
            const GLint glY1 = keel::min(maxActH, keel::ceil_i32((fbHf - snapPx.y) * lvlScale + extraTexels));
            gl.Scissor(x0, glY0, keel::max(1, x1 - x0), keel::max(1, glY1 - glY0));
        };

        auto setSourceUvClamp = [&](GLint locClamp, keel::u32 srcCapW, keel::u32 srcCapH, keel::f32 srcActW, keel::f32 srcActH) noexcept {
            if (locClamp < 0) return;
            const keel::f32 invW = 1.0f / keel::max(1.0f, keel::as<keel::f32>(srcCapW));
            const keel::f32 invH = 1.0f / keel::max(1.0f, keel::as<keel::f32>(srcCapH));
            const keel::f32 minU = 0.5f * invW;
            const keel::f32 minV = 0.5f * invH;
            const keel::f32 maxU = keel::max(minU, (keel::max(1.0f, srcActW) - 0.5f) * invW);
            const keel::f32 maxV = keel::max(minV, (keel::max(1.0f, srcActH) - 0.5f) * invH);
            gl.Uniform4f(locClamp, minU, minV, maxU, maxV);
        };

        // 2. Dual-Kawase Downsample: sceneSnapTex -> blur[0] -> blur[1] -> blur[2]
        gl.UseProgram(kawaseDownProg);
        gl.Uniform1i(kawaseDownLocTex, 0);
        gl.Uniform1f(kawaseDownLocOffset, offset);
        GLuint srcTex = sceneSnapTex;
        keel::u32 srcCapW = glassCapW;
        keel::u32 srcCapH = glassCapH;
        keel::f32 srcActW = fbWf;
        keel::f32 srcActH = fbHf;
        for (keel::usize i = 0u; i < kBlurLevels; ++i) {
            gl.BindFramebuffer(kGlFramebuffer, blurFbo[i]);
            gl.Viewport(0, 0, keel::as<GLsizei>(blurCapW[i]), keel::as<GLsizei>(blurCapH[i]));
            applyLevelScissor(i, 10.0f - keel::as<keel::f32>(i) * 2.0f);
            gl.BindTexture(kGlTexture2D, srcTex);
            gl.Uniform2f(kawaseDownLocHalfPx, 0.5f / keel::as<keel::f32>(srcCapW), 0.5f / keel::as<keel::f32>(srcCapH));
            setSourceUvClamp(kawaseDownLocUvClamp, srcCapW, srcCapH, srcActW, srcActH);
            gl.DrawArrays(kGlTriangles, 0, 3);
            srcTex = blurTex[i];
            srcCapW = blurCapW[i];
            srcCapH = blurCapH[i];
            srcActW = keel::max(1.0f, keel::ceil(srcActW * 0.5f));
            srcActH = keel::max(1.0f, keel::ceil(srcActH * 0.5f));
        }

        // 3. Dual-Kawase Upsample: blur[2] -> blur[1] -> blur[0]
        gl.UseProgram(kawaseUpProg);
        gl.Uniform1i(kawaseUpLocTex, 0);
        gl.Uniform1f(kawaseUpLocOffset, offset);
        for (keel::usize i = kBlurLevels - 1u; i > 0u; --i) {
            const keel::usize dst = i - 1u;
            const keel::f32 scaleI = 1.0f / keel::as<keel::f32>(1u << (i + 1u));
            gl.BindFramebuffer(kGlFramebuffer, blurFbo[dst]);
            gl.Viewport(0, 0, keel::as<GLsizei>(blurCapW[dst]), keel::as<GLsizei>(blurCapH[dst]));
            applyLevelScissor(dst, 4.0f);
            gl.BindTexture(kGlTexture2D, blurTex[i]);
            gl.Uniform2f(kawaseUpLocHalfPx, 0.5f / keel::as<keel::f32>(blurCapW[i]), 0.5f / keel::as<keel::f32>(blurCapH[i]));
            setSourceUvClamp(kawaseUpLocUvClamp, blurCapW[i], blurCapH[i], keel::ceil(fbWf * scaleI), keel::ceil(fbHf * scaleI));
            gl.DrawArrays(kGlTriangles, 0, 3);
        }

        // 4. Restore sceneFbo render state
        gl.Disable(kGlScissorTest);
        gl.BindFramebuffer(kGlFramebuffer, sceneFbo);
        gl.Viewport(0, 0, keel::as<GLsizei>(fbWidth), keel::as<GLsizei>(fbHeight));
        gl.Enable(kGlBlend);
        gl.BlendEquation(kGlFuncAdd);
        gl.BlendFuncSeparate(kGlSrcAlpha, kGlOneMinusSrcAlpha, kGlOne, kGlOneMinusSrcAlpha);
        return true;
    }

    // Single owner of backdrop-blur cache invalidation.
    // Invariant: once `blurValid` is true, the entire `sceneSnapTex`/`blurTex[0]` covers the viewport
    // accurately everywhere outside `dirtyBackdropPx`. Any capture includes `dirtyBackdropPx` so
    // clearing `backdropDirtyAny` can never leave uncaptured stale backdrop pixels behind.
    bool EnsureGlassBlurReady(Rect needPx, keel::f32 blurRadiusPx) noexcept {
        if (!renderingToSceneFbo || sceneFbo == 0u || sceneSnapFbo == 0u) return false;
        if (blurCapturesThisFrame >= kMaxBlurCapturesPerFrame) return false;

        const keel::f32 wantOffset = ComputeKawaseOffset(blurRadiusPx);
        const keel::f32 offsetDiff = (wantOffset > cachedBlurOffset)
            ? (wantOffset - cachedBlurOffset)
            : (cachedBlurOffset - wantOffset);
        const bool radiusChanged = blurValid && (offsetDiff > 0.75f);
        const bool dirtyHitsNeed = backdropDirtyAny && RectsOverlap(dirtyBackdropPx, needPx);
        if (blurValid && !dirtyHitsNeed && !radiusChanged) {
            return false;
        }

        const Rect capturePx = backdropDirtyAny ? UnionRect(needPx, dirtyBackdropPx) : needPx;
        const keel::f32 fbWf = keel::max(1.0f, keel::as<keel::f32>(fbWidth));
        const keel::f32 fbHf = keel::max(1.0f, keel::as<keel::f32>(fbHeight));
        const keel::f32 capArea = keel::max(0.0f, capturePx.w) * keel::max(0.0f, capturePx.h);
        const bool fullScreen =
            !blurValid ||
            (capArea >= fbWf * fbHf * 0.45f) ||
            (blurCapturesThisFrame + 1u >= kMaxBlurCapturesPerFrame);

        if (!RunDualKawaseBlur(capturePx, blurRadiusPx, fullScreen)) {
            return false;
        }
        blurValid = true;
        if (fullScreen) {
            cachedBlurOffset = wantOffset;
        }
        dirtyBackdropPx = {};
        backdropDirtyAny = false;
        ++blurCapturesThisFrame;
        return true;
    }

    void PresentSceneFboToDefault() noexcept {
        if (!renderingToSceneFbo || sceneTex == 0u || blitProg == 0u) return;
        gl.Disable(kGlScissorTest);
        gl.Disable(kGlBlend);
        gl.Disable(kGlStencilTest);
        gl.BindFramebuffer(kGlFramebuffer, activeTargetFbo);
        gl.Viewport(0, 0, keel::as<GLsizei>(fbWidth), keel::as<GLsizei>(fbHeight));
        gl.UseProgram(blitProg);
        gl.BindVertexArray(emptyVao);
        gl.ActiveTexture(kGlTexture0);
        gl.BindTexture(kGlTexture2D, sceneTex);
        gl.Uniform1i(blitLocTex, 0);
        if (blitLocUvScale >= 0) {
            gl.Uniform2f(
                blitLocUvScale,
                keel::as<keel::f32>(fbWidth) / keel::max(1.0f, keel::as<keel::f32>(glassCapW)),
                keel::as<keel::f32>(fbHeight) / keel::max(1.0f, keel::as<keel::f32>(glassCapH))
            );
        }
        gl.DrawArrays(kGlTriangles, 0, 3);
        gl.BindTexture(kGlTexture2D, 0u);
        gl.Enable(kGlBlend);
        gl.BlendFuncSeparate(kGlSrcAlpha, kGlOneMinusSrcAlpha, kGlOne, kGlOneMinusSrcAlpha);
        renderingToSceneFbo = false;
    }

    void ReleaseGpuPassCaches() noexcept {
        if (gl.DeleteProgram) {
            for (auto [k, p] : gpuPrograms) {
                keel::unused(k);
                if (p.program != 0u) {
                    gl.DeleteProgram(p.program);
                    p.program = 0u;
                }
            }
        }
        gpuPrograms.clear();

        if (gl.DeleteTextures) {
            for (auto [k, wt] : gpuWidgetTex) {
                keel::unused(k);
                if (wt.dataTex != 0u) {
                    gl.DeleteTextures(1, &wt.dataTex);
                    wt.dataTex = 0u;
                }
                if (wt.lutTex != 0u) {
                    gl.DeleteTextures(1, &wt.lutTex);
                    wt.lutTex = 0u;
                }
            }
        }
        gpuWidgetTex.clear();
        gpuRgbaScratch.clear();
    }

    void ReleaseImageCache() noexcept {
        if (gl.DeleteTextures) {
            for (auto [k, img] : imageCache) {
                keel::unused(k);
                if (img.texId != 0u) {
                    gl.DeleteTextures(1, &img.texId);
                    img.texId = 0u;
                }
            }
        }
        imageCache.clear();
        cpuImageCache.Clear();
    }

    void Release3dFbos() noexcept {
        if (gl.DeleteFramebuffers) {
            if (msaaFbo3d != 0u) gl.DeleteFramebuffers(1, &msaaFbo3d);
            if (resolveFbo3d != 0u) gl.DeleteFramebuffers(1, &resolveFbo3d);
        }
        if (gl.DeleteRenderbuffers) {
            if (msaaColorRbo3d != 0u) gl.DeleteRenderbuffers(1, &msaaColorRbo3d);
            if (msaaDepthRbo3d != 0u) gl.DeleteRenderbuffers(1, &msaaDepthRbo3d);
            if (depthRbo3d != 0u) gl.DeleteRenderbuffers(1, &depthRbo3d);
        }
        if (gl.DeleteTextures && colorTex3d != 0u) {
            gl.DeleteTextures(1, &colorTex3d);
        }
        msaaFbo3d = resolveFbo3d = msaaColorRbo3d = msaaDepthRbo3d = depthRbo3d = colorTex3d = 0u;
        fbo3dCapW = fbo3dCapH = 0u;
        msaaSamples3d = 0;
    }

    void Release3dAll() noexcept {
        Release3dFbos();
        if (gl.DeleteBuffers) {
            if (tri3dVbo != 0u) gl.DeleteBuffers(1, &tri3dVbo);
            if (tri3dEbo != 0u) gl.DeleteBuffers(1, &tri3dEbo);
            if (line3dVbo != 0u) gl.DeleteBuffers(1, &line3dVbo);
        }
        if (gl.DeleteVertexArrays) {
            if (tri3dVao != 0u) gl.DeleteVertexArrays(1, &tri3dVao);
            if (line3dVao != 0u) gl.DeleteVertexArrays(1, &line3dVao);
        }
        if (gl.DeleteProgram) {
            if (tri3dProg != 0u) gl.DeleteProgram(tri3dProg);
            if (line3dProg != 0u) gl.DeleteProgram(line3dProg);
        }
        tri3dVbo = tri3dEbo = line3dVbo = tri3dVao = line3dVao = tri3dProg = line3dProg = 0u;
        tri3dVboCap = tri3dEboCap = line3dVboCap = 0u;
        gpu3dVertScratch = {};
        gpu3dLineScratch = {};
    }

    [[nodiscard]] bool Ensure3dResources() noexcept {
        if (!initialized || !fboSupported || !gl.HasDepthOps() || init3dFailed) {
            return false;
        }
        if (tri3dProg == 0u) {
            tri3dProg = LinkProgram(gl, isDesktopGl, kTri3dVertBody, kTri3dFragBody);
            line3dProg = LinkProgram(gl, isDesktopGl, kLine3dVertBody, kLine3dFragBody);
            if (tri3dProg == 0u || line3dProg == 0u) {
                Release3dAll();
                init3dFailed = true;
                return false;
            }
            tri3dLocViewport = gl.GetUniformLocation(tri3dProg, "u_Viewport3D");
            line3dLocViewport = gl.GetUniformLocation(line3dProg, "u_Viewport3D");

            gl.GenVertexArrays(1, &tri3dVao);
            gl.GenBuffers(1, &tri3dVbo);
            gl.GenBuffers(1, &tri3dEbo);
            gl.BindVertexArray(tri3dVao);
            gl.BindBuffer(kGlArrayBuffer, tri3dVbo);
            gl.EnableVertexAttribArray(0u);
            gl.VertexAttribPointer(0u, 3, kGlFloat, kGlFalse, keel::as<GLsizei>(sizeof(Tri3DGpu)), reinterpret_cast<const void*>(0u));
            gl.EnableVertexAttribArray(1u);
            gl.VertexAttribPointer(1u, 4, kGlUnsignedByte, kGlTrue, keel::as<GLsizei>(sizeof(Tri3DGpu)), reinterpret_cast<const void*>(3u * sizeof(keel::f32)));

            gl.GenVertexArrays(1, &line3dVao);
            gl.GenBuffers(1, &line3dVbo);
            gl.BindVertexArray(line3dVao);
            gl.BindBuffer(kGlArrayBuffer, line3dVbo);
            const GLsizei lStride = keel::as<GLsizei>(sizeof(Line3DGpu));
            gl.EnableVertexAttribArray(0u);
            gl.VertexAttribPointer(0u, 4, kGlFloat, kGlFalse, lStride, reinterpret_cast<const void*>(0u));
            gl.VertexAttribDivisor(0u, 1u);
            gl.EnableVertexAttribArray(1u);
            gl.VertexAttribPointer(1u, 3, kGlFloat, kGlFalse, lStride, reinterpret_cast<const void*>(4u * sizeof(keel::f32)));
            gl.VertexAttribDivisor(1u, 1u);
            gl.EnableVertexAttribArray(2u);
            gl.VertexAttribPointer(2u, 4, kGlUnsignedByte, kGlTrue, lStride, reinterpret_cast<const void*>(7u * sizeof(keel::f32)));
            gl.VertexAttribDivisor(2u, 1u);
            gl.BindVertexArray(0u);
        }
        return true;
    }

    [[nodiscard]] bool Ensure3dFbos(keel::u32 needW, keel::u32 needH) noexcept {
        if (needW == 0u || needH == 0u) return false;
        const keel::u32 alignW = ((needW + 63u) & ~63u);
        const keel::u32 alignH = ((needH + 63u) & ~63u);
        if (resolveFbo3d != 0u && alignW <= fbo3dCapW && alignH <= fbo3dCapH) {
            return true;
        }
        const keel::u32 capW = keel::max(alignW, fbo3dCapW);
        const keel::u32 capH = keel::max(alignH, fbo3dCapH);
        Release3dFbos();

        // Resolve color texture FBO
        gl.GenTextures(1, &colorTex3d);
        gl.ActiveTexture(kGlTexture0);
        gl.BindTexture(kGlTexture2D, colorTex3d);
        gl.TexParameteri(kGlTexture2D, kGlTextureMinFilter, keel::as<GLint>(kGlNearest));
        gl.TexParameteri(kGlTexture2D, kGlTextureMagFilter, keel::as<GLint>(kGlNearest));
        gl.TexParameteri(kGlTexture2D, kGlTextureWrapS, keel::as<GLint>(kGlClampToEdge));
        gl.TexParameteri(kGlTexture2D, kGlTextureWrapT, keel::as<GLint>(kGlClampToEdge));
        gl.TexImage2D(
            kGlTexture2D, 0, keel::as<GLint>(kGlRgba8),
            keel::as<GLsizei>(capW), keel::as<GLsizei>(capH),
            0, kGlRgba, kGlUnsignedByte, nullptr
        );
        gl.GenFramebuffers(1, &resolveFbo3d);
        gl.BindFramebuffer(kGlFramebuffer, resolveFbo3d);
        gl.FramebufferTexture2D(kGlFramebuffer, kGlColorAttachment0, kGlTexture2D, colorTex3d, 0);
        gl.BindTexture(kGlTexture2D, 0u);

        // Try 4x MSAA renderbuffer FBO for razor-sharp 3D silhouette/intersection edges
        bool msaaOk = false;
        if (gl.RenderbufferStorageMultisample && gl.GetIntegerv) {
            while (gl.GetError() != 0u) {}
            GLint maxSamp = 0;
            gl.GetIntegerv(kGlMaxSamples, &maxSamp);
            const GLsizei wantSamp = (maxSamp >= 4) ? 4 : ((maxSamp >= 2) ? 2 : 0);
            if (wantSamp >= 2) {
                gl.GenFramebuffers(1, &msaaFbo3d);
                gl.BindFramebuffer(kGlFramebuffer, msaaFbo3d);
                gl.GenRenderbuffers(1, &msaaColorRbo3d);
                gl.BindRenderbuffer(kGlRenderbuffer, msaaColorRbo3d);
                gl.RenderbufferStorageMultisample(kGlRenderbuffer, wantSamp, kGlRgba8, keel::as<GLsizei>(capW), keel::as<GLsizei>(capH));
                gl.FramebufferRenderbuffer(kGlFramebuffer, kGlColorAttachment0, kGlRenderbuffer, msaaColorRbo3d);

                gl.GenRenderbuffers(1, &msaaDepthRbo3d);
                gl.BindRenderbuffer(kGlRenderbuffer, msaaDepthRbo3d);
                gl.RenderbufferStorageMultisample(kGlRenderbuffer, wantSamp, kGlDepth24Stencil8, keel::as<GLsizei>(capW), keel::as<GLsizei>(capH));
                gl.FramebufferRenderbuffer(kGlFramebuffer, kGlDepthStencilAttachment, kGlRenderbuffer, msaaDepthRbo3d);
                gl.BindRenderbuffer(kGlRenderbuffer, 0u);

                if (gl.CheckFramebufferStatus(kGlFramebuffer) == kGlFramebufferComplete) {
                    msaaSamples3d = keel::as<keel::i32>(wantSamp);
                    msaaOk = true;
                } else {
                    gl.DeleteFramebuffers(1, &msaaFbo3d);
                    gl.DeleteRenderbuffers(1, &msaaColorRbo3d);
                    gl.DeleteRenderbuffers(1, &msaaDepthRbo3d);
                    msaaFbo3d = msaaColorRbo3d = msaaDepthRbo3d = 0u;
                }
            }
        }

        if (!msaaOk) {
            gl.BindFramebuffer(kGlFramebuffer, resolveFbo3d);
            gl.GenRenderbuffers(1, &depthRbo3d);
            gl.BindRenderbuffer(kGlRenderbuffer, depthRbo3d);
            gl.RenderbufferStorage(kGlRenderbuffer, kGlDepth24Stencil8, keel::as<GLsizei>(capW), keel::as<GLsizei>(capH));
            gl.FramebufferRenderbuffer(kGlFramebuffer, kGlDepthStencilAttachment, kGlRenderbuffer, depthRbo3d);
            gl.BindRenderbuffer(kGlRenderbuffer, 0u);
        }

        gl.BindFramebuffer(kGlFramebuffer, resolveFbo3d);
        const bool resolveOk = (gl.CheckFramebufferStatus(kGlFramebuffer) == kGlFramebufferComplete);
        gl.BindFramebuffer(kGlFramebuffer, CurrentDrawFbo());
        if (!resolveOk) {
            Release3dFbos();
            init3dFailed = true;
            return false;
        }
        fbo3dCapW = capW;
        fbo3dCapH = capH;
        return true;
    }

    void FreeLayerGpu(CachedGpuLayer& l) noexcept {
        if (gl.DeleteFramebuffers && l.fbo != 0u) {
            gl.DeleteFramebuffers(1, &l.fbo);
            l.fbo = 0u;
        }
        if (gl.DeleteTextures && l.tex != 0u) {
            gl.DeleteTextures(1, &l.tex);
            l.tex = 0u;
        }
        l.capW = l.capH = l.activeW = l.activeH = 0u;
        l.valid = false;
    }

    void ReleaseLayerCache() noexcept {
        for (auto [k, l] : layerCache) {
            keel::unused(k);
            FreeLayerGpu(l);
        }
        layerCache.clear();
    }

    void EvictLayersIfNeeded(keel::u64 incomingBytes) noexcept {
        auto totalBytes = [&]() noexcept -> keel::u64 {
            keel::u64 sum = 0u;
            for (auto [k, l] : layerCache) {
                keel::unused(k);
                sum += keel::u64(l.capW) * keel::u64(l.capH) * 4u;
            }
            return sum;
        };
        while ((layerCache.size() >= kMaxCachedLayers || (totalBytes() + incomingBytes) > kMaxCachedLayerBytes) &&
               !layerCache.empty()) {
            keel::u64 oldestKey = 0u;
            keel::u64 oldestFrame = keel::Limits<keel::u64>::kMax;
            bool found = false;
            for (auto [k, l] : layerCache) {
                if (!found || l.lastUsedFrame < oldestFrame) {
                    oldestKey = k;
                    oldestFrame = l.lastUsedFrame;
                    found = true;
                }
            }
            if (!found) break;
            if (auto* victim = layerCache.get(oldestKey)) {
                FreeLayerGpu(*victim);
            }
            layerCache.remove(oldestKey);
        }
    }

    void Shutdown() noexcept {
        if (!initialized && rectProg == 0u && quadProg == 0u && triProg == 0u) {
            return;
        }
        ReleaseLayerCache();
        Release3dAll();
        ReleaseGpuPassCaches();
        ReleaseImageCache();
        ReleaseGlassAll();
        ReleaseGradResources();
        if (gl.DeleteVertexArrays && emptyVao != 0u) {
            gl.DeleteVertexArrays(1, &emptyVao);
            emptyVao = 0u;
        }
        if (timerQueriesSupported && gl.DeleteQueries) {
            gl.DeleteQueries(keel::as<GLsizei>(kTimerQueryCount), timerQueries);
        }
        for (keel::usize i = 0u; i < kTimerQueryCount; ++i) {
            timerQueries[i] = 0u;
            timerQueryPending[i] = false;
        }
        timerQueriesSupported = false;
        timerQueryInFlight = false;
        timerQueryWriteIdx = 0u;
        timerQueryReadIdx = 0u;
        lastGpuFrameTimeMs = 0.0f;
        hasLastGpuFrameTime = false;
        if (transientPixelsTex != 0u && gl.DeleteTextures) gl.DeleteTextures(1, &transientPixelsTex);
        if (atlasLcdTex != 0u && gl.DeleteTextures) gl.DeleteTextures(1, &atlasLcdTex);
        if (atlasTex != 0u && gl.DeleteTextures) gl.DeleteTextures(1, &atlasTex);
        if (whiteTex != 0u && gl.DeleteTextures) gl.DeleteTextures(1, &whiteTex);
        if (passQuadVbo != 0u && gl.DeleteBuffers) gl.DeleteBuffers(1, &passQuadVbo);
        if (passQuadVao != 0u && gl.DeleteVertexArrays) gl.DeleteVertexArrays(1, &passQuadVao);
        if (quadInstanceVbo != 0u && gl.DeleteBuffers) gl.DeleteBuffers(1, &quadInstanceVbo);
        if (quadVao != 0u && gl.DeleteVertexArrays) gl.DeleteVertexArrays(1, &quadVao);
        if (triVbo != 0u && gl.DeleteBuffers) gl.DeleteBuffers(1, &triVbo);
        if (triVao != 0u && gl.DeleteVertexArrays) gl.DeleteVertexArrays(1, &triVao);
        if (rectProg != 0u && gl.DeleteProgram) gl.DeleteProgram(rectProg);
        if (quadProg != 0u && gl.DeleteProgram) gl.DeleteProgram(quadProg);
        if (triProg != 0u && gl.DeleteProgram) gl.DeleteProgram(triProg);
        transientPixelsTex = atlasLcdTex = atlasTex = whiteTex = 0u;
        passQuadVbo = passQuadVao = quadInstanceVbo = quadVao = triVbo = triVao = 0u;
        rectProg = quadProg = triProg = 0u;
        initialized = false;
    }

    CachedImage* ResolveImage(keel::StringRef source, bool requireTexture) {
        if (source.empty()) return nullptr;
        if (CachedImage* existing = imageCache.get(source)) {
            if (!existing->valid || !requireTexture || existing->texId != 0u) {
                return existing;
            }
        }

        if (!requireTexture) {
            const Vec2 sz = cpuImageCache.ProbeSize(source);
            if (sz.x > 0.0f && sz.y > 0.0f) {
                CachedImage probed{};
                probed.width = keel::as<keel::u32>(sz.x);
                probed.height = keel::as<keel::u32>(sz.y);
                probed.valid = true;
                probed.probedOnly = true;
                imageCache.put(keel::String::from(source), probed);
                return imageCache.get(source);
            }
            CachedImage invalid{};
            invalid.valid = false;
            imageCache.put(keel::String::from(source), invalid);
            return imageCache.get(source);
        }

        const CachedImageEntry* decoded = cpuImageCache.ResolvePixels(source);
        if (!decoded || !decoded->valid || decoded->width == 0u || decoded->height == 0u ||
            decoded->pixels.size() < keel::as<keel::usize>(decoded->width) * decoded->height) {
            CachedImage invalid{};
            invalid.valid = false;
            imageCache.put(keel::String::from(source), invalid);
            return imageCache.get(source);
        }

        const keel::u32 w = decoded->width;
        const keel::u32 h = decoded->height;

        CachedImage entry{};
        entry.width = w;
        entry.height = h;
        entry.valid = true;
        entry.probedOnly = false;

        if (initialized) {
            GLuint tex = 0u;
            gl.GenTextures(1, &tex);
            gl.ActiveTexture(kGlTexture0);
            gl.BindTexture(kGlTexture2D, tex);
            gl.TexParameteri(kGlTexture2D, kGlTextureMinFilter, keel::as<GLint>(kGlLinearMipmapLinear));
            gl.TexParameteri(kGlTexture2D, kGlTextureMagFilter, keel::as<GLint>(kGlLinear));
            gl.TexParameteri(kGlTexture2D, kGlTextureWrapS, keel::as<GLint>(kGlClampToEdge));
            gl.TexParameteri(kGlTexture2D, kGlTextureWrapT, keel::as<GLint>(kGlClampToEdge));
            gl.PixelStorei(kGlUnpackAlignment, 4);
            mipmap_detail::GeneratePremultipliedMipChain(
                decoded->pixels.as_ref(),
                w,
                h,
                [&](keel::u32 level, keel::u32 lw, keel::u32 lh, keel::ArrayRef<keel::u32> levelPixels) {
                    gl.TexImage2D(
                        kGlTexture2D,
                        keel::as<GLint>(level),
                        keel::as<GLint>(kGlRgba8),
                        keel::as<GLsizei>(lw),
                        keel::as<GLsizei>(lh),
                        0,
                        kGlRgba,
                        kGlUnsignedByte,
                        levelPixels.data()
                    );
                }
            );
            gl.BindTexture(kGlTexture2D, 0);
            entry.texId = tex;
        }

        imageCache.put(keel::String::from(source), entry);
        return imageCache.get(source);
    }

    CompiledPassProgram* ResolvePassProgram(keel::StringRef shaderId, keel::StringRef glslEs2) {
        if (CompiledPassProgram* existing = gpuPrograms.get(shaderId)) {
            return existing;
        }
        CompiledPassProgram compiled{};
        compiled.program = CompileGpuPassProgram(gl, isDesktopGl, glslEs2);
        if (compiled.program == 0u) {
            compiled.failed = true;
        } else {
            compiled.locViewport = gl.GetUniformLocation(compiled.program, "u_Viewport");
            compiled.locPlotRect = gl.GetUniformLocation(compiled.program, "u_PlotRect");
            compiled.locGridDims = gl.GetUniformLocation(compiled.program, "u_GridDims");
            compiled.locBgColor = gl.GetUniformLocation(compiled.program, "u_BgColor");
            compiled.locParams = gl.GetUniformLocation(compiled.program, "u_Params[0]");
            if (compiled.locParams < 0) {
                compiled.locParams = gl.GetUniformLocation(compiled.program, "u_Params");
            }
            compiled.locDataTex = gl.GetUniformLocation(compiled.program, "u_DataTex");
            compiled.locLutTex = gl.GetUniformLocation(compiled.program, "u_LutTex");
        }
        gpuPrograms.put(keel::String::from(shaderId), compiled);
        return gpuPrograms.get(shaderId);
    }

    void PollTimerQueries() noexcept {
        if (!initialized || !timerQueriesSupported) return;
        while (timerQueryPending[timerQueryReadIdx]) {
            GLint available = 0;
            gl.GetQueryObjectiv(timerQueries[timerQueryReadIdx], kGlQueryResultAvailable, &available);
            if (available == 0) break;
            GLuint64 elapsedNs = 0u;
            gl.GetQueryObjectui64v(timerQueries[timerQueryReadIdx], kGlQueryResult, &elapsedNs);
            lastGpuFrameTimeMs = keel::as<keel::f32>(keel::as<keel::f64>(elapsedNs) * 1e-6);
            hasLastGpuFrameTime = true;
            timerQueryPending[timerQueryReadIdx] = false;
            timerQueryReadIdx = (timerQueryReadIdx + 1u) % kTimerQueryCount;
        }
    }

    void BeginTimerQuery() noexcept {
        PollTimerQueries();
        if (!initialized || !timerQueriesSupported || timerQueryInFlight || timerQueryPending[timerQueryWriteIdx]) {
            return;
        }
        gl.BeginQuery(kGlTimeElapsed, timerQueries[timerQueryWriteIdx]);
        timerQueryInFlight = true;
    }

    void EndTimerQuery() noexcept {
        if (!initialized || !timerQueriesSupported || !timerQueryInFlight) {
            return;
        }
        gl.EndQuery(kGlTimeElapsed);
        timerQueryInFlight = false;
        timerQueryPending[timerQueryWriteIdx] = true;
        timerQueryWriteIdx = (timerQueryWriteIdx + 1u) % kTimerQueryCount;
        PollTimerQueries();
    }

    [[nodiscard]] ScissorState ComputeCurrentScissor() const noexcept {
        ScissorState st{};
        if (clipStack.empty()) {
            return st;
        }
        const Rect& cr = clipStack.back();
        const GLint x0 = keel::max(0, keel::floor_i32(cr.x));
        const GLint y0Top = keel::max(0, keel::floor_i32(cr.y));
        const GLint x1 = keel::min(keel::as<GLint>(fbWidth), keel::ceil_i32(cr.Right()));
        const GLint y1Top = keel::min(keel::as<GLint>(fbHeight), keel::ceil_i32(cr.Bottom()));
        const GLsizei w = keel::max(0, x1 - x0);
        const GLsizei h = keel::max(0, y1Top - y0Top);
        const GLint glY = keel::as<GLint>(fbHeight) - y1Top;
        st.enabled = true;
        st.x = x0;
        st.y = keel::max(0, glY);
        st.w = w;
        st.h = h;
        return st;
    }

    void RefreshClipState() {
        curScissor = ComputeCurrentScissor();
        if (roundedClipStack.empty()) {
            curRoundedClipIdx = 0u;
            return;
        }
        RoundedClipSnapshot snap{};
        const keel::usize total = roundedClipStack.size();
        const keel::usize start = (total > 4u) ? (total - 4u) : 0u;
        snap.count = keel::as<keel::u8>(total - start);
        for (keel::u8 i = 0u; i < snap.count; ++i) {
            const RoundedClipEntry& e = roundedClipStack[start + keel::as<keel::usize>(i)];
            const keel::f32 hw = e.rect.w * 0.5f;
            const keel::f32 hh = e.rect.h * 0.5f;
            snap.rects[i * 4u + 0u] = e.rect.x + hw;
            snap.rects[i * 4u + 1u] = e.rect.y + hh;
            snap.rects[i * 4u + 2u] = hw;
            snap.rects[i * 4u + 3u] = hh;
            snap.radii[i] = e.radius;
        }
        if (roundedClipTable.empty()) {
            roundedClipTable.push_back(RoundedClipSnapshot{});
        }
        if (roundedClipTable.back() == snap) {
            curRoundedClipIdx = keel::as<keel::u16>(roundedClipTable.size() - 1u);
            return;
        }
        if (roundedClipTable.size() < 65535u) {
            curRoundedClipIdx = keel::as<keel::u16>(roundedClipTable.size());
            roundedClipTable.push_back(snap);
        } else {
            curRoundedClipIdx = keel::as<keel::u16>(roundedClipTable.size() - 1u);
        }
    }

    void UploadRoundedClipSnapshot(const RoundedClipSnapshot& snap, GLint locCount, GLint locRects, GLint locRadii) {
        if (locCount >= 0) {
            gl.Uniform1i(locCount, keel::as<GLint>(snap.count));
        }
        if (snap.count > 0u) {
            if (locRects >= 0 && gl.Uniform4fv) {
                gl.Uniform4fv(locRects, keel::as<GLsizei>(snap.count), snap.rects);
            }
            if (locRadii >= 0 && gl.Uniform4f) {
                gl.Uniform4f(locRadii, snap.radii[0], snap.radii[1], snap.radii[2], snap.radii[3]);
            }
        }
    }

    void UploadOrphanedVbo(
        GLuint vbo,
        keel::usize& capacity,
        keel::usize minCapacity,
        const void* data,
        keel::usize byteSize
    ) noexcept {
        gl.BindBuffer(kGlArrayBuffer, vbo);
        if (byteSize > capacity) {
            capacity = keel::max(byteSize, keel::max(minCapacity, capacity * 2u));
        }
        gl.BufferData(kGlArrayBuffer, keel::as<GLsizeiptr>(capacity), nullptr, kGlStreamDraw);
        gl.BufferSubData(kGlArrayBuffer, 0, keel::as<GLsizeiptr>(byteSize), data);
    }

    void FlushAll() {
        if (!initialized || drawBatches.empty()) {
            frameQuads.clear();
            frameTris.clear();
            frameGlass.clear();
            frameGrads.clear();
            drawBatches.clear();
            return;
        }

        if (!frameGlass.empty() && !renderingToSceneFbo) {
            keel::discard(EnsureSceneFboActive(/*blitExistingFromDefault=*/true));
        }

        if (!frameQuads.empty()) {
            UploadOrphanedVbo(
                quadInstanceVbo,
                quadVboCapacity,
                65536u,
                frameQuads.data(),
                frameQuads.size() * sizeof(QuadInstance)
            );
        }
        if (!frameTris.empty()) {
            UploadOrphanedVbo(
                triVbo,
                triVboCapacity,
                16384u,
                frameTris.data(),
                frameTris.size() * sizeof(TriVertex)
            );
        }
        gradReadyThisFlush = !frameGrads.empty() && UploadGradDataTexture();

        struct ReplayState {
            Impl& impl;
            keel::f32 vpW{0.0f};
            keel::f32 vpH{0.0f};
            GLuint prog{0u};
            GLuint vao{0u};
            GLuint tex{0u};
            bool blendEnabled{true};
            bool lcd{false};
            keel::u32 lcdRgb{0u};
            bool scissorKnown{false};
            ScissorState scissor{};
            keel::u16 rectClipIdx{0xFFFFu};
            keel::u16 quadClipIdx{0xFFFFu};
            keel::u16 triClipIdx{0xFFFFu};
            keel::u16 glassClipIdx{0xFFFFu};
            keel::usize quadBaseBytes{keel::Limits<keel::usize>::kMax};

            void BindQuadAttribs(keel::u32 firstQuad) noexcept {
                if (vao != impl.quadVao) {
                    impl.gl.BindVertexArray(impl.quadVao);
                    impl.gl.BindBuffer(kGlArrayBuffer, impl.quadInstanceVbo);
                    vao = impl.quadVao;
                }
                const keel::usize baseBytes = keel::as<keel::usize>(firstQuad) * sizeof(QuadInstance);
                if (baseBytes != quadBaseBytes) {
                    const GLsizei stride = keel::as<GLsizei>(sizeof(QuadInstance));
                    for (GLuint loc = 0u; loc < 5u; ++loc) {
                        const keel::usize off = baseBytes + keel::as<keel::usize>(loc) * 4u * sizeof(keel::f32);
                        impl.gl.VertexAttribPointer(loc, 4, kGlFloat, kGlFalse, stride, reinterpret_cast<const void*>(off));
                    }
                    quadBaseBytes = baseBytes;
                }
            }

            void SetScissor(const ScissorState& want) noexcept {
                if (scissorKnown && want == scissor) return;
                if (want.enabled) {
                    impl.gl.Enable(kGlScissorTest);
                    impl.gl.Scissor(want.x, want.y, want.w, want.h);
                } else {
                    impl.gl.Disable(kGlScissorTest);
                }
                scissor = want;
                scissorKnown = true;
            }

            void SetBlend(bool wantLcd, keel::u32 wantRgb, bool wantEnable = true) noexcept {
                if (!wantEnable) {
                    if (blendEnabled) {
                        impl.gl.Disable(kGlBlend);
                        blendEnabled = false;
                    }
                    return;
                }
                const bool enabledNow = !blendEnabled;
                if (enabledNow) {
                    impl.gl.Enable(kGlBlend);
                    blendEnabled = true;
                }
                if (!enabledNow && wantLcd == lcd && (!wantLcd || impl.dualSourceLcd || wantRgb == lcdRgb)) {
                    return;
                }
                if (wantLcd) {
                    if (impl.dualSourceLcd) {
                        impl.gl.BlendFuncSeparate(kGlOne, kGlOneMinusSrc1Color, kGlOne, kGlOneMinusSrc1Alpha);
                    } else {
                        const keel::f32 cr = keel::as<keel::f32>(wantRgb & 0xFFu) / 255.0f;
                        const keel::f32 cg = keel::as<keel::f32>((wantRgb >> 8) & 0xFFu) / 255.0f;
                        const keel::f32 cb = keel::as<keel::f32>((wantRgb >> 16) & 0xFFu) / 255.0f;
                        impl.gl.BlendColor(cr, cg, cb, 1.0f);
                        impl.gl.BlendFuncSeparate(kGlConstantColor, kGlOneMinusSrcColor, kGlOne, kGlOneMinusSrcAlpha);
                    }
                } else {
                    impl.gl.BlendFuncSeparate(kGlSrcAlpha, kGlOneMinusSrcAlpha, kGlOne, kGlOneMinusSrcAlpha);
                }
                lcd = wantLcd;
                lcdRgb = wantRgb;
            }

            void ReplayRects(const DrawBatch& b) noexcept {
                SetBlend(false, 0u, !b.allOpaqueSharp);
                if (prog != impl.rectProg) {
                    impl.gl.UseProgram(impl.rectProg);
                    impl.gl.Uniform2f(impl.rectUniformViewport, vpW, vpH);
                    prog = impl.rectProg;
                }
                if (b.roundedClipIdx != rectClipIdx) {
                    const keel::usize idx = (b.roundedClipIdx < impl.roundedClipTable.size()) ? b.roundedClipIdx : 0u;
                    impl.UploadRoundedClipSnapshot(
                        impl.roundedClipTable[idx],
                        impl.rectUniformClipCount,
                        impl.rectUniformClipRects,
                        impl.rectUniformClipRadii
                    );
                    rectClipIdx = b.roundedClipIdx;
                }
                BindQuadAttribs(b.first);
                impl.gl.DrawArraysInstanced(kGlTriangles, 0, 6, keel::as<GLsizei>(b.count));
            }

            void ReplayQuads(const DrawBatch& b) noexcept {
                if (prog != impl.quadProg) {
                    impl.gl.UseProgram(impl.quadProg);
                    impl.gl.Uniform2f(impl.quadUniformViewport, vpW, vpH);
                    impl.gl.Uniform1i(impl.quadUniformTex, 0);
                    prog = impl.quadProg;
                }
                if (b.roundedClipIdx != quadClipIdx) {
                    const keel::usize idx = (b.roundedClipIdx < impl.roundedClipTable.size()) ? b.roundedClipIdx : 0u;
                    impl.UploadRoundedClipSnapshot(
                        impl.roundedClipTable[idx],
                        impl.quadUniformClipCount,
                        impl.quadUniformClipRects,
                        impl.quadUniformClipRadii
                    );
                    quadClipIdx = b.roundedClipIdx;
                }
                const GLuint wantTex = b.tex ? b.tex : impl.whiteTex;
                if (tex != wantTex) {
                    impl.gl.ActiveTexture(kGlTexture0);
                    impl.gl.BindTexture(kGlTexture2D, wantTex);
                    tex = wantTex;
                }
                SetBlend(b.isLcd, b.lcdRgbKey);
                BindQuadAttribs(b.first);
                impl.gl.DrawArraysInstanced(kGlTriangles, 0, 6, keel::as<GLsizei>(b.count));
            }

            void ReplayTris(const DrawBatch& b) noexcept {
                SetBlend(false, 0u);
                if (prog != impl.triProg) {
                    impl.gl.UseProgram(impl.triProg);
                    impl.gl.Uniform2f(impl.triUniformViewport, vpW, vpH);
                    prog = impl.triProg;
                }
                if (b.roundedClipIdx != triClipIdx) {
                    const keel::usize idx = (b.roundedClipIdx < impl.roundedClipTable.size()) ? b.roundedClipIdx : 0u;
                    impl.UploadRoundedClipSnapshot(
                        impl.roundedClipTable[idx],
                        impl.triUniformClipCount,
                        impl.triUniformClipRects,
                        impl.triUniformClipRadii
                    );
                    triClipIdx = b.roundedClipIdx;
                }
                if (vao != impl.triVao) {
                    impl.gl.BindVertexArray(impl.triVao);
                    vao = impl.triVao;
                }
                impl.gl.DrawArrays(kGlTriangles, keel::as<GLint>(b.first), keel::as<GLsizei>(b.count));
            }

            void ReplayGlass(const DrawBatch& b) noexcept {
                if (!impl.renderingToSceneFbo || impl.glassProg == 0u || b.first >= impl.frameGlass.size()) {
                    return;
                }
                const GlassDrawCmd& cmd = impl.frameGlass[b.first];
                const keel::f32 blurRadiusPx = keel::max(2.0f, cmd.params.blurRadius * cmd.effScale);
                const keel::f32 pad = blurRadiusPx * 1.25f + 8.0f;
                const Rect needPx(
                    keel::max(0.0f, cmd.rectPx.x - pad),
                    keel::max(0.0f, cmd.rectPx.y - pad),
                    keel::min(vpW, cmd.rectPx.Right() + pad) - keel::max(0.0f, cmd.rectPx.x - pad),
                    keel::min(vpH, cmd.rectPx.Bottom() + pad) - keel::max(0.0f, cmd.rectPx.y - pad)
                );

                if (impl.EnsureGlassBlurReady(needPx, blurRadiusPx)) {
                    prog = 0u;
                    vao = 0u;
                    tex = 0u;
                    blendEnabled = true;
                    lcd = false;
                    scissorKnown = false;
                    rectClipIdx = 0xFFFFu;
                    quadClipIdx = 0xFFFFu;
                    triClipIdx = 0xFFFFu;
                    glassClipIdx = 0xFFFFu;
                    gradClipIdx = 0xFFFFu;
                    quadBaseBytes = keel::Limits<keel::usize>::kMax;
                }

                SetScissor(b.scissor);
                SetBlend(false, 0u);
                if (prog != impl.glassProg) {
                    impl.gl.UseProgram(impl.glassProg);
                    impl.gl.Uniform2f(impl.glassLocViewport, vpW, vpH);
                    if (impl.glassLocTexCap >= 0) {
                        impl.gl.Uniform2f(
                            impl.glassLocTexCap,
                            keel::as<keel::f32>(impl.glassCapW),
                            keel::as<keel::f32>(impl.glassCapH)
                        );
                    }
                    impl.gl.Uniform1i(impl.glassLocSceneTex, 0);
                    impl.gl.Uniform1i(impl.glassLocBlurTex, 1);
                    prog = impl.glassProg;
                }
                if (b.roundedClipIdx != glassClipIdx) {
                    const keel::usize idx = (b.roundedClipIdx < impl.roundedClipTable.size()) ? b.roundedClipIdx : 0u;
                    impl.UploadRoundedClipSnapshot(
                        impl.roundedClipTable[idx],
                        impl.glassLocClipCount,
                        impl.glassLocClipRects,
                        impl.glassLocClipRadii
                    );
                    glassClipIdx = b.roundedClipIdx;
                }
                impl.gl.ActiveTexture(kGlTexture0);
                impl.gl.BindTexture(kGlTexture2D, impl.sceneSnapTex);
                impl.gl.ActiveTexture(kGlTexture1);
                impl.gl.BindTexture(kGlTexture2D, impl.blurTex[0]);
                impl.gl.ActiveTexture(kGlTexture0);
                tex = impl.sceneSnapTex;

                const GlassParams& gp = cmd.params;
                impl.gl.Uniform4f(impl.glassLocRect, cmd.rectPx.x, cmd.rectPx.y, cmd.rectPx.w, cmd.rectPx.h);
                impl.gl.Uniform4f(impl.glassLocTint, gp.tint.r / 255.0f, gp.tint.g / 255.0f, gp.tint.b / 255.0f, gp.tint.a / 255.0f);
                if (impl.glassLocTintEnd >= 0) {
                    impl.gl.Uniform4f(impl.glassLocTintEnd, gp.tintEnd.r / 255.0f, gp.tintEnd.g / 255.0f, gp.tintEnd.b / 255.0f, gp.tintEnd.a / 255.0f);
                }
                if (impl.glassLocTintAxis >= 0) {
                    Vec2 p0{};
                    Vec2 p1{};
                    Gradient::EndpointsFromAngle(gp.tintAngleDeg, p0, p1);
                    impl.gl.Uniform4f(impl.glassLocTintAxis, p0.x, p0.y, p1.x - p0.x, p1.y - p0.y);
                }
                if (impl.glassLocTintRadial >= 0) {
                    impl.gl.Uniform1f(impl.glassLocTintRadial, gp.tintRadial ? 1.0f : 0.0f);
                }
                impl.gl.Uniform4f(impl.glassLocBorderColor, gp.borderColor.r / 255.0f, gp.borderColor.g / 255.0f, gp.borderColor.b / 255.0f, gp.borderColor.a / 255.0f);
                if (impl.glassLocBorderColorEnd >= 0) {
                    impl.gl.Uniform4f(impl.glassLocBorderColorEnd, gp.borderColorEnd.r / 255.0f, gp.borderColorEnd.g / 255.0f, gp.borderColorEnd.b / 255.0f, gp.borderColorEnd.a / 255.0f);
                }
                impl.gl.Uniform4f(impl.glassLocRimColor, gp.rimColor.r / 255.0f, gp.rimColor.g / 255.0f, gp.rimColor.b / 255.0f, gp.rimColor.a / 255.0f);
                const keel::f32 bwPx = (gp.borderWidth > 0.0f && (gp.borderColor.a > 0u || gp.borderColorEnd.a > 0u))
                    ? keel::max(1.0f, gp.borderWidth * cmd.effScale)
                    : 0.0f;
                impl.gl.Uniform4f(impl.glassLocA, cmd.radiusPx, bwPx, gp.refraction, gp.dispersion);
                impl.gl.Uniform4f(impl.glassLocB, gp.rimLight, gp.saturation, gp.frost, cmd.effScale);

                if (vao != impl.emptyVao) {
                    impl.gl.BindVertexArray(impl.emptyVao);
                    vao = impl.emptyVao;
                }
                impl.gl.DrawArrays(kGlTriangles, 0, 6);
                impl.gl.ActiveTexture(kGlTexture1);
                impl.gl.BindTexture(kGlTexture2D, 0u);
                impl.gl.ActiveTexture(kGlTexture0);
            }

            keel::u16 gradClipIdx{0xFFFFu};

            void ReplayGradient(const DrawBatch& b) noexcept {
                if (!impl.gradReadyThisFlush || b.first >= impl.frameGrads.size() || b.count == 0u) {
                    return;
                }
                SetBlend(false, 0u);
                if (prog != impl.gradProg) {
                    impl.gl.UseProgram(impl.gradProg);
                    impl.gl.Uniform2f(impl.gradLocViewport, vpW, vpH);
                    if (impl.gradLocData >= 0) {
                        impl.gl.Uniform1i(impl.gradLocData, 0);
                    }
                    prog = impl.gradProg;
                }
                if (tex != impl.activeGradDataTex) {
                    impl.gl.ActiveTexture(kGlTexture0);
                    impl.gl.BindTexture(kGlTexture2D, impl.activeGradDataTex);
                    tex = impl.activeGradDataTex;
                }
                if (b.roundedClipIdx != gradClipIdx) {
                    const keel::usize idx = (b.roundedClipIdx < impl.roundedClipTable.size()) ? b.roundedClipIdx : 0u;
                    impl.UploadRoundedClipSnapshot(
                        impl.roundedClipTable[idx],
                        impl.gradLocClipCount,
                        impl.gradLocClipRects,
                        impl.gradLocClipRadii
                    );
                    gradClipIdx = b.roundedClipIdx;
                }
                if (impl.gradLocFirst >= 0) {
                    impl.gl.Uniform1i(impl.gradLocFirst, keel::as<GLint>(b.first));
                }
                if (vao != impl.emptyVao) {
                    impl.gl.BindVertexArray(impl.emptyVao);
                    vao = impl.emptyVao;
                }
                impl.gl.DrawArraysInstanced(kGlTriangles, 0, 6, keel::as<GLsizei>(b.count));
            }
        } state{*this, keel::as<keel::f32>(fbWidth), keel::as<keel::f32>(fbHeight)};

        for (const DrawBatch& b : drawBatches) {
            if (b.count == 0u) continue;
            if (b.kind == BatchKind::Glass) {
                state.ReplayGlass(b);
                MarkBackdropDirty(b.boundsPx);
                continue;
            }
            state.SetScissor(b.scissor);
            if (b.kind == BatchKind::Rects) {
                state.ReplayRects(b);
            } else if (b.kind == BatchKind::Quads) {
                state.ReplayQuads(b);
            } else if (b.kind == BatchKind::Gradients) {
                state.ReplayGradient(b);
            } else {
                state.ReplayTris(b);
            }
            MarkBackdropDirty(b.boundsPx);
        }
        state.SetBlend(false, 0u);

        frameQuads.clear();
        frameTris.clear();
        frameGlass.clear();
        frameGrads.clear();
        drawBatches.clear();
        roundedClipTable.clear();
        roundedClipTable.push_back(RoundedClipSnapshot{});
        RefreshClipState();
    }

    void FlushQuads() {
        FlushAll();
    }

    void FlushTris() {
        FlushAll();
    }

    void ApplyClip() {
        if (!initialized) return;
        const ScissorState st = ComputeCurrentScissor();
        if (!st.enabled) {
            gl.Disable(kGlScissorTest);
            return;
        }
        gl.Enable(kGlScissorTest);
        gl.Scissor(st.x, st.y, st.w, st.h);
    }

    [[nodiscard]] bool IsClippedOut(Rect pxRect, keel::f32 pad = 0.0f) const noexcept {
        if (clipStack.empty()) return false;
        const Rect& c = clipStack.back();
        return (pxRect.Right() + pad <= c.x) || (pxRect.x - pad >= c.Right()) ||
               (pxRect.Bottom() + pad <= c.y) || (pxRect.y - pad >= c.Bottom());
    }

    [[nodiscard]] keel::u16 EffectiveRoundedClipIdx(Rect pxBounds) const noexcept {
        if (curRoundedClipIdx == 0u || roundedClipStack.empty()) {
            return 0u;
        }
        const keel::usize total = roundedClipStack.size();
        const keel::usize start = (total > 4u) ? (total - 4u) : 0u;
        for (keel::usize i = start; i < total; ++i) {
            const RoundedClipEntry& e = roundedClipStack[i];
            const bool insideEdges =
                (pxBounds.x >= e.rect.x + 2.0f) && (pxBounds.Right() <= e.rect.Right() - 2.0f) &&
                (pxBounds.y >= e.rect.y + 2.0f) && (pxBounds.Bottom() <= e.rect.Bottom() - 2.0f);
            if (!insideEdges) {
                return curRoundedClipIdx;
            }
            const keel::f32 m = e.radius + 2.0f;
            const bool avoidsCorners =
                ((pxBounds.x >= e.rect.x + m) && (pxBounds.Right() <= e.rect.Right() - m)) ||
                ((pxBounds.y >= e.rect.y + m) && (pxBounds.Bottom() <= e.rect.Bottom() - m));
            if (!avoidsCorners) {
                return curRoundedClipIdx;
            }
        }
        return 0u;
    }

    void PushRect(const QuadInstance& q) {
        if (!initialized) return;
        const keel::f32 pad = (q.radius > 0.0f || q.strokeW > 0.0f) ? 2.0f : 0.0f;
        const Rect qBounds(q.rx - pad, q.ry - pad, q.rw + pad * 2.0f, q.rh + pad * 2.0f);
        const keel::u16 clipIdx = EffectiveRoundedClipIdx(qBounds);
        const bool isOpaqueSharp =
            (clipIdx == 0u) && (q.radius <= 0.0f) && (q.strokeW <= 0.0f) && (q.fa >= 0.9999f);
        const keel::u32 qIdx = keel::as<keel::u32>(frameQuads.size());
        frameQuads.push_back(q);

        if (!drawBatches.empty()) {
            DrawBatch& last = drawBatches.back();
            if (last.kind == BatchKind::Rects &&
                last.scissor == curScissor && last.roundedClipIdx == clipIdx) {
                ++last.count;
                last.allOpaqueSharp = last.allOpaqueSharp && isOpaqueSharp;
                last.boundsPx = UnionRect(last.boundsPx, qBounds);
                return;
            }
        }

        drawBatches.push_back(DrawBatch{
            .kind = BatchKind::Rects,
            .first = qIdx,
            .count = 1u,
            .tex = 0u,
            .isLcd = false,
            .allOpaqueSharp = isOpaqueSharp,
            .lcdRgbKey = 0u,
            .scissor = curScissor,
            .roundedClipIdx = clipIdx,
            .boundsPx = qBounds
        });
    }

    void PushQuad(
        const QuadInstance& q,
        GLuint tex,
        bool isLcd = false,
        keel::u32 lcdRgbKey = 0u,
        bool rotatedGlyph = false
    ) {
        if (!initialized) return;
        const keel::f32 pad = (q.mode < 1.5f || q.mode > 5.5f) ? 2.0f : 0.0f;
        const Rect qBounds = rotatedGlyph
            ? Rect(0.0f, 0.0f, keel::as<keel::f32>(fbWidth), keel::as<keel::f32>(fbHeight))
            : Rect(q.rx - pad, q.ry - pad, q.rw + pad * 2.0f, q.rh + pad * 2.0f);
        keel::u16 clipIdx = curRoundedClipIdx;
        if (clipIdx != 0u && !rotatedGlyph) {
            clipIdx = EffectiveRoundedClipIdx(qBounds);
        }
        const keel::u32 qIdx = keel::as<keel::u32>(frameQuads.size());
        frameQuads.push_back(q);

        if (!drawBatches.empty()) {
            DrawBatch& last = drawBatches.back();
            const bool texCompat = (tex == 0u || last.tex == 0u || last.tex == tex);
            const bool blendCompat = (last.isLcd == isLcd) && (!isLcd || dualSourceLcd || last.lcdRgbKey == lcdRgbKey);
            if (last.kind == BatchKind::Quads && texCompat && blendCompat &&
                last.scissor == curScissor && last.roundedClipIdx == clipIdx) {
                if (last.tex == 0u && tex != 0u) {
                    last.tex = tex;
                }
                ++last.count;
                last.boundsPx = UnionRect(last.boundsPx, qBounds);
                return;
            }
        }

        drawBatches.push_back(DrawBatch{
            .kind = BatchKind::Quads,
            .first = qIdx,
            .count = 1u,
            .tex = tex,
            .isLcd = isLcd,
            .lcdRgbKey = lcdRgbKey,
            .scissor = curScissor,
            .roundedClipIdx = clipIdx,
            .boundsPx = qBounds
        });
    }

    void PushAaTrianglePx(Vec2 a, Vec2 b, Vec2 c, Color fill) {
        if (!initialized || fill.a == 0u) return;
        const keel::f32 minX = keel::min(a.x, keel::min(b.x, c.x));
        const keel::f32 minY = keel::min(a.y, keel::min(b.y, c.y));
        const keel::f32 maxX = keel::max(a.x, keel::max(b.x, c.x));
        const keel::f32 maxY = keel::max(a.y, keel::max(b.y, c.y));
        if ((maxX - minX) < 1e-3f && (maxY - minY) < 1e-3f) return;
        PushQuad(QuadInstance{
            minX, minY, keel::max(1.0f, maxX - minX), keel::max(1.0f, maxY - minY),
            a.x, a.y, b.x, b.y,
            fill.r / 255.0f, fill.g / 255.0f, fill.b / 255.0f, fill.a / 255.0f,
            c.x, c.y, 0.0f, 0.0f,
            0.0f, 0.0f, kModeTriangle, 0.0f
        }, 0u);
    }

    void PushTri(Vec2 a, Vec2 b, Vec2 c, Color col) {
        if (!initialized || col.a == 0u) return;
        const keel::f32 minX = keel::min(a.x, keel::min(b.x, c.x));
        const keel::f32 minY = keel::min(a.y, keel::min(b.y, c.y));
        const keel::f32 maxX = keel::max(a.x, keel::max(b.x, c.x));
        const keel::f32 maxY = keel::max(a.y, keel::max(b.y, c.y));
        const Rect triBounds(minX, minY, keel::max(1.0f, maxX - minX), keel::max(1.0f, maxY - minY));

        const keel::u32 firstIdx = keel::as<keel::u32>(frameTris.size());
        const keel::f32 r = col.r / 255.0f;
        const keel::f32 g = col.g / 255.0f;
        const keel::f32 bl = col.b / 255.0f;
        const keel::f32 al = col.a / 255.0f;
        frameTris.push_back(TriVertex{a.x, a.y, r, g, bl, al});
        frameTris.push_back(TriVertex{b.x, b.y, r, g, bl, al});
        frameTris.push_back(TriVertex{c.x, c.y, r, g, bl, al});

        if (!drawBatches.empty()) {
            DrawBatch& last = drawBatches.back();
            if (last.kind == BatchKind::Tris &&
                last.scissor == curScissor && last.roundedClipIdx == curRoundedClipIdx) {
                last.count += 3u;
                last.boundsPx = UnionRect(last.boundsPx, triBounds);
                return;
            }
        }

        drawBatches.push_back(DrawBatch{
            .kind = BatchKind::Tris,
            .first = firstIdx,
            .count = 3u,
            .tex = 0u,
            .isLcd = false,
            .lcdRgbKey = 0u,
            .scissor = curScissor,
            .roundedClipIdx = curRoundedClipIdx,
            .boundsPx = triBounds
        });
    }

    void PushTriVertices(keel::ArrayRef<ColoredVertex2D> verts) {
        const keel::usize n = (verts.size() / 3u) * 3u;
        if (!initialized || n == 0u) return;

        keel::f32 minX = 1e30f, minY = 1e30f, maxX = -1e30f, maxY = -1e30f;
        const keel::u32 firstIdx = keel::as<keel::u32>(frameTris.size());
        frameTris.reserve(frameTris.size() + n);

        keel::u32 pushed = 0u;
        for (keel::usize i = 0u; i < n; i += 3u) {
            const Color& c0 = verts[i].color;
            const Color& c1 = verts[i + 1u].color;
            const Color& c2 = verts[i + 2u].color;
            if (c0.a == 0u && c1.a == 0u && c2.a == 0u) continue;
            for (keel::usize k = 0u; k < 3u; ++k) {
                const ColoredVertex2D& v = verts[i + k];
                const Vec2 p = PxPt(v.pos);
                minX = keel::min(minX, p.x);
                minY = keel::min(minY, p.y);
                maxX = keel::max(maxX, p.x);
                maxY = keel::max(maxY, p.y);
                frameTris.push_back(TriVertex{
                    p.x, p.y,
                    v.color.r / 255.0f, v.color.g / 255.0f, v.color.b / 255.0f, v.color.a / 255.0f
                });
            }
            pushed += 3u;
        }
        if (pushed == 0u) return;
        const Rect batchBounds(minX, minY, keel::max(1.0f, maxX - minX), keel::max(1.0f, maxY - minY));

        if (!drawBatches.empty()) {
            DrawBatch& last = drawBatches.back();
            if (last.kind == BatchKind::Tris &&
                last.scissor == curScissor && last.roundedClipIdx == curRoundedClipIdx) {
                last.count += pushed;
                last.boundsPx = UnionRect(last.boundsPx, batchBounds);
                return;
            }
        }
        drawBatches.push_back(DrawBatch{
            .kind = BatchKind::Tris,
            .first = firstIdx,
            .count = pushed,
            .tex = 0u,
            .isLcd = false,
            .lcdRgbKey = 0u,
            .scissor = curScissor,
            .roundedClipIdx = curRoundedClipIdx,
            .boundsPx = batchBounds
        });
    }

#if GUIKIT_HAS_TEXT_RASTERIZER
    void ResetAtlas() {
        FlushQuads();
        atlasMap.clear();
        shelfX = 1u;
        shelfY = 1u;
        shelfH = 0u;
        atlasLcdMap.clear();
        lcdShelfX = 1u;
        lcdShelfY = 1u;
        lcdShelfH = 0u;
    }

    bool EnsureLcdAtlas() {
        if (atlasLcdTex != 0u) return true;
        if (!initialized) return false;
        gl.GenTextures(1, &atlasLcdTex);
        if (atlasLcdTex == 0u) return false;
        gl.BindTexture(kGlTexture2D, atlasLcdTex);
        gl.TexParameteri(kGlTexture2D, kGlTextureMinFilter, keel::as<GLint>(kGlNearest));
        gl.TexParameteri(kGlTexture2D, kGlTextureMagFilter, keel::as<GLint>(kGlNearest));
        gl.TexParameteri(kGlTexture2D, kGlTextureWrapS, keel::as<GLint>(kGlClampToEdge));
        gl.TexParameteri(kGlTexture2D, kGlTextureWrapT, keel::as<GLint>(kGlClampToEdge));
        gl.PixelStorei(kGlUnpackAlignment, 4);
        keel::Array<keel::u8> zeroLcd(keel::as<keel::usize>(kLcdAtlasSize) * kLcdAtlasSize * 4u, 0u);
        gl.TexImage2D(
            kGlTexture2D,
            0,
            keel::as<GLint>(kGlRgba8),
            keel::as<GLsizei>(kLcdAtlasSize),
            keel::as<GLsizei>(kLcdAtlasSize),
            0,
            kGlRgba,
            kGlUnsignedByte,
            zeroLcd.data()
        );
        gl.BindTexture(kGlTexture2D, 0);
        return true;
    }

    const AtlasGlyph* ResolveAtlasGlyph(keel::u32 cp, keel::f32 scaledPx, FontStyle style, FontHinting effHint, keel::u8 phase) {
        const keel::u16 sizeQ4 = keel::as<keel::u16>(keel::clamp(keel::round_i32(scaledPx * 4.0f), 4, 2048));
        const keel::u8 flags = keel::as<keel::u8>((keel::as<keel::u8>(effHint) & 3u) | ((phase & 3u) << 2));
        const AtlasKey key{
            .codepoint = cp,
            .sizeQ4 = sizeQ4,
            .style = keel::as<keel::u8>(style),
            .flags = flags
        };
        if (const AtlasGlyph* found = atlasMap.get(key)) {
            return found;
        }

        TextEngine::RasterizedGlyph rg{};
        if (!ft.RasterizeCodepoint(cp, scaledPx, style, effHint, /*subpixel=*/false, phase, rg)) {
            return nullptr;
        }

        AtlasGlyph ag{};
        ag.width = rg.width;
        ag.height = rg.height;
        ag.bearingX = rg.bearingX;
        ag.bearingY = rg.bearingY;
        ag.advancePx = rg.advancePx;
        ag.empty = rg.empty || !rg.bitmap || rg.width == 0u || rg.height == 0u;

        if (!ag.empty) {
            if (rg.width + 2u >= kAtlasSize || rg.height + 2u >= kAtlasSize) {
                ag.empty = true;
            } else {
                if (shelfX + rg.width + 1u >= kAtlasSize) {
                    shelfX = 1u;
                    shelfY += shelfH + 1u;
                    shelfH = 0u;
                }
                if (shelfY + rg.height + 1u >= kAtlasSize) {
                    FlushQuads();
                    atlasMap.clear();
                    shelfX = 1u;
                    shelfY = 1u;
                    shelfH = 0u;
                }

                const keel::u32 gx = shelfX;
                const keel::u32 gy = shelfY;
                shelfX += rg.width + 1u;
                shelfH = keel::max(shelfH, keel::as<keel::u32>(rg.height));

                gl.BindTexture(kGlTexture2D, atlasTex);
                gl.PixelStorei(kGlUnpackAlignment, 1);
                gl.TexSubImage2D(
                    kGlTexture2D,
                    0,
                    keel::as<GLint>(gx),
                    keel::as<GLint>(gy),
                    keel::as<GLsizei>(rg.width),
                    keel::as<GLsizei>(rg.height),
                    kGlRed,
                    kGlUnsignedByte,
                    rg.bitmap
                );

                const keel::f32 inv = 1.0f / keel::as<keel::f32>(kAtlasSize);
                ag.u0 = keel::as<keel::f32>(gx) * inv;
                ag.v0 = keel::as<keel::f32>(gy) * inv;
                ag.u1 = keel::as<keel::f32>(gx + rg.width) * inv;
                ag.v1 = keel::as<keel::f32>(gy + rg.height) * inv;
            }
        }

        atlasMap.put(key, ag);
        return atlasMap.get(key);
    }

    const AtlasGlyph* ResolveLcdAtlasGlyph(keel::u32 cp, keel::f32 scaledPx, FontStyle style, FontHinting effHint, keel::u8 phase) {
        if (!EnsureLcdAtlas()) {
            return nullptr;
        }
        const keel::u16 sizeQ4 = keel::as<keel::u16>(keel::clamp(keel::round_i32(scaledPx * 4.0f), 4, 2048));
        const keel::u8 flags = keel::as<keel::u8>((keel::as<keel::u8>(effHint) & 3u) | ((phase & 3u) << 2));
        const AtlasKey key{
            .codepoint = cp,
            .sizeQ4 = sizeQ4,
            .style = keel::as<keel::u8>(style),
            .flags = flags
        };
        if (const AtlasGlyph* found = atlasLcdMap.get(key)) {
            return found;
        }

        TextEngine::RasterizedGlyph rg{};
        if (!ft.RasterizeCodepoint(cp, scaledPx, style, effHint, /*subpixel=*/true, phase, rg)) {
            return nullptr;
        }

        AtlasGlyph ag{};
        ag.width = rg.width;
        ag.height = rg.height;
        ag.bearingX = rg.bearingX;
        ag.bearingY = rg.bearingY;
        ag.advancePx = rg.advancePx;
        ag.empty = rg.empty || !rg.bitmap || rg.width == 0u || rg.height == 0u;

        if (!ag.empty) {
            if (rg.width + 2u >= kLcdAtlasSize || rg.height + 2u >= kLcdAtlasSize) {
                ag.empty = true;
            } else {
                if (lcdShelfX + rg.width + 1u >= kLcdAtlasSize) {
                    lcdShelfX = 1u;
                    lcdShelfY += lcdShelfH + 1u;
                    lcdShelfH = 0u;
                }
                if (lcdShelfY + rg.height + 1u >= kLcdAtlasSize) {
                    FlushQuads();
                    atlasLcdMap.clear();
                    lcdShelfX = 1u;
                    lcdShelfY = 1u;
                    lcdShelfH = 0u;
                }

                const keel::u32 gx = lcdShelfX;
                const keel::u32 gy = lcdShelfY;
                lcdShelfX += rg.width + 1u;
                lcdShelfH = keel::max(lcdShelfH, keel::as<keel::u32>(rg.height));

                const keel::usize numPx = keel::as<keel::usize>(rg.width) * rg.height;
                lcdUploadScratch.resize(numPx * 4u);
                if (rg.isSubpixel) {
                    for (keel::u32 y = 0u; y < rg.height; ++y) {
                        const keel::u8* srcRow = rg.bitmap + keel::as<keel::usize>(y) * rg.strideBytes;
                        keel::u8* dstRow = lcdUploadScratch.data() + keel::as<keel::usize>(y) * rg.width * 4u;
                        for (keel::u32 x = 0u; x < rg.width; ++x) {
                            dstRow[x * 4u + 0u] = srcRow[x * 3u + 0u];
                            dstRow[x * 4u + 1u] = srcRow[x * 3u + 1u];
                            dstRow[x * 4u + 2u] = srcRow[x * 3u + 2u];
                            dstRow[x * 4u + 3u] = 255u;
                        }
                    }
                } else {
                    for (keel::u32 y = 0u; y < rg.height; ++y) {
                        const keel::u8* srcRow = rg.bitmap + keel::as<keel::usize>(y) * rg.strideBytes;
                        keel::u8* dstRow = lcdUploadScratch.data() + keel::as<keel::usize>(y) * rg.width * 4u;
                        for (keel::u32 x = 0u; x < rg.width; ++x) {
                            const keel::u8 c = srcRow[x];
                            dstRow[x * 4u + 0u] = c;
                            dstRow[x * 4u + 1u] = c;
                            dstRow[x * 4u + 2u] = c;
                            dstRow[x * 4u + 3u] = 255u;
                        }
                    }
                }

                gl.BindTexture(kGlTexture2D, atlasLcdTex);
                gl.PixelStorei(kGlUnpackAlignment, 4);
                gl.TexSubImage2D(
                    kGlTexture2D,
                    0,
                    keel::as<GLint>(gx),
                    keel::as<GLint>(gy),
                    keel::as<GLsizei>(rg.width),
                    keel::as<GLsizei>(rg.height),
                    kGlRgba,
                    kGlUnsignedByte,
                    lcdUploadScratch.data()
                );

                const keel::f32 inv = 1.0f / keel::as<keel::f32>(kLcdAtlasSize);
                ag.u0 = keel::as<keel::f32>(gx) * inv;
                ag.v0 = keel::as<keel::f32>(gy) * inv;
                ag.u1 = keel::as<keel::f32>(gx + rg.width) * inv;
                ag.v1 = keel::as<keel::f32>(gy + rg.height) * inv;
            }
        }

        atlasLcdMap.put(key, ag);
        return atlasLcdMap.get(key);
    }
#endif
};

GlEs3Canvas::GlEs3Canvas(GlProcAddressFn procLoader, bool loadDefaultFonts)
    : m_impl(keel::make_unique<Impl>()) {
    keel::discard(m_impl->Init(procLoader, loadDefaultFonts));
}

GlEs3Canvas::~GlEs3Canvas() {
    if (m_impl) {
        m_impl->Shutdown();
    }
}

bool GlEs3Canvas::IsInitialized() const noexcept {
    return m_impl && m_impl->initialized;
}

bool GlEs3Canvas::IsDesktopGl() const noexcept {
    return m_impl && m_impl->isDesktopGl;
}

keel::StringRef GlEs3Canvas::GetGlVersionString() const noexcept {
    return m_impl ? m_impl->glVersion.as_ref() : keel::StringRef{};
}

keel::StringRef GlEs3Canvas::GetGlRendererString() const noexcept {
    return m_impl ? m_impl->glRenderer.as_ref() : keel::StringRef{};
}

keel::i32 GlEs3Canvas::GetMsaaSamples() const noexcept {
    return m_impl ? m_impl->msaaSamples : 0;
}

keel::i32 GlEs3Canvas::GetStencilBits() const noexcept {
    return m_impl ? m_impl->stencilBits : 0;
}

bool GlEs3Canvas::LoadFontFile(keel::StringRef path, FontStyle style) {
#if GUIKIT_HAS_TEXT_RASTERIZER
    if (const auto asset = Assets::Find(path); asset && !asset->Empty()) {
        m_impl->ResetAtlas();
        return m_impl->ft.LoadFontMemory(asset->Bytes(), style, /*copyData=*/false);
    }
    if (auto bytes = keel::fs_read_file(path)) {
        m_impl->ResetAtlas();
        return m_impl->ft.LoadFontMemory(*bytes, style, /*copyData=*/true);
    }
#else
    keel::unused(path);
    keel::unused(style);
#endif
    return false;
}

bool GlEs3Canvas::LoadFontMemory(
    keel::StringRef /*name*/,
    keel::ArrayRef<keel::u8> data,
    FontStyle style,
    keel::StringRef /*mimeType*/
) {
#if GUIKIT_HAS_TEXT_RASTERIZER
    if (data.empty()) return false;
    m_impl->ResetAtlas();
    return m_impl->ft.LoadFontMemory(data, style, /*copyData=*/true);
#else
    keel::unused(data);
    keel::unused(style);
    return false;
#endif
}

bool GlEs3Canvas::AddFallbackFontMemory(
    keel::ArrayRef<keel::u8> data,
    bool copyData
) {
#if GUIKIT_HAS_TEXT_RASTERIZER
    if (data.empty()) return false;
    if (m_impl->ft.AddFallbackFontMemory(data, copyData)) {
        m_impl->ResetAtlas();
        return true;
    }
    return false;
#else
    keel::unused(data);
    keel::unused(copyData);
    return false;
#endif
}

void GlEs3Canvas::ClearFallbackFonts() noexcept {
#if GUIKIT_HAS_TEXT_RASTERIZER
    m_impl->ft.ClearFallbackFonts();
    m_impl->ResetAtlas();
#endif
}

void GlEs3Canvas::Begin(keel::u32 width, keel::u32 height, keel::f32 scale) {
    m_impl->fbWidth = width;
    m_impl->fbHeight = height;
    m_impl->scale = (scale > 0.0f) ? scale : 1.0f;
    m_impl->xfScale = 1.0f;
    m_impl->xfOffset = {0.0f, 0.0f};
    m_impl->transformStack.clear();
    m_impl->clipStack.clear();
    m_impl->roundedClipStack.clear();
    m_impl->frameQuads.clear();
    m_impl->frameTris.clear();
    m_impl->frameGlass.clear();
    m_impl->frameGrads.clear();
    m_impl->drawBatches.clear();
    m_impl->roundedClipTable.clear();
    m_impl->roundedClipTable.push_back(Impl::RoundedClipSnapshot{});
    m_impl->curScissor = Impl::ScissorState{};
    m_impl->curRoundedClipIdx = 0u;
    m_impl->activeGpuPassesThisFrame = 0u;
    m_impl->usedGlassThisFrame = false;
    m_impl->used3dThisFrame = false;
    m_impl->gradReadyThisFlush = false;
    m_impl->renderingToSceneFbo = false;
    m_impl->activeTargetFbo = 0u;
    m_impl->blurValid = false;
    m_impl->backdropDirtyAny = false;
    m_impl->dirtyBackdropPx = Rect{};
    m_impl->cachedBlurOffset = 0.0f;
    m_impl->blurCapturesThisFrame = 0u;
    ++m_impl->frameCounter;

    if (!m_impl->initialized) return;

    m_impl->BeginTimerQuery();

    auto& gl = m_impl->gl;
    if (m_impl->usedGlassPrevFrame && m_impl->fboSupported && !m_impl->glassInitFailed) {
        keel::discard(m_impl->EnsureSceneFboActive(/*blitExistingFromDefault=*/false));
    } else if (m_impl->fboSupported && gl.BindFramebuffer) {
        gl.BindFramebuffer(kGlFramebuffer, 0u);
    }
    gl.Viewport(0, 0, keel::as<GLsizei>(width), keel::as<GLsizei>(height));
    gl.Disable(kGlDepthTest);
    gl.Disable(kGlStencilTest);
    gl.Disable(kGlCullFace);
    gl.Disable(kGlScissorTest);
    if (m_impl->isDesktopGl && m_impl->msaaSamples > 1 && !m_impl->renderingToSceneFbo) {
        gl.Enable(kGlMultisample);
    }
    gl.Enable(kGlBlend);
    gl.BlendEquation(kGlFuncAdd);
    gl.BlendFuncSeparate(kGlSrcAlpha, kGlOneMinusSrcAlpha, kGlOne, kGlOneMinusSrcAlpha);
}

void GlEs3Canvas::End() {
    if (!m_impl->initialized) return;
    m_impl->FlushAll();
    m_impl->PresentSceneFboToDefault();
    m_impl->usedGlassPrevFrame = m_impl->usedGlassThisFrame;
    if (m_impl->usedGlassThisFrame) {
        m_impl->glassUnusedStreak = 0u;
    } else if (m_impl->sceneFbo != 0u) {
        if (++m_impl->glassUnusedStreak >= Impl::kGlassIdleReleaseFrames) {
            m_impl->ReleaseGlassFbos();
            m_impl->glassUnusedStreak = 0u;
        }
    }
    m_impl->gl.Disable(kGlScissorTest);
    m_impl->EndTimerQuery();
}

keel::f32 GlEs3Canvas::GetScale() const noexcept {
    return m_impl->EffScale();
}

Transform2D GlEs3Canvas::GetPixelTransform() const noexcept {
    return Transform2D{
        m_impl->EffScale(),
        Vec2{m_impl->xfOffset.x * m_impl->scale, m_impl->xfOffset.y * m_impl->scale}
    };
}

void GlEs3Canvas::SetScale(keel::f32 scale) {
    m_impl->scale = (scale > 0.0f) ? scale : 1.0f;
}

void GlEs3Canvas::PushTransform(const Transform2D& transform) {
    m_impl->transformStack.push_back(Impl::TransformState{m_impl->xfScale, m_impl->xfOffset});
    const Transform2D combined = Transform2D{m_impl->xfScale, m_impl->xfOffset}.Then(transform);
    m_impl->xfScale = combined.scale;
    m_impl->xfOffset = combined.offset;
}

void GlEs3Canvas::PopTransform() {
    if (m_impl->transformStack.empty()) return;
    const auto prev = m_impl->transformStack.back();
    m_impl->transformStack.pop_back();
    m_impl->xfScale = prev.scale;
    m_impl->xfOffset = prev.offset;
}

keel::StringRef GlEs3Canvas::GetBackendName() const noexcept {
#if defined(__EMSCRIPTEN__)
    return keel::StringRef("WebGL 2.0 (Native GPU)");
#else
    return (m_impl && m_impl->isDesktopGl)
        ? keel::StringRef("OpenGL 3.3 Core (Native GPU)")
        : keel::StringRef("OpenGL ES 3.0 (Native GPU)");
#endif
}

void GlEs3Canvas::Clear(Color color, keel::Optional<Rect> rect) {
    if (!m_impl->initialized) return;
    m_impl->FlushAll();
    auto& gl = m_impl->gl;

    if (!rect.has_value()) {
        gl.Disable(kGlScissorTest);
        gl.ClearColor(color.r / 255.0f, color.g / 255.0f, color.b / 255.0f, color.a / 255.0f);
        GLbitfield mask = kGlColorBufferBit;
        if (m_impl->stencilBits > 0 || m_impl->renderingToSceneFbo) {
            if (gl.StencilMask) gl.StencilMask(0xFFu);
            if (gl.ClearStencil) gl.ClearStencil(0);
            mask |= kGlStencilBufferBit;
        }
        gl.Clear(mask);
        m_impl->MarkBackdropDirtyFull();
        m_impl->ApplyClip();
    } else {
        const Rect pr = m_impl->PxRect(*rect);
        const GLint x0 = keel::max(0, keel::floor_i32(pr.x));
        const GLint y0Top = keel::max(0, keel::floor_i32(pr.y));
        const GLint x1 = keel::min(keel::as<GLint>(m_impl->fbWidth), keel::ceil_i32(pr.Right()));
        const GLint y1Top = keel::min(keel::as<GLint>(m_impl->fbHeight), keel::ceil_i32(pr.Bottom()));
        const GLsizei w = keel::max(0, x1 - x0);
        const GLsizei h = keel::max(0, y1Top - y0Top);
        const GLint glY = keel::as<GLint>(m_impl->fbHeight) - y1Top;
        gl.Enable(kGlScissorTest);
        gl.Scissor(x0, keel::max(0, glY), w, h);
        gl.ClearColor(color.r / 255.0f, color.g / 255.0f, color.b / 255.0f, color.a / 255.0f);
        gl.Clear(kGlColorBufferBit);
        m_impl->MarkBackdropDirty(pr);
        m_impl->ApplyClip();
    }
}

void GlEs3Canvas::PushClip(Rect clipRect) {
    PushRoundedClip(clipRect, 0.0f);
}

void GlEs3Canvas::PushRoundedClip(Rect clipRect, keel::f32 cornerRadius) {
    const Rect mapped = m_impl->PxRect(clipRect);
    const keel::f32 rPx = cornerRadius * m_impl->EffScale();
    if (!m_impl->clipStack.empty()) {
        m_impl->clipStack.push_back(m_impl->clipStack.back().Intersect(mapped));
    } else {
        m_impl->clipStack.push_back(mapped);
    }
    if (rPx > 0.5f && mapped.w > 0.0f && mapped.h > 0.0f) {
        const keel::f32 clampedR = keel::min(rPx, keel::min(mapped.w, mapped.h) * 0.5f);
        m_impl->roundedClipStack.push_back(Impl::RoundedClipEntry{
            mapped,
            clampedR,
            m_impl->clipStack.size()
        });
    }
    m_impl->RefreshClipState();
}

void GlEs3Canvas::PopClip() {
    if (m_impl->clipStack.empty()) return;
    const keel::usize poppedDepth = m_impl->clipStack.size();
    m_impl->clipStack.pop_back();
    while (!m_impl->roundedClipStack.empty() && m_impl->roundedClipStack.back().depth >= poppedDepth) {
        m_impl->roundedClipStack.pop_back();
    }
    m_impl->RefreshClipState();
}

void GlEs3Canvas::DrawRect(Rect rect, Color fill) {
    if (fill.a == 0u || rect.w <= 0.0f || rect.h <= 0.0f) return;
    const Rect pr = m_impl->PxRect(rect);
    if (m_impl->IsClippedOut(pr, 0.0f)) return;
    m_impl->PushRect(QuadInstance{
        pr.x, pr.y, pr.w, pr.h,
        0.0f, 0.0f, 1.0f, 1.0f,
        fill.r / 255.0f, fill.g / 255.0f, fill.b / 255.0f, fill.a / 255.0f,
        0.0f, 0.0f, 0.0f, 0.0f,
        0.0f, 0.0f, kModeRoundRect, 0.0f
    });
}

void GlEs3Canvas::DrawRoundRect(
    Rect rect,
    keel::f32 radius,
    Color fill,
    Color stroke,
    keel::f32 strokeWidth
) {
    if (rect.w <= 0.0f || rect.h <= 0.0f) return;
    const bool hasFill = (fill.a > 0u);
    const bool hasStroke = (stroke.a > 0u && strokeWidth > 0.0f);
    if (!hasFill && !hasStroke) return;

    const keel::f32 eff = m_impl->EffScale();
    const Rect pr = m_impl->PxRect(rect);
    if (m_impl->IsClippedOut(pr, 2.0f)) return;
    const keel::f32 rPx = keel::max(0.0f, radius * eff);
    const keel::f32 swPx = hasStroke ? keel::max(1.0f, strokeWidth * eff) : 0.0f;

    m_impl->PushRect(QuadInstance{
        pr.x, pr.y, pr.w, pr.h,
        0.0f, 0.0f, 1.0f, 1.0f,
        fill.r / 255.0f, fill.g / 255.0f, fill.b / 255.0f, fill.a / 255.0f,
        stroke.r / 255.0f, stroke.g / 255.0f, stroke.b / 255.0f, stroke.a / 255.0f,
        rPx, swPx, kModeRoundRect, 0.0f
    });
}

void GlEs3Canvas::DrawShadow(
    Rect rect,
    keel::f32 cornerRadius,
    keel::f32 blurRadius,
    Vec2 offset,
    Color color,
    keel::f32 spread
) {
    if (!m_impl->initialized || color.a == 0u || rect.w <= 0.0f || rect.h <= 0.0f) return;
    const Rect shifted(
        rect.x + offset.x - spread,
        rect.y + offset.y - spread,
        rect.w + spread * 2.0f,
        rect.h + spread * 2.0f
    );
    if (shifted.w <= 0.0f || shifted.h <= 0.0f) return;

    const keel::f32 eff = m_impl->EffScale();
    const Rect pr = m_impl->PxRect(shifted);
    const keel::f32 sigma = keel::max(0.0f, blurRadius * eff * 0.5f);
    const keel::f32 rPx = keel::clamp((cornerRadius + spread) * eff, 0.0f, keel::min(pr.w, pr.h) * 0.5f);
    const keel::f32 pad = keel::ceil(3.0f * sigma) + 1.0f;
    const Rect shadowBounds(pr.x - pad, pr.y - pad, pr.w + pad * 2.0f, pr.h + pad * 2.0f);
    if (m_impl->IsClippedOut(shadowBounds, 2.0f)) return;

    m_impl->PushQuad(QuadInstance{
        shadowBounds.x, shadowBounds.y, shadowBounds.w, shadowBounds.h,
        pr.w * 0.5f, pr.h * 0.5f, 0.0f, 0.0f,
        color.r / 255.0f, color.g / 255.0f, color.b / 255.0f, color.a / 255.0f,
        0.0f, 0.0f, 0.0f, 0.0f,
        rPx, sigma, kModeShadow, 0.0f
    }, 0u);
}

bool GlEs3Canvas::SupportsBackdropBlur() const noexcept {
    return m_impl && m_impl->initialized && m_impl->fboSupported && !m_impl->glassInitFailed;
}

void GlEs3Canvas::DrawGlassRect(Rect rect, keel::f32 radius, const GlassParams& params) {
    if (rect.w <= 0.0f || rect.h <= 0.0f) return;
    if (!SupportsBackdropBlur()) {
        ICanvas::DrawGlassRect(rect, radius, params);
        return;
    }

    const keel::f32 eff = m_impl->EffScale();
    const Rect pr = m_impl->PxRect(rect);
    if (m_impl->IsClippedOut(pr, 2.0f)) return;

    const keel::f32 rPx = keel::clamp(radius * eff, 0.0f, keel::min(pr.w, pr.h) * 0.5f);
    const keel::u16 clipIdx = m_impl->EffectiveRoundedClipIdx(
        Rect(pr.x - 2.0f, pr.y - 2.0f, pr.w + 4.0f, pr.h + 4.0f)
    );
    const keel::u32 gIdx = keel::as<keel::u32>(m_impl->frameGlass.size());
    m_impl->frameGlass.push_back(Impl::GlassDrawCmd{
        .rectPx = pr,
        .radiusPx = rPx,
        .params = params,
        .effScale = eff
    });
    m_impl->drawBatches.push_back(Impl::DrawBatch{
        .kind = Impl::BatchKind::Glass,
        .first = gIdx,
        .count = 1u,
        .tex = 0u,
        .isLcd = false,
        .lcdRgbKey = 0u,
        .scissor = m_impl->curScissor,
        .roundedClipIdx = clipIdx,
        .boundsPx = pr
    });
    m_impl->usedGlassThisFrame = true;
}

void GlEs3Canvas::DrawGradientRoundRect(
    Rect rect,
    keel::f32 radius,
    const Gradient& fill,
    Color stroke,
    keel::f32 strokeWidth,
    const Gradient* strokeGradient
) {
    if (!m_impl || !m_impl->initialized || rect.w <= 0.0f || rect.h <= 0.0f) return;
    const bool hasFill = fill.HasVisibleColor();
    const bool hasStrokeGrad = (strokeGradient != nullptr && strokeGradient->HasVisibleColor());
    const bool hasStroke = (strokeWidth > 0.0f) && (stroke.a > 0u || hasStrokeGrad);
    if (!hasFill && !hasStroke) return;

    if (m_impl->gradInitFailed) {
        ICanvas::DrawGradientRoundRect(rect, radius, fill, stroke, strokeWidth, strokeGradient);
        return;
    }

    const keel::f32 eff = m_impl->EffScale();
    const Rect pr = m_impl->PxRect(rect);
    if (m_impl->IsClippedOut(pr, 2.0f)) return;

    const keel::f32 rPx = keel::clamp(radius * eff, 0.0f, keel::min(pr.w, pr.h) * 0.5f);
    const keel::f32 swPx = hasStroke ? keel::max(1.0f, strokeWidth * eff) : 0.0f;
    const Rect gradBounds(pr.x - 2.0f, pr.y - 2.0f, pr.w + 4.0f, pr.h + 4.0f);

    if (m_impl->frameGrads.size() >= Impl::kMaxGradCmdsPerFlush) {
        m_impl->FlushAll();
    }
    const keel::u16 clipIdx = m_impl->EffectiveRoundedClipIdx(gradBounds);

    auto packStopsInto = [](const Gradient& g, keel::f32* outStops, keel::f32* outOffsets) noexcept {
        const keel::u8 n = (g.stopCount > 4u) ? 4u : g.stopCount;
        for (keel::usize i = 0u; i < 4u; ++i) {
            const GradientStop& s = (i < n) ? g.stops[i] : g.stops[(n > 0u) ? (n - 1u) : 0u];
            outStops[i * 4u + 0u] = s.color.r / 255.0f;
            outStops[i * 4u + 1u] = s.color.g / 255.0f;
            outStops[i * 4u + 2u] = s.color.b / 255.0f;
            outStops[i * 4u + 3u] = s.color.a / 255.0f;
            outOffsets[i] = s.offset;
        }
    };

    Impl::PackedGradCmd packed{};
    keel::f32* d = packed.data;
    // Texel 0: rectPx
    d[0] = pr.x;
    d[1] = pr.y;
    d[2] = pr.w;
    d[3] = pr.h;
    // Texel 1: fillMeta (stopCount, isRadial, radiusPx, strokeWidthPx)
    d[4] = hasFill ? keel::as<keel::f32>(fill.stopCount) : 0.0f;
    d[5] = (hasFill && fill.kind == GradientKind::Radial) ? 1.0f : 0.0f;
    d[6] = rPx;
    d[7] = swPx;
    // Texel 2: fillGeom
    if (hasFill) {
        d[8]  = fill.start.x;
        d[9]  = fill.start.y;
        d[10] = fill.end.x;
        d[11] = fill.end.y;
        // Texel 3: fillOffsets, Texels 4..7: fillStops[0..3]
        packStopsInto(fill, d + 16, d + 12);
    } else {
        d[12] = 0.0f; d[13] = 1.0f; d[14] = 1.0f; d[15] = 1.0f;
    }
    // Texel 8: strokeMeta (stopCount, isRadial, hasFill, hasStroke)
    d[32] = hasStrokeGrad ? keel::as<keel::f32>(strokeGradient->stopCount) : 0.0f;
    d[33] = (hasStrokeGrad && strokeGradient->kind == GradientKind::Radial) ? 1.0f : 0.0f;
    d[34] = hasFill ? 1.0f : 0.0f;
    d[35] = hasStroke ? 1.0f : 0.0f;
    if (hasStrokeGrad) {
        // Texel 9: strokeGeom
        d[36] = strokeGradient->start.x;
        d[37] = strokeGradient->start.y;
        d[38] = strokeGradient->end.x;
        d[39] = strokeGradient->end.y;
        // Texel 10: strokeOffsets, Texels 11..14: strokeStops[0..3]
        packStopsInto(*strokeGradient, d + 44, d + 40);
    } else if (hasStroke) {
        d[40] = 0.0f; d[41] = 1.0f; d[42] = 1.0f; d[43] = 1.0f;
        d[44] = stroke.r / 255.0f;
        d[45] = stroke.g / 255.0f;
        d[46] = stroke.b / 255.0f;
        d[47] = stroke.a / 255.0f;
    } else {
        d[40] = 0.0f; d[41] = 1.0f; d[42] = 1.0f; d[43] = 1.0f;
    }

    const keel::u32 gIdx = keel::as<keel::u32>(m_impl->frameGrads.size());
    m_impl->frameGrads.push_back(packed);

    if (!m_impl->drawBatches.empty()) {
        Impl::DrawBatch& last = m_impl->drawBatches.back();
        if (last.kind == Impl::BatchKind::Gradients &&
            last.scissor == m_impl->curScissor &&
            last.roundedClipIdx == clipIdx) {
            ++last.count;
            last.boundsPx = Impl::UnionRect(last.boundsPx, gradBounds);
            return;
        }
    }

    m_impl->drawBatches.push_back(Impl::DrawBatch{
        .kind = Impl::BatchKind::Gradients,
        .first = gIdx,
        .count = 1u,
        .tex = 0u,
        .isLcd = false,
        .lcdRgbKey = 0u,
        .scissor = m_impl->curScissor,
        .roundedClipIdx = clipIdx,
        .boundsPx = gradBounds
    });
}

Vec2 GlEs3Canvas::MeasureText(keel::StringRef text, keel::f32 fontSize) {
    return MeasureTextStyled(text, fontSize, GetDefaultFontStyle());
}

Vec2 GlEs3Canvas::MeasureTextStyled(keel::StringRef text, keel::f32 fontSize, FontStyle style) {
    if (fontSize <= 0.0f) return {0.0f, 0.0f};
#if GUIKIT_HAS_TEXT_RASTERIZER
    if (m_impl->ft.HasFontForStyle(style)) {
        const keel::f32 eff = m_impl->EffScale();
        const FontHinting effHint = TextCompositor::ResolveEffectiveHinting(m_impl->textSettings.hinting, eff);
        const Vec2 px = m_impl->ft.MeasureText(text, fontSize * eff, style, effHint);
        return {px.x / eff, px.y / eff};
    }
#endif
    const keel::f32 ratio = (style == FontStyle::Monospace) ? 0.60f : kDefaultCharAdvanceRatio;
    const keel::f32 w = keel::as<keel::f32>(CountUtf8Codepoints(text)) * (fontSize * ratio);
    return {w, GetLineHeight(fontSize)};
}

keel::f32 GlEs3Canvas::GetLineHeight(keel::f32 fontSize) {
    if (fontSize <= 0.0f) return 0.0f;
#if GUIKIT_HAS_TEXT_RASTERIZER
    if (m_impl->ft.HasFontForStyle(FontStyle::Regular)) {
        const keel::f32 eff = m_impl->EffScale();
        const FontHinting effHint = TextCompositor::ResolveEffectiveHinting(m_impl->textSettings.hinting, eff);
        TextEngine::FontMetrics fm{};
        if (m_impl->ft.GetFontMetrics(fontSize * eff, FontStyle::Regular, effHint, fm)) {
            return fm.lineHeightPx / eff;
        }
    }
#endif
    return fontSize * kDefaultLineHeightMultiplier;
}

void GlEs3Canvas::DrawText(keel::StringRef text, Vec2 pos, keel::f32 fontSize, Color color) {
    DrawTextStyled(text, pos, fontSize, color, GetDefaultFontStyle(), 0.0f);
}

void GlEs3Canvas::DrawTextStyled(
    keel::StringRef text,
    Vec2 pos,
    keel::f32 fontSize,
    Color color,
    FontStyle style,
    keel::f32 angleDeg
) {
    if (!m_impl->initialized || text.empty() || fontSize <= 0.0f || color.a == 0u) return;

#if GUIKIT_HAS_TEXT_RASTERIZER
    if (!m_impl->ft.HasFontForStyle(style)) return;

    const keel::f32 eff = m_impl->EffScale();
    const keel::f32 scaledPx = fontSize * eff;
    const FontHinting effHint = TextCompositor::ResolveEffectiveHinting(m_impl->textSettings.hinting, eff);
    TextEngine::FontMetrics fm{};
    if (!m_impl->ft.GetFontMetrics(scaledPx, style, effHint, fm)) {
        return;
    }

    const Vec2 originPx = m_impl->PxPt(pos);
    const bool hasRot = (keel::abs(angleDeg) > 0.01f);
    const keel::f32 rad = hasRot ? keel::deg_to_rad(angleDeg) : 0.0f;
    const keel::f32 cosA = hasRot ? keel::cos(rad) : 1.0f;
    const keel::f32 sinA = hasRot ? keel::sin(rad) : 0.0f;

    const FontSmoothing effSmooth = hasRot
        ? FontSmoothing::Grayscale
        : TextCompositor::ResolveEffectiveSmoothing(m_impl->textSettings.smoothing, eff);
    const bool useLcd = (!hasRot && (effSmooth == FontSmoothing::SubpixelRGB || effSmooth == FontSmoothing::SubpixelBGR));
    const bool bgrOrder = (effSmooth == FontSmoothing::SubpixelBGR);
    const bool useSubPhase = (!hasRot && effHint != FontHinting::Normal);

    const keel::f32 clampedContrast = keel::clamp(m_impl->textSettings.contrast, 0.5f, 2.0f);
    const keel::f32 invContrast = 1.0f / clampedContrast;
    const keel::f32 sizeFactor = keel::clamp((28.0f - scaledPx) / 16.0f, 0.0f, 1.0f);
    const keel::f32 effDarken = keel::clamp(m_impl->textSettings.stemDarkening, 0.0f, 0.5f) * sizeFactor;
    const keel::f32 gammaFlag = m_impl->textSettings.gammaCorrectBlending ? 1.0f : 0.0f;

    const keel::f32 glyphMode = useLcd
        ? (bgrOrder ? kModeGlyphLcdBgr : kModeGlyphLcdRgb)
        : kModeGlyphR8;
    const keel::u32 lcdRgbKey = keel::as<keel::u32>(color.r) |
                                (keel::as<keel::u32>(color.g) << 8) |
                                (keel::as<keel::u32>(color.b) << 16);

    keel::f32 penX = hasRot ? 0.0f : originPx.x;
    const keel::f32 baselineY = hasRot ? fm.ascentPx : keel::round(originPx.y + fm.ascentPx);
    const keel::f32 pivotX = hasRot ? originPx.x : 0.0f;
    const keel::f32 pivotY = hasRot ? originPx.y : 0.0f;

    keel::u32 prevCp = 0u;
    keel::usize offset = 0u;
    while (offset < text.size()) {
        const keel::u32 cp = keel::utf8_decode_next(text, offset);
        if (cp == '\n' || cp == '\r') continue;
        if (cp == '\t') {
            if (const auto* sp = m_impl->ResolveAtlasGlyph(keel::as<keel::u32>(' '), scaledPx, style, effHint, 0u)) {
                penX += (sp->advancePx > 0.0f) ? (sp->advancePx * 4.0f) : (scaledPx * 2.4f);
            } else {
                penX += scaledPx * 2.4f;
            }
            prevCp = 0u;
            continue;
        }
        if (prevCp != 0u) {
            const keel::f32 kPx = m_impl->ft.GetKerningPx(prevCp, cp, scaledPx, style, effHint);
            penX += useSubPhase ? kPx : keel::round(kPx);
        }

        keel::f32 cellX = penX;
        keel::u8 phase = 0u;
        if (!hasRot) {
            if (useSubPhase) {
                if (useLcd) {
                    const keel::i32 qx = keel::round_i32(penX * 3.0f);
                    keel::i32 rem = qx % 3;
                    if (rem < 0) rem += 3;
                    cellX = keel::as<keel::f32>((qx - rem) / 3);
                    phase = keel::as<keel::u8>(rem);
                } else {
                    const keel::i32 qx = keel::round_i32(penX * 4.0f);
                    cellX = keel::as<keel::f32>(qx >> 2);
                    phase = keel::as<keel::u8>(qx & 3);
                }
            } else {
                cellX = keel::round(penX);
            }
        }

        const Impl::AtlasGlyph* ag = useLcd
            ? m_impl->ResolveLcdAtlasGlyph(cp, scaledPx, style, effHint, phase)
            : m_impl->ResolveAtlasGlyph(cp, scaledPx, style, effHint, phase);
        if (!ag) {
            prevCp = cp;
            continue;
        }

        if (!ag->empty) {
            const keel::f32 gx = cellX + keel::as<keel::f32>(ag->bearingX);
            const keel::f32 gy = baselineY - keel::as<keel::f32>(ag->bearingY);
            const GLuint tex = useLcd ? m_impl->atlasLcdTex : m_impl->atlasTex;
            m_impl->PushQuad(QuadInstance{
                gx, gy, keel::as<keel::f32>(ag->width), keel::as<keel::f32>(ag->height),
                ag->u0, ag->v0, ag->u1, ag->v1,
                color.r / 255.0f, color.g / 255.0f, color.b / 255.0f, color.a / 255.0f,
                pivotX, pivotY, invContrast, gammaFlag,
                cosA, sinA, glyphMode, effDarken
            }, tex, useLcd, lcdRgbKey, hasRot);
        }
        penX += ag->advancePx;
        prevCp = cp;
    }
#else
    keel::unused(pos);
    keel::unused(style);
    keel::unused(angleDeg);
#endif
}

void GlEs3Canvas::DrawTextBox(
    keel::StringRef text,
    Rect bounds,
    keel::f32 fontSize,
    Color color,
    keel::f32 alignX,
    keel::f32 alignY
) {
    DrawTextBoxStyled(text, bounds, fontSize, color, GetDefaultFontStyle(), alignX, alignY);
}

void GlEs3Canvas::DrawTextBoxStyled(
    keel::StringRef text,
    Rect bounds,
    keel::f32 fontSize,
    Color color,
    FontStyle style,
    keel::f32 alignX,
    keel::f32 alignY
) {
    if (!m_impl->initialized || text.empty() || fontSize <= 0.0f || color.a == 0u ||
        bounds.w <= 0.0f || bounds.h <= 0.0f) {
        return;
    }

    keel::FixedString<256> truncated;
    keel::StringRef drawStr = text;
    Vec2 dims = MeasureTextStyled(text, fontSize, style);
    bool wasTruncated = false;
    if (dims.x > bounds.w + kTextSubpixelTolerance) {
        truncated = TextUtil::TruncateWithEllipsis(text, bounds.w, fontSize, this, style);
        drawStr = truncated;
        dims = MeasureTextStyled(drawStr, fontSize, style);
        wasTruncated = true;
    }

    const keel::f32 x = bounds.x + keel::max(0.0f, (bounds.w - dims.x) * alignX);
    keel::f32 y = bounds.y + (bounds.h - dims.y) * alignY;

#if GUIKIT_HAS_TEXT_RASTERIZER
    if (m_impl->ft.HasFontForStyle(style)) {
        const keel::f32 eff = m_impl->EffScale();
        const FontHinting effHint = TextCompositor::ResolveEffectiveHinting(m_impl->textSettings.hinting, eff);
        TextEngine::FontMetrics fm{};
        if (m_impl->ft.GetFontMetrics(fontSize * eff, style, effHint, fm)) {
            const keel::f32 asc = fm.ascentPx / eff;
            const keel::f32 cap = fm.capHeightPx / eff;
            if (alignY > 0.4f && alignY < 0.6f) {
                const keel::f32 capTop = bounds.y + (bounds.h - cap) * 0.5f;
                y = capTop - (asc - cap);
            }
        }
    }
#endif

    const keel::f32 vPad = keel::max(4.0f, fontSize * 0.35f);
    const bool needsClip = wasTruncated ||
        (dims.x > bounds.w + 0.5f) ||
        (dims.y > bounds.h + vPad * 2.0f);
    if (needsClip) {
        PushClip(Rect(bounds.x - 2.0f, bounds.y - vPad, bounds.w + 4.0f, bounds.h + vPad * 2.0f));
    }
    DrawTextStyled(drawStr, {x, y}, fontSize, color, style, 0.0f);
    if (needsClip) {
        PopClip();
    }
}

void GlEs3Canvas::DrawLine(Vec2 p1, Vec2 p2, Color color, keel::f32 strokeWidth) {
    if (!m_impl->initialized || color.a == 0u || strokeWidth <= 0.0f) return;
    const keel::f32 eff = m_impl->EffScale();
    const Vec2 a = m_impl->PxPt(p1);
    const Vec2 b = m_impl->PxPt(p2);
    const keel::f32 swPx = keel::max(1.0f, strokeWidth * eff);
    const keel::f32 halfW = swPx * 0.5f + 1.0f;

    const keel::f32 minX = keel::min(a.x, b.x) - halfW;
    const keel::f32 minY = keel::min(a.y, b.y) - halfW;
    const keel::f32 maxX = keel::max(a.x, b.x) + halfW;
    const keel::f32 maxY = keel::max(a.y, b.y) + halfW;

    m_impl->PushQuad(QuadInstance{
        minX, minY, maxX - minX, maxY - minY,
        a.x, a.y, b.x, b.y,
        color.r / 255.0f, color.g / 255.0f, color.b / 255.0f, color.a / 255.0f,
        0.0f, 0.0f, 0.0f, 0.0f,
        0.0f, swPx, kModeLine, 0.0f
    }, 0u);
}

void GlEs3Canvas::DrawArc(
    Vec2 center,
    keel::f32 radius,
    keel::f32 startAngleRad,
    keel::f32 endAngleRad,
    Color color,
    keel::f32 strokeWidth,
    bool roundCaps
) {
    if (!m_impl->initialized || color.a == 0u || radius <= 0.25f || strokeWidth <= 0.0f) return;
    keel::f32 a0 = startAngleRad;
    keel::f32 a1 = endAngleRad;
    if (a1 < a0) {
        keel::swap(a0, a1);
    }
    const keel::f32 span = a1 - a0;
    if (span < 1e-4f) return;

    const keel::f32 eff = m_impl->EffScale();
    const Vec2 cPx = m_impl->PxPt(center);
    const keel::f32 ra = radius * eff;
    const keel::f32 swPx = keel::max(1.0f, strokeWidth * eff);
    const keel::f32 outerR = ra + swPx * 0.5f + 1.0f;

    const bool fullRing = (span >= keel::kTauF - 1e-4f);
    const keel::f32 midAngle = 0.5f * (a0 + a1);
    const keel::f32 halfAp = fullRing ? keel::kPiF : (0.5f * span);
    const keel::f32 capMode = fullRing ? 2.0f : (roundCaps ? 1.0f : 0.0f);

    m_impl->PushQuad(QuadInstance{
        cPx.x - outerR, cPx.y - outerR, outerR * 2.0f, outerR * 2.0f,
        keel::cos(midAngle), keel::sin(midAngle), keel::cos(halfAp), keel::sin(halfAp),
        color.r / 255.0f, color.g / 255.0f, color.b / 255.0f, color.a / 255.0f,
        0.0f, 0.0f, 0.0f, 0.0f,
        ra, swPx, kModeArc, capMode
    }, 0u);
}

void GlEs3Canvas::DrawTriangle(
    Vec2 p1,
    Vec2 p2,
    Vec2 p3,
    Color fill,
    Color stroke,
    keel::f32 strokeWidth
) {
    if (!m_impl->initialized) return;
    if (fill.a > 0u) {
        m_impl->PushAaTrianglePx(m_impl->PxPt(p1), m_impl->PxPt(p2), m_impl->PxPt(p3), fill);
    }
    if (stroke.a > 0u && strokeWidth > 0.0f) {
        DrawLine(p1, p2, stroke, strokeWidth);
        DrawLine(p2, p3, stroke, strokeWidth);
        DrawLine(p3, p1, stroke, strokeWidth);
    }
}

void GlEs3Canvas::DrawTriangles(keel::ArrayRef<ColoredVertex2D> vertices) {
    if (!m_impl || !m_impl->initialized || vertices.size() < 3u) return;
    m_impl->PushTriVertices(vertices);
}

void GlEs3Canvas::DrawScene3D(const Scene3DPassDesc& scene) {
    if (!m_impl || !m_impl->initialized) return;
    if (scene.viewportRect.w <= 0.5f || scene.viewportRect.h <= 0.5f) return;
    if (scene.opaqueVertices.empty() && scene.lines.empty() && scene.translucentTris.empty()) return;

    if (!m_impl->Ensure3dResources()) {
        ICanvas::DrawScene3D(scene);
        return;
    }

    const Rect vpPx = m_impl->PxRect(scene.viewportRect);
    if (m_impl->IsClippedOut(vpPx)) return;
    const keel::f32 x0 = keel::floor(vpPx.x);
    const keel::f32 y0 = keel::floor(vpPx.y);
    const keel::u32 vpW = keel::as<keel::u32>(keel::max(1, keel::ceil_i32(vpPx.Right()) - keel::floor_i32(vpPx.x)));
    const keel::u32 vpH = keel::as<keel::u32>(keel::max(1, keel::ceil_i32(vpPx.Bottom()) - keel::floor_i32(vpPx.y)));
    if (vpW < 2u || vpH < 2u) return;

    if (!m_impl->Ensure3dFbos(vpW, vpH)) {
        ICanvas::DrawScene3D(scene);
        return;
    }

    // Flush pending 2D batches (back walls, grids) before compositing the 3D scene pass
    m_impl->FlushAll();

    auto& gl = m_impl->gl;
    const GLuint targetFbo = (m_impl->msaaFbo3d != 0u) ? m_impl->msaaFbo3d : m_impl->resolveFbo3d;
    gl.BindFramebuffer(kGlFramebuffer, targetFbo);
    gl.Viewport(0, 0, keel::as<GLsizei>(vpW), keel::as<GLsizei>(vpH));
    gl.Disable(kGlScissorTest);
    gl.Disable(kGlStencilTest);
    gl.Disable(kGlCullFace);
    gl.Enable(kGlDepthTest);
    gl.DepthFunc(kGlLequal);
    gl.DepthMask(kGlTrue);
    gl.ClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    gl.ClearDepthBuffer1();
    gl.Clear(kGlColorBufferBit | kGlDepthBufferBit);
    gl.Enable(kGlBlend);
    gl.BlendEquation(kGlFuncAdd);
    gl.BlendFuncSeparate(kGlSrcAlpha, kGlOneMinusSrcAlpha, kGlOne, kGlOneMinusSrcAlpha);

    const keel::f32 eff = m_impl->EffScale();
    const keel::f32 vpWf = keel::as<keel::f32>(vpW);
    const keel::f32 vpHf = keel::as<keel::f32>(vpH);

    // Pass 1: Opaque triangles (depth test + depth write)
    if (!scene.opaqueVertices.empty()) {
        const keel::usize vc = scene.opaqueVertices.size();
        m_impl->gpu3dVertScratch.resize(vc);
        for (keel::usize i = 0u; i < vc; ++i) {
            const Vertex3D& v = scene.opaqueVertices[i];
            const Vec2 lp = m_impl->PxPt(v.pos);
            m_impl->gpu3dVertScratch[i] = Tri3DGpu{
                lp.x - x0, lp.y - y0, v.depth,
                v.color.r, v.color.g, v.color.b, v.color.a
            };
        }

        gl.UseProgram(m_impl->tri3dProg);
        if (m_impl->tri3dLocViewport >= 0) {
            gl.Uniform2f(m_impl->tri3dLocViewport, vpWf, vpHf);
        }
        gl.BindVertexArray(m_impl->tri3dVao);
        m_impl->UploadOrphanedVbo(
            m_impl->tri3dVbo, m_impl->tri3dVboCap, 65536u,
            m_impl->gpu3dVertScratch.data(), vc * sizeof(Tri3DGpu)
        );
        if (!scene.opaqueIndices.empty() && gl.DrawElements) {
            const keel::usize ic = scene.opaqueIndices.size();
            const keel::usize iBytes = ic * sizeof(keel::u32);
            gl.BindBuffer(kGlElementArrayBuffer, m_impl->tri3dEbo);
            if (iBytes > m_impl->tri3dEboCap) {
                m_impl->tri3dEboCap = keel::max(iBytes, keel::max<keel::usize>(65536u, m_impl->tri3dEboCap * 2u));
            }
            gl.BufferData(kGlElementArrayBuffer, keel::as<GLsizeiptr>(m_impl->tri3dEboCap), nullptr, kGlStreamDraw);
            gl.BufferSubData(kGlElementArrayBuffer, 0, keel::as<GLsizeiptr>(iBytes), scene.opaqueIndices.data());
            gl.DrawElements(kGlTriangles, keel::as<GLsizei>(ic), kGlUnsignedInt, nullptr);
        } else {
            gl.DrawArrays(kGlTriangles, 0, keel::as<GLsizei>((vc / 3u) * 3u));
        }
    }

    // Pass 2: Depth-tested SDF anti-aliased 3D line segments (no depth write so crossings blend cleanly)
    if (!scene.lines.empty()) {
        const keel::usize lc = scene.lines.size();
        m_impl->gpu3dLineScratch.resize(lc);
        for (keel::usize i = 0u; i < lc; ++i) {
            const Line3D& ln = scene.lines[i];
            const Vec2 p0 = m_impl->PxPt(ln.p0);
            const Vec2 p1 = m_impl->PxPt(ln.p1);
            m_impl->gpu3dLineScratch[i] = Line3DGpu{
                p0.x - x0, p0.y - y0, ln.depth0, p1.x - x0,
                p1.y - y0, ln.depth1, keel::max(0.75f, ln.width * eff),
                PackColorRgba32(ln.color)
            };
        }

        gl.DepthMask(kGlFalse);
        gl.UseProgram(m_impl->line3dProg);
        if (m_impl->line3dLocViewport >= 0) {
            gl.Uniform2f(m_impl->line3dLocViewport, vpWf, vpHf);
        }
        gl.BindVertexArray(m_impl->line3dVao);
        m_impl->UploadOrphanedVbo(
            m_impl->line3dVbo, m_impl->line3dVboCap, 32768u,
            m_impl->gpu3dLineScratch.data(), lc * sizeof(Line3DGpu)
        );
        gl.DrawArraysInstanced(kGlTriangles, 0, 6, keel::as<GLsizei>(lc));
    }

    // Pass 3: Translucent pre-sorted triangles (depth test on, depth write off)
    if (!scene.translucentTris.empty()) {
        const keel::usize tc = (scene.translucentTris.size() / 3u) * 3u;
        m_impl->gpu3dVertScratch.resize(tc);
        for (keel::usize i = 0u; i < tc; ++i) {
            const Vertex3D& v = scene.translucentTris[i];
            const Vec2 lp = m_impl->PxPt(v.pos);
            m_impl->gpu3dVertScratch[i] = Tri3DGpu{
                lp.x - x0, lp.y - y0, v.depth,
                v.color.r, v.color.g, v.color.b, v.color.a
            };
        }
        gl.DepthMask(kGlFalse);
        gl.UseProgram(m_impl->tri3dProg);
        if (m_impl->tri3dLocViewport >= 0) {
            gl.Uniform2f(m_impl->tri3dLocViewport, vpWf, vpHf);
        }
        gl.BindVertexArray(m_impl->tri3dVao);
        m_impl->UploadOrphanedVbo(
            m_impl->tri3dVbo, m_impl->tri3dVboCap, 65536u,
            m_impl->gpu3dVertScratch.data(), tc * sizeof(Tri3DGpu)
        );
        gl.DrawArrays(kGlTriangles, 0, keel::as<GLsizei>(tc));
    }

    gl.DepthMask(kGlTrue);
    gl.Disable(kGlDepthTest);
    gl.BindVertexArray(0u);

    if (m_impl->msaaFbo3d != 0u) {
        gl.BindFramebuffer(kGlReadFramebuffer, m_impl->msaaFbo3d);
        gl.BindFramebuffer(kGlDrawFramebuffer, m_impl->resolveFbo3d);
        gl.BlitFramebuffer(
            0, 0, keel::as<GLint>(vpW), keel::as<GLint>(vpH),
            0, 0, keel::as<GLint>(vpW), keel::as<GLint>(vpH),
            kGlColorBufferBit, kGlNearest
        );
    }

    gl.BindFramebuffer(kGlFramebuffer, m_impl->CurrentDrawFbo());
    gl.Viewport(0, 0, keel::as<GLsizei>(m_impl->fbWidth), keel::as<GLsizei>(m_impl->fbHeight));
    m_impl->ApplyClip();
    if (m_impl->isDesktopGl && m_impl->msaaSamples > 1 && !m_impl->renderingToSceneFbo && m_impl->activeTargetFbo == 0u) {
        gl.Enable(kGlMultisample);
    }

    // Composite resolved 3D color texture onto current target FBO (premul un-multiply in shader)
    const keel::f32 uMax = vpWf / keel::max(1.0f, keel::as<keel::f32>(m_impl->fbo3dCapW));
    const keel::f32 vTop = vpHf / keel::max(1.0f, keel::as<keel::f32>(m_impl->fbo3dCapH));
    m_impl->PushQuad(QuadInstance{
        x0, y0, vpWf, vpHf,
        0.0f, vTop, uMax, 0.0f,
        1.0f, 1.0f, 1.0f, 1.0f,
        0.0f, 0.0f, 0.0f, 0.0f,
        0.0f, 0.0f, kModeTexture, kTexModePremul
    }, m_impl->colorTex3d);
    m_impl->FlushQuads();
    m_impl->used3dThisFrame = true;
    m_impl->last3dUsedFrame = m_impl->frameCounter;
}

bool GlEs3Canvas::IsCachedLayerValid(
    keel::u64 layerKey,
    keel::u64 stateHash,
    Vec2 logicalSize,
    keel::f32 scale
) const noexcept {
    if (!m_impl || !m_impl->initialized || !m_impl->fboSupported) return false;
    if (logicalSize.x <= 0.5f || logicalSize.y <= 0.5f) return false;
    const auto* entry = m_impl->layerCache.get(layerKey);
    if (!entry || !entry->valid || entry->tex == 0u || entry->stateHash != stateHash) return false;
    const keel::f32 s = (scale > 0.0f) ? scale : 1.0f;
    const keel::u32 pw = keel::as<keel::u32>(keel::max(1, keel::round_i32(logicalSize.x * s)));
    const keel::u32 ph = keel::as<keel::u32>(keel::max(1, keel::round_i32(logicalSize.y * s)));
    return entry->activeW == pw && entry->activeH == ph;
}

bool GlEs3Canvas::DrawCachedLayer(keel::u64 layerKey, keel::u64 stateHash, Rect destRect) {
    if (!m_impl || !m_impl->initialized || !m_impl->fboSupported) return false;
    if (destRect.w <= 0.5f || destRect.h <= 0.5f) return false;
    auto* entry = m_impl->layerCache.get(layerKey);
    if (!entry || !entry->valid || entry->tex == 0u || entry->stateHash != stateHash) return false;
    const keel::f32 eff = m_impl->EffScale();
    const keel::u32 pw = keel::as<keel::u32>(keel::max(1, keel::round_i32(destRect.w * eff)));
    const keel::u32 ph = keel::as<keel::u32>(keel::max(1, keel::round_i32(destRect.h * eff)));
    if (entry->activeW != pw || entry->activeH != ph) return false;

    entry->lastUsedFrame = m_impl->frameCounter;
    const Rect pr = m_impl->PxRect(destRect);
    const keel::f32 uMax = keel::as<keel::f32>(entry->activeW) / keel::max(1.0f, keel::as<keel::f32>(entry->capW));
    const keel::f32 vTop = keel::as<keel::f32>(entry->activeH) / keel::max(1.0f, keel::as<keel::f32>(entry->capH));
    m_impl->PushQuad(QuadInstance{
        pr.x, pr.y, pr.w, pr.h,
        0.0f, vTop, uMax, 0.0f,
        1.0f, 1.0f, 1.0f, 1.0f,
        0.0f, 0.0f, 0.0f, 0.0f,
        0.0f, 0.0f, kModeTexture, kTexModePremul
    }, entry->tex);
    return true;
}

bool GlEs3Canvas::IsCachedLayerValidScaled(
    keel::u64 layerKey,
    keel::u64 stateHash,
    keel::u32* outBakedPxW,
    keel::u32* outBakedPxH
) const noexcept {
    if (!m_impl || !m_impl->initialized || !m_impl->fboSupported) return false;
    const auto* entry = m_impl->layerCache.get(layerKey);
    if (!entry || !entry->valid || entry->tex == 0u || entry->stateHash != stateHash ||
        entry->activeW == 0u || entry->activeH == 0u) {
        return false;
    }
    if (outBakedPxW != nullptr) *outBakedPxW = entry->activeW;
    if (outBakedPxH != nullptr) *outBakedPxH = entry->activeH;
    return true;
}

bool GlEs3Canvas::DrawCachedLayerScaled(
    keel::u64 layerKey,
    keel::u64 stateHash,
    Rect destRect,
    keel::f32 maxScaleRatio
) {
    if (!m_impl || !m_impl->initialized || !m_impl->fboSupported) return false;
    if (destRect.w <= 0.5f || destRect.h <= 0.5f) return false;
    auto* entry = m_impl->layerCache.get(layerKey);
    if (!entry || !entry->valid || entry->tex == 0u || entry->stateHash != stateHash ||
        entry->activeW == 0u || entry->activeH == 0u) {
        return false;
    }
    const keel::f32 eff = m_impl->EffScale();
    const keel::u32 pw = keel::as<keel::u32>(keel::max(1, keel::round_i32(destRect.w * eff)));
    const keel::u32 ph = keel::as<keel::u32>(keel::max(1, keel::round_i32(destRect.h * eff)));
    if (maxScaleRatio > 1.0f) {
        const keel::f32 rx = keel::as<keel::f32>(pw) / keel::as<keel::f32>(entry->activeW);
        const keel::f32 ry = keel::as<keel::f32>(ph) / keel::as<keel::f32>(entry->activeH);
        const keel::f32 invMax = 1.0f / maxScaleRatio;
        if (rx > maxScaleRatio || rx < invMax || ry > maxScaleRatio || ry < invMax) {
            return false;
        }
    }

    entry->lastUsedFrame = m_impl->frameCounter;
    const Rect pr = m_impl->PxRect(destRect);
    const keel::f32 capW = keel::max(1.0f, keel::as<keel::f32>(entry->capW));
    const keel::f32 capH = keel::max(1.0f, keel::as<keel::f32>(entry->capH));
    const keel::f32 uMax = (pw != entry->activeW && entry->activeW < entry->capW && entry->activeW > 1u)
        ? ((keel::as<keel::f32>(entry->activeW) - 0.5f) / capW)
        : (keel::as<keel::f32>(entry->activeW) / capW);
    const keel::f32 vTop = (ph != entry->activeH && entry->activeH < entry->capH && entry->activeH > 1u)
        ? ((keel::as<keel::f32>(entry->activeH) - 0.5f) / capH)
        : (keel::as<keel::f32>(entry->activeH) / capH);
    m_impl->PushQuad(QuadInstance{
        pr.x, pr.y, pr.w, pr.h,
        0.0f, vTop, uMax, 0.0f,
        1.0f, 1.0f, 1.0f, 1.0f,
        0.0f, 0.0f, 0.0f, 0.0f,
        0.0f, 0.0f, kModeTexture, kTexModePremul
    }, entry->tex);
    return true;
}

bool GlEs3Canvas::BakeCachedLayer(keel::u64 layerKey, keel::u64 stateHash, Vec2 logicalSize, const DrawList& localCommands) {
    if (!m_impl || !m_impl->initialized || !m_impl->fboSupported) return false;
    if (logicalSize.x <= 0.5f || logicalSize.y <= 0.5f) return false;

    const keel::f32 eff = m_impl->EffScale();
    const keel::u32 pw = keel::as<keel::u32>(keel::max(1, keel::round_i32(logicalSize.x * eff)));
    const keel::u32 ph = keel::as<keel::u32>(keel::max(1, keel::round_i32(logicalSize.y * eff)));
    if (pw > 4096u || ph > 4096u) return false;

    // Flush outer pending batches before switching FBO target
    m_impl->FlushAll();

    auto* entry = m_impl->layerCache.get(layerKey);
    if (!entry) {
        const keel::u32 alignW = ((pw + 31u) & ~31u);
        const keel::u32 alignH = ((ph + 31u) & ~31u);
        m_impl->EvictLayersIfNeeded(keel::u64(alignW) * keel::u64(alignH) * 4u);
        m_impl->layerCache.put(layerKey, Impl::CachedGpuLayer{});
        entry = m_impl->layerCache.get(layerKey);
    }
    if (!entry) return false;

    const bool needAlloc = (entry->fbo == 0u || entry->tex == 0u || pw > entry->capW || ph > entry->capH);
    if (needAlloc) {
        m_impl->FreeLayerGpu(*entry);
        const keel::u32 capW = ((pw + 31u) & ~31u);
        const keel::u32 capH = ((ph + 31u) & ~31u);
        if (!m_impl->CreateColorFbo(entry->fbo, entry->tex, capW, capH, nullptr)) {
            m_impl->FreeLayerGpu(*entry);
            return false;
        }
        entry->capW = capW;
        entry->capH = capH;
    }

    // Save outer canvas state so baking is 100% isolated from caller transforms/clips/FBOs
    const keel::u32 savedFbW = m_impl->fbWidth;
    const keel::u32 savedFbH = m_impl->fbHeight;
    const keel::f32 savedScale = m_impl->scale;
    const keel::f32 savedXfScale = m_impl->xfScale;
    const Vec2 savedXfOffset = m_impl->xfOffset;
    auto savedTransforms = keel::move(m_impl->transformStack);
    auto savedClips = keel::move(m_impl->clipStack);
    auto savedRounded = keel::move(m_impl->roundedClipStack);
    auto savedRoundedTable = keel::move(m_impl->roundedClipTable);
    const bool savedSceneFbo = m_impl->renderingToSceneFbo;
    const GLuint savedTargetFbo = m_impl->activeTargetFbo;
    const auto savedScissor = m_impl->curScissor;
    const keel::u16 savedRoundedIdx = m_impl->curRoundedClipIdx;

    auto& gl = m_impl->gl;
    m_impl->fbWidth = pw;
    m_impl->fbHeight = ph;
    m_impl->scale = eff;
    m_impl->xfScale = 1.0f;
    m_impl->xfOffset = {0.0f, 0.0f};
    m_impl->transformStack.clear();
    m_impl->clipStack.clear();
    m_impl->roundedClipStack.clear();
    m_impl->roundedClipTable.clear();
    m_impl->roundedClipTable.push_back(Impl::RoundedClipSnapshot{});
    m_impl->curRoundedClipIdx = 0u;
    m_impl->renderingToSceneFbo = false;
    m_impl->activeTargetFbo = entry->fbo;
    m_impl->RefreshClipState();

    gl.BindFramebuffer(kGlFramebuffer, entry->fbo);
    gl.Viewport(0, 0, keel::as<GLsizei>(pw), keel::as<GLsizei>(ph));
    gl.Disable(kGlScissorTest);
    gl.Disable(kGlDepthTest);
    gl.Disable(kGlStencilTest);
    gl.ClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    gl.Clear(kGlColorBufferBit);
    gl.Enable(kGlBlend);
    gl.BlendEquation(kGlFuncAdd);
    gl.BlendFuncSeparate(kGlSrcAlpha, kGlOneMinusSrcAlpha, kGlOne, kGlOneMinusSrcAlpha);

    localCommands.Replay(*this);
    m_impl->FlushAll();

    // Restore outer canvas state
    m_impl->fbWidth = savedFbW;
    m_impl->fbHeight = savedFbH;
    m_impl->scale = savedScale;
    m_impl->xfScale = savedXfScale;
    m_impl->xfOffset = savedXfOffset;
    m_impl->transformStack = keel::move(savedTransforms);
    m_impl->clipStack = keel::move(savedClips);
    m_impl->roundedClipStack = keel::move(savedRounded);
    m_impl->roundedClipTable = keel::move(savedRoundedTable);
    m_impl->curRoundedClipIdx = savedRoundedIdx;
    m_impl->renderingToSceneFbo = savedSceneFbo;
    m_impl->activeTargetFbo = savedTargetFbo;
    m_impl->curScissor = savedScissor;
    m_impl->RefreshClipState();

    gl.BindFramebuffer(kGlFramebuffer, m_impl->CurrentDrawFbo());
    gl.Viewport(0, 0, keel::as<GLsizei>(savedFbW), keel::as<GLsizei>(savedFbH));
    m_impl->ApplyClip();
    gl.Enable(kGlBlend);
    gl.BlendEquation(kGlFuncAdd);
    gl.BlendFuncSeparate(kGlSrcAlpha, kGlOneMinusSrcAlpha, kGlOne, kGlOneMinusSrcAlpha);

    entry->activeW = pw;
    entry->activeH = ph;
    entry->stateHash = stateHash;
    entry->lastUsedFrame = m_impl->frameCounter;
    entry->valid = true;
    return true;
}

void GlEs3Canvas::InvalidateCachedLayer(keel::u64 layerKey) noexcept {
    if (!m_impl) return;
    if (auto* entry = m_impl->layerCache.get(layerKey)) {
        m_impl->FreeLayerGpu(*entry);
        m_impl->layerCache.remove(layerKey);
    }
}

void GlEs3Canvas::DrawPath(const VectorPath& path, const PathPaint& paint) {
    if (!m_impl->initialized || path.Empty()) return;

    const bool doFill = paint.renderFill && paint.fillColor.a > 0u;
    const bool doStroke = paint.renderStroke && paint.strokeColor.a > 0u && paint.strokeWidthPx > 0.0f;
    if (!doFill && !doStroke) return;

    struct Subpath {
        keel::Array<Vec2> pts;
        bool closed{false};
    };

    keel::Array<Subpath> subpaths;
    Subpath cur{};

    auto commitSubpath = [&]() {
        if (cur.pts.size() >= 2u) {
            subpaths.push_back(keel::move(cur));
        }
        cur = Subpath{};
    };

    keel::usize ptIdx = 0u;
    const keel::usize numPts = path.points.size();
    for (PathVerb verb : path.verbs) {
        switch (verb) {
            case PathVerb::MoveTo:
                commitSubpath();
                if (ptIdx < numPts) {
                    cur.pts.push_back(path.points[ptIdx++]);
                }
                break;
            case PathVerb::LineTo:
                if (ptIdx < numPts) {
                    cur.pts.push_back(path.points[ptIdx++]);
                }
                break;
            case PathVerb::CubicTo:
                if (ptIdx + 2u < numPts && !cur.pts.empty()) {
                    const Vec2 p0 = cur.pts.back();
                    const Vec2 c1 = path.points[ptIdx];
                    const Vec2 c2 = path.points[ptIdx + 1u];
                    const Vec2 p3 = path.points[ptIdx + 2u];
                    ptIdx += 3u;
                    FlattenCubicBezier(p0, c1, c2, p3, cur.pts);
                } else {
                    ptIdx = keel::min(ptIdx + 3u, numPts);
                }
                break;
            case PathVerb::Close:
                cur.closed = true;
                commitSubpath();
                break;
        }
    }
    commitSubpath();
    if (subpaths.empty()) return;

    // 1. Fill pass (all subpaths before strokes)
    if (doFill) {
        keel::Array<keel::Array<Vec2>> fillPolys;
        fillPolys.reserve(subpaths.size());
        keel::f32 minX = 1e30f;
        keel::f32 minY = 1e30f;
        keel::f32 maxX = -1e30f;
        keel::f32 maxY = -1e30f;

        for (const Subpath& sp : subpaths) {
            if (sp.pts.size() < 3u) continue;
            keel::Array<Vec2> poly;
            poly.reserve(sp.pts.size());
            for (const Vec2& p : sp.pts) {
                const Vec2 px = m_impl->PxPt(p);
                if (poly.empty() ||
                    keel::abs(poly.back().x - px.x) > 1e-3f ||
                    keel::abs(poly.back().y - px.y) > 1e-3f) {
                    poly.push_back(px);
                }
            }
            if (poly.size() >= 3u &&
                keel::abs(poly.front().x - poly.back().x) <= 1e-3f &&
                keel::abs(poly.front().y - poly.back().y) <= 1e-3f) {
                poly.pop_back();
            }
            if (poly.size() >= 3u) {
                for (const Vec2& v : poly) {
                    minX = keel::min(minX, v.x);
                    minY = keel::min(minY, v.y);
                    maxX = keel::max(maxX, v.x);
                    maxY = keel::max(maxY, v.y);
                }
                fillPolys.push_back(keel::move(poly));
            }
        }

        if (!fillPolys.empty()) {
            const bool useStencil = m_impl->HasStencilOps() &&
                (paint.fillRule == FillRule::EvenOdd || fillPolys.size() > 1u);

            if (fillPolys.size() == 1u && fillPolys[0].size() == 3u) {
                const auto& tri = fillPolys[0];
                m_impl->PushAaTrianglePx(tri[0], tri[1], tri[2], paint.fillColor);
            } else if (useStencil) {
                // GPU Stencil-then-Cover: handles EvenOdd holes, nested rings, self-intersections, and MSAA
                m_impl->FlushAll();
                auto& gl = m_impl->gl;
                gl.Enable(kGlStencilTest);
                gl.ColorMask(kGlFalse, kGlFalse, kGlFalse, kGlFalse);
                gl.StencilMask(0xFFu);
                gl.StencilFunc(kGlAlways, 0, 0xFFu);
                if (paint.fillRule == FillRule::EvenOdd || !gl.StencilOpSeparate) {
                    gl.StencilOp(kGlKeep, kGlKeep, kGlInvert);
                } else {
                    gl.StencilOpSeparate(kGlFront, kGlKeep, kGlKeep, kGlIncrWrap);
                    gl.StencilOpSeparate(kGlBack, kGlKeep, kGlKeep, kGlDecrWrap);
                }

                const Color maskCol(255u, 255u, 255u, 255u);
                for (const auto& poly : fillPolys) {
                    const Vec2& anchor = poly[0];
                    for (keel::usize i = 1u; i + 1u < poly.size(); ++i) {
                        m_impl->PushTri(anchor, poly[i], poly[i + 1u], maskCol);
                    }
                }
                m_impl->FlushTris();

                // Cover bounding box & simultaneously reset touched stencil pixels back to 0
                gl.ColorMask(kGlTrue, kGlTrue, kGlTrue, kGlTrue);
                gl.StencilFunc(kGlNotEqual, 0, 0xFFu);
                gl.StencilOp(kGlZero, kGlZero, kGlZero);

                const Vec2 tl{minX - 1.0f, minY - 1.0f};
                const Vec2 tr{maxX + 1.0f, minY - 1.0f};
                const Vec2 br{maxX + 1.0f, maxY + 1.0f};
                const Vec2 bl{minX - 1.0f, maxY + 1.0f};
                m_impl->PushTri(tl, tr, br, paint.fillColor);
                m_impl->PushTri(tl, br, bl, paint.fillColor);
                m_impl->FlushTris();
                gl.Disable(kGlStencilTest);
            } else {
                // Fast batched ear-clipping for single-contour NonZero polygons (zero stencil flush)
                for (const auto& poly : fillPolys) {
                    keel::f64 area2 = 0.0;
                    for (keel::usize i = 0; i < poly.size(); ++i) {
                        const Vec2& p0 = poly[i];
                        const Vec2& p1 = poly[(i + 1u) % poly.size()];
                        area2 += keel::as<keel::f64>(p0.x) * p1.y - keel::as<keel::f64>(p1.x) * p0.y;
                    }
                    const keel::f32 winding = (area2 >= 0.0) ? 1.0f : -1.0f;

                    keel::Array<keel::usize> idx;
                    idx.reserve(poly.size());
                    for (keel::usize i = 0; i < poly.size(); ++i) idx.push_back(i);

                    keel::usize guard = poly.size() * poly.size();
                    while (idx.size() > 3u && guard-- > 0u) {
                        bool clipped = false;
                        const keel::usize n = idx.size();
                        for (keel::usize i = 0; i < n; ++i) {
                            const Vec2& a = poly[idx[(i + n - 1u) % n]];
                            const Vec2& b = poly[idx[i]];
                            const Vec2& c = poly[idx[(i + 1u) % n]];
                            if (Cross2D(a, b, c) * winding <= 1e-5f) continue;

                            bool containsAny = false;
                            for (keel::usize j = 0; j < n; ++j) {
                                if (j == i || j == (i + n - 1u) % n || j == (i + 1u) % n) continue;
                                if (PointInTri(poly[idx[j]], a, b, c)) {
                                    containsAny = true;
                                    break;
                                }
                            }
                            if (!containsAny) {
                                m_impl->PushTri(a, b, c, paint.fillColor);
                                for (keel::usize k = i + 1u; k < n; ++k) {
                                    idx[k - 1u] = idx[k];
                                }
                                idx.pop_back();
                                clipped = true;
                                break;
                            }
                        }
                        if (!clipped) break;
                    }
                    if (idx.size() == 3u) {
                        m_impl->PushTri(poly[idx[0]], poly[idx[1]], poly[idx[2]], paint.fillColor);
                    }
                }
            }
        }
    }

    // 2. Stroke pass (anti-aliased solid or dashed line capsules on top of fill)
    if (doStroke) {
        for (const Subpath& sp : subpaths) {
            const keel::usize segCount = sp.closed ? sp.pts.size() : (sp.pts.size() - 1u);
            if (paint.dashed && paint.dashOnPx > 0.0f && paint.dashOffPx > 0.0f) {
                const keel::f32 dashOn = paint.dashOnPx;
                const keel::f32 period = dashOn + paint.dashOffPx;
                keel::f32 phase = 0.0f;
                for (keel::usize i = 0; i < segCount; ++i) {
                    const Vec2 a = sp.pts[i];
                    const Vec2 b = sp.pts[(i + 1u) % sp.pts.size()];
                    const keel::f32 dx = b.x - a.x;
                    const keel::f32 dy = b.y - a.y;
                    const keel::f32 segLen = keel::hypot(dx, dy);
                    if (segLen <= 1e-4f) continue;
                    const keel::f32 invLen = 1.0f / segLen;
                    const keel::f32 ux = dx * invLen;
                    const keel::f32 uy = dy * invLen;
                    keel::f32 dist = 0.0f;
                    while (dist < segLen - 1e-4f) {
                        const keel::f32 remain = segLen - dist;
                        if (phase < dashOn) {
                            const keel::f32 step = keel::min(remain, dashOn - phase);
                            DrawLine(
                                Vec2{a.x + ux * dist, a.y + uy * dist},
                                Vec2{a.x + ux * (dist + step), a.y + uy * (dist + step)},
                                paint.strokeColor,
                                paint.strokeWidthPx
                            );
                            dist += step;
                            phase += step;
                        } else {
                            const keel::f32 step = keel::min(remain, period - phase);
                            dist += step;
                            phase += step;
                        }
                        if (phase >= period - 1e-4f) {
                            phase = 0.0f;
                        }
                    }
                }
            } else {
                for (keel::usize i = 0; i < segCount; ++i) {
                    DrawLine(sp.pts[i], sp.pts[(i + 1u) % sp.pts.size()], paint.strokeColor, paint.strokeWidthPx);
                }
            }
        }
    }
}

Vec2 GlEs3Canvas::GetImageSize(keel::StringRef source) {
    if (!m_impl) return {0.0f, 0.0f};
    const auto* img = m_impl->ResolveImage(source, /*requireTexture=*/false);
    if (!img || !img->valid) return {0.0f, 0.0f};
    return {keel::as<keel::f32>(img->width), keel::as<keel::f32>(img->height)};
}

bool GlEs3Canvas::DrawImage(
    keel::StringRef source,
    Rect destRect,
    keel::f32 cornerRadius,
    keel::u8 opacity
) {
    if (!m_impl || !m_impl->initialized || source.empty() || opacity == 0u ||
        destRect.w <= 0.0f || destRect.h <= 0.0f) {
        return false;
    }

    auto* img = m_impl->ResolveImage(source, /*requireTexture=*/true);
    if (!img || !img->valid || img->texId == 0u) {
        return false;
    }
    img->lastUsedFrame = m_impl->frameCounter;

    const keel::f32 eff = m_impl->EffScale();
    const Rect pr = m_impl->PxRect(destRect);
    m_impl->PushQuad(QuadInstance{
        pr.x, pr.y, pr.w, pr.h,
        0.0f, 0.0f, 1.0f, 1.0f,
        1.0f, 1.0f, 1.0f, opacity / 255.0f,
        0.0f, 0.0f, 0.0f, 0.0f,
        keel::max(0.0f, cornerRadius * eff), 0.0f, kModeTexture, kTexModePremul
    }, img->texId);
    return true;
}

bool GlEs3Canvas::DrawImageMask(
    keel::StringRef source,
    Rect destRect,
    Color tint,
    keel::f32 cornerRadius
) {
    if (!m_impl || !m_impl->initialized || source.empty() || tint.a == 0u ||
        destRect.w <= 0.0f || destRect.h <= 0.0f) {
        return false;
    }

    auto* img = m_impl->ResolveImage(source, /*requireTexture=*/true);
    if (!img || !img->valid || img->texId == 0u) {
        return false;
    }
    img->lastUsedFrame = m_impl->frameCounter;

    const keel::f32 eff = m_impl->EffScale();
    const Rect pr = m_impl->PxRect(destRect);
    m_impl->PushQuad(QuadInstance{
        pr.x, pr.y, pr.w, pr.h,
        0.0f, 0.0f, 1.0f, 1.0f,
        tint.r / 255.0f, tint.g / 255.0f, tint.b / 255.0f, tint.a / 255.0f,
        0.0f, 0.0f, 0.0f, 0.0f,
        keel::max(0.0f, cornerRadius * eff), 0.0f, kModeTexture, kTexModeMask
    }, img->texId);
    return true;
}

bool GlEs3Canvas::DrawPixels(
    PixelRef pixels,
    Rect destRect,
    keel::f32 cornerRadius,
    keel::u8 opacity
) {
    if (!m_impl->initialized || pixels.Empty() || opacity == 0u ||
        destRect.w <= 0.0f || destRect.h <= 0.0f) {
        return false;
    }

    // Flush pending quads before modifying the shared transient texture
    m_impl->FlushAll();

    auto& gl = m_impl->gl;
    const keel::u32 w = pixels.Width();
    const keel::u32 h = pixels.Height();

    keel::Array<keel::u32> packed;
    const keel::u32* uploadPtr = pixels.Data();
    if (pixels.RowStride() != w) {
        packed.resize(keel::as<keel::usize>(w) * h);
        for (keel::u32 y = 0; y < h; ++y) {
            const auto row = pixels.Row(y);
            keel::mem_copy(packed.data() + keel::as<keel::usize>(y) * w, row.data(), keel::as<keel::usize>(w) * sizeof(keel::u32));
        }
        uploadPtr = packed.data();
    }

    gl.BindTexture(kGlTexture2D, m_impl->transientPixelsTex);
    gl.PixelStorei(kGlUnpackAlignment, 4);
    if (w != m_impl->transientTexW || h != m_impl->transientTexH) {
        m_impl->transientTexW = w;
        m_impl->transientTexH = h;
        gl.TexImage2D(
            kGlTexture2D,
            0,
            keel::as<GLint>(kGlRgba8),
            keel::as<GLsizei>(w),
            keel::as<GLsizei>(h),
            0,
            kGlRgba,
            kGlUnsignedByte,
            uploadPtr
        );
    } else {
        gl.TexSubImage2D(
            kGlTexture2D,
            0,
            0,
            0,
            keel::as<GLsizei>(w),
            keel::as<GLsizei>(h),
            kGlRgba,
            kGlUnsignedByte,
            uploadPtr
        );
    }

    const keel::f32 eff = m_impl->EffScale();
    const Rect pr = m_impl->PxRect(destRect);
    m_impl->PushQuad(QuadInstance{
        pr.x, pr.y, pr.w, pr.h,
        0.0f, 0.0f, 1.0f, 1.0f,
        1.0f, 1.0f, 1.0f, opacity / 255.0f,
        0.0f, 0.0f, 0.0f, 0.0f,
        keel::max(0.0f, cornerRadius * eff), 0.0f, kModeTexture, kTexModeStraight
    }, m_impl->transientPixelsTex);
    m_impl->FlushQuads();
    return true;
}

void GlEs3Canvas::DrawTexture(
    keel::u64 textureId,
    Rect destRect,
    keel::Optional<Rect> /*srcRect*/,
    Color tint
) {
    if (!m_impl->initialized || textureId == 0u || tint.a == 0u ||
        destRect.w <= 0.0f || destRect.h <= 0.0f) {
        return;
    }
    const Rect pr = m_impl->PxRect(destRect);
    m_impl->PushQuad(QuadInstance{
        pr.x, pr.y, pr.w, pr.h,
        0.0f, 0.0f, 1.0f, 1.0f,
        tint.r / 255.0f, tint.g / 255.0f, tint.b / 255.0f, tint.a / 255.0f,
        0.0f, 0.0f, 0.0f, 0.0f,
        0.0f, 0.0f, kModeTexture, kTexModeStraight
    }, keel::as<GLuint>(textureId));
}

void GlEs3Canvas::SetGpuShadersEnabled(bool enabled) noexcept {
    if (m_impl) {
        m_impl->gpuShadersEnabled = enabled;
    }
}

bool GlEs3Canvas::SupportsGpuShaders() const noexcept {
    return m_impl && m_impl->initialized && m_impl->gpuShadersEnabled;
}

bool GlEs3Canvas::HasActiveGpuPasses() const noexcept {
    return m_impl && m_impl->activeGpuPassesThisFrame > 0u;
}

bool GlEs3Canvas::DrawGpuShaderPass(const GpuShaderPassDesc& pass, bool /*punchHole*/) {
    if (!m_impl || !m_impl->initialized || !m_impl->gpuShadersEnabled) {
        return false;
    }
    if (pass.shader.shaderId.empty() || pass.shader.glslEs2.empty() ||
        pass.dataField.empty() || pass.plotRect.w <= 0.0f || pass.plotRect.h <= 0.0f) {
        return false;
    }

    const keel::u32 texH = keel::as<keel::u32>(pass.dataField.extent(0));
    const keel::u32 texW = keel::as<keel::u32>(pass.dataField.extent(1));
    if (texW == 0u || texH == 0u) {
        return false;
    }

    const Rect plotPx = m_impl->PxRect(pass.plotRect);
    const Rect clipPx = m_impl->clipStack.empty()
        ? plotPx
        : plotPx.Intersect(m_impl->clipStack.back());
    if (clipPx.w <= 0.5f || clipPx.h <= 0.5f) {
        return true; // Clipped completely out of view
    }

    const auto* prog = m_impl->ResolvePassProgram(pass.shader.shaderId, pass.shader.glslEs2);
    if (!prog || prog->failed || prog->program == 0u) {
        return false;
    }

    // Flush pending UI geometry so this GPU shader renders inline in exact Z-order
    m_impl->FlushAll();

    auto& gl = m_impl->gl;
    auto* wt = m_impl->gpuWidgetTex.get(pass.widgetId);
    if (!wt) {
        Impl::WidgetGpuTextures fresh{};
        m_impl->gpuWidgetTex.put(pass.widgetId, fresh);
        wt = m_impl->gpuWidgetTex.get(pass.widgetId);
    }
    if (!wt) {
        return false;
    }
    wt->lastUsedFrame = m_impl->frameCounter;

    const keel::f32 invNormScale = 1.0f / keel::max(1e-6f, pass.dataNormScale);
    const bool needFullUpload = (wt->dataTex == 0u || wt->texW != texW || wt->texH != texH ||
                                 wt->fullGen != pass.fullGeneration);
    if (needFullUpload) {
        if (wt->dataTex == 0u) {
            gl.GenTextures(1, &wt->dataTex);
        }
        gl.ActiveTexture(kGlTexture0);
        gl.BindTexture(kGlTexture2D, wt->dataTex);
        gl.TexParameteri(kGlTexture2D, kGlTextureMinFilter, keel::as<GLint>(kGlNearest));
        gl.TexParameteri(kGlTexture2D, kGlTextureMagFilter, keel::as<GLint>(kGlNearest));
        gl.TexParameteri(kGlTexture2D, kGlTextureWrapS, keel::as<GLint>(kGlClampToEdge));
        gl.TexParameteri(kGlTexture2D, kGlTextureWrapT, keel::as<GLint>(kGlClampToEdge));
        gl.PixelStorei(kGlUnpackAlignment, 4);

        const keel::usize count = keel::as<keel::usize>(texW) * texH;
        m_impl->gpuRgbaScratch.resize(count);
        const keel::f32* src = pass.dataField.data();
        for (keel::usize i = 0u; i < count; ++i) {
            m_impl->gpuRgbaScratch[i] = PackRG16Norm((src[i] - pass.dataNormOffset) * invNormScale);
        }

        if (wt->texW != texW || wt->texH != texH) {
            wt->texW = texW;
            wt->texH = texH;
            gl.TexImage2D(
                kGlTexture2D,
                0,
                keel::as<GLint>(kGlRgba8),
                keel::as<GLsizei>(texW),
                keel::as<GLsizei>(texH),
                0,
                kGlRgba,
                kGlUnsignedByte,
                m_impl->gpuRgbaScratch.data()
            );
        } else {
            gl.TexSubImage2D(
                kGlTexture2D,
                0,
                0,
                0,
                keel::as<GLsizei>(texW),
                keel::as<GLsizei>(texH),
                kGlRgba,
                kGlUnsignedByte,
                m_impl->gpuRgbaScratch.data()
            );
        }
        wt->fullGen = pass.fullGeneration;
        wt->sliceGen = pass.sliceGeneration;
    } else if (pass.sliceGeneration != 0u && wt->sliceGen != pass.sliceGeneration && pass.headRow < texH) {
        // O(1) ring-buffer row update (Waterfall / live spectrogram)
        m_impl->gpuRgbaScratch.resize(texW);
        const keel::f32* rowSrc = pass.dataField.data() + keel::as<keel::usize>(pass.headRow) * texW;
        for (keel::u32 x = 0u; x < texW; ++x) {
            m_impl->gpuRgbaScratch[x] = PackRG16Norm((rowSrc[x] - pass.dataNormOffset) * invNormScale);
        }
        gl.ActiveTexture(kGlTexture0);
        gl.BindTexture(kGlTexture2D, wt->dataTex);
        gl.PixelStorei(kGlUnpackAlignment, 4);
        gl.TexSubImage2D(
            kGlTexture2D,
            0,
            0,
            keel::as<GLint>(pass.headRow),
            keel::as<GLsizei>(texW),
            1,
            kGlRgba,
            kGlUnsignedByte,
            m_impl->gpuRgbaScratch.data()
        );
        wt->sliceGen = pass.sliceGeneration;
    }

    if (pass.lutAbgr256.size() >= 256u) {
        if (!wt->lutUploaded || wt->lutId != pass.colormapId || wt->lutTex == 0u) {
            if (wt->lutTex == 0u) {
                gl.GenTextures(1, &wt->lutTex);
            }
            gl.ActiveTexture(kGlTexture1);
            gl.BindTexture(kGlTexture2D, wt->lutTex);
            gl.TexParameteri(kGlTexture2D, kGlTextureMinFilter, keel::as<GLint>(kGlLinear));
            gl.TexParameteri(kGlTexture2D, kGlTextureMagFilter, keel::as<GLint>(kGlLinear));
            gl.TexParameteri(kGlTexture2D, kGlTextureWrapS, keel::as<GLint>(kGlClampToEdge));
            gl.TexParameteri(kGlTexture2D, kGlTextureWrapT, keel::as<GLint>(kGlClampToEdge));
            gl.PixelStorei(kGlUnpackAlignment, 4);
            gl.TexImage2D(
                kGlTexture2D,
                0,
                keel::as<GLint>(kGlRgba8),
                256,
                1,
                0,
                kGlRgba,
                kGlUnsignedByte,
                pass.lutAbgr256.data()
            );
            wt->lutId = pass.colormapId;
            wt->lutUploaded = true;
        }
    }

    // Apply clip scissor for this GPU pass
    const GLint scX0 = keel::max(0, keel::floor_i32(clipPx.x));
    const GLint scY0Top = keel::max(0, keel::floor_i32(clipPx.y));
    const GLint scX1 = keel::min(keel::as<GLint>(m_impl->fbWidth), keel::ceil_i32(clipPx.Right()));
    const GLint scY1Top = keel::min(keel::as<GLint>(m_impl->fbHeight), keel::ceil_i32(clipPx.Bottom()));
    const GLsizei scW = keel::max(0, scX1 - scX0);
    const GLsizei scH = keel::max(0, scY1Top - scY0Top);
    const GLint scGlY = keel::as<GLint>(m_impl->fbHeight) - scY1Top;

    gl.Enable(kGlScissorTest);
    gl.Scissor(scX0, keel::max(0, scGlY), scW, scH);

    gl.UseProgram(prog->program);
    if (prog->locViewport >= 0) {
        gl.Uniform2f(prog->locViewport, keel::as<keel::f32>(m_impl->fbWidth), keel::as<keel::f32>(m_impl->fbHeight));
    }
    if (prog->locPlotRect >= 0) {
        gl.Uniform4f(prog->locPlotRect, plotPx.x, plotPx.y, plotPx.w, plotPx.h);
    }
    if (prog->locGridDims >= 0) {
        gl.Uniform2f(prog->locGridDims, keel::as<keel::f32>(texW), keel::as<keel::f32>(texH));
    }
    if (prog->locBgColor >= 0) {
        gl.Uniform3f(
            prog->locBgColor,
            pass.bgColor.r / 255.0f,
            pass.bgColor.g / 255.0f,
            pass.bgColor.b / 255.0f
        );
    }
    if (prog->locParams >= 0) {
        gl.Uniform4fv(prog->locParams, 8, &pass.params[0].x);
    }

    gl.ActiveTexture(kGlTexture0);
    gl.BindTexture(kGlTexture2D, wt->dataTex);
    if (prog->locDataTex >= 0) {
        gl.Uniform1i(prog->locDataTex, 0);
    }

    gl.ActiveTexture(kGlTexture1);
    gl.BindTexture(kGlTexture2D, wt->lutTex ? wt->lutTex : m_impl->whiteTex);
    if (prog->locLutTex >= 0) {
        gl.Uniform1i(prog->locLutTex, 1);
    }

    gl.BindVertexArray(m_impl->passQuadVao);
    gl.DrawArrays(kGlTriangles, 0, 6);

    // Restore canvas GL state
    gl.BindVertexArray(0);
    gl.ActiveTexture(kGlTexture1);
    gl.BindTexture(kGlTexture2D, 0);
    gl.ActiveTexture(kGlTexture0);
    gl.BindTexture(kGlTexture2D, 0);
    m_impl->ApplyClip();
    m_impl->MarkBackdropDirty(clipPx);

    ++m_impl->activeGpuPassesThisFrame;
    return true;
}

void GlEs3Canvas::TrimCaches() noexcept {
    if (!m_impl) return;
#if GUIKIT_HAS_TEXT_RASTERIZER
    m_impl->ft.TrimCaches();
    m_impl->lcdUploadScratch = {};
#endif
    m_impl->gpuRgbaScratch = {};
    if (m_impl->frameQuads.empty() && m_impl->frameQuads.capacity() > 4096u) {
        m_impl->frameQuads = {};
    }
    if (m_impl->frameTris.empty() && m_impl->frameTris.capacity() > 8192u) {
        m_impl->frameTris = {};
    }
    if (m_impl->frameGlass.empty() && m_impl->frameGlass.capacity() > 256u) {
        m_impl->frameGlass = {};
    }
    if (m_impl->frameGrads.empty() && m_impl->frameGrads.capacity() > 256u) {
        m_impl->frameGrads = {};
    }
    if (m_impl->drawBatches.empty() && m_impl->drawBatches.capacity() > 512u) {
        m_impl->drawBatches = {};
    }
    if (m_impl->initialized && !m_impl->usedGlassPrevFrame && !m_impl->usedGlassThisFrame &&
        m_impl->sceneFbo != 0u) {
        m_impl->ReleaseGlassFbos();
    }
    if (m_impl->initialized && m_impl->resolveFbo3d != 0u && !m_impl->used3dThisFrame &&
        m_impl->last3dUsedFrame + 2u < m_impl->frameCounter) {
        m_impl->Release3dFbos();
    }
    if (m_impl->initialized && !m_impl->layerCache.empty()) {
        keel::SmallArray<keel::u64, Impl::kMaxCachedLayers> staleLayers;
        for (const auto& [lk, lv] : m_impl->layerCache) {
            if (lv.lastUsedFrame + Impl::kCachedLayerIdleFrames < m_impl->frameCounter) {
                if (staleLayers.size() < staleLayers.capacity()) {
                    staleLayers.push_back(lk);
                }
            }
        }
        for (keel::u64 lk : staleLayers) {
            if (auto* victim = m_impl->layerCache.get(lk)) {
                m_impl->FreeLayerGpu(*victim);
            }
            m_impl->layerCache.remove(lk);
        }
    }

    // Evict GPU shader textures for widgets that are no longer active on screen
    if (m_impl->initialized && !m_impl->gpuWidgetTex.empty()) {
        keel::SmallArray<keel::u64, 16> staleWidgets;
        for (auto [wid, wt] : m_impl->gpuWidgetTex) {
            if (wt.lastUsedFrame + 2u < m_impl->frameCounter) {
                if (wt.dataTex != 0u && m_impl->gl.DeleteTextures) {
                    m_impl->gl.DeleteTextures(1, &wt.dataTex);
                    wt.dataTex = 0u;
                }
                if (wt.lutTex != 0u && m_impl->gl.DeleteTextures) {
                    m_impl->gl.DeleteTextures(1, &wt.lutTex);
                    wt.lutTex = 0u;
                }
                if (staleWidgets.size() < staleWidgets.capacity()) {
                    staleWidgets.push_back(wid);
                }
            }
        }
        for (keel::u64 wid : staleWidgets) {
            m_impl->gpuWidgetTex.remove(wid);
        }
    }

    // Evict stale image textures when image cache grows beyond lightweight working set
    if (m_impl->initialized && m_impl->imageCache.size() > 16u) {
        keel::Array<keel::String> staleImages;
        for (auto [key, img] : m_impl->imageCache) {
            if (img.lastUsedFrame + 8u < m_impl->frameCounter) {
                if (img.texId != 0u && m_impl->gl.DeleteTextures) {
                    m_impl->gl.DeleteTextures(1, &img.texId);
                    img.texId = 0u;
                }
                staleImages.push_back(key.clone());
            }
        }
        for (const auto& key : staleImages) {
            m_impl->imageCache.remove(key);
        }
    }
}

keel::Optional<keel::f32> GlEs3Canvas::GetLastGpuFrameTimeMs() const noexcept {
    if (m_impl && m_impl->hasLastGpuFrameTime) {
        return m_impl->lastGpuFrameTimeMs;
    }
    return keel::kNullOpt;
}

keel::StringRef GlEs3Canvas::GetTextEngineName() const noexcept {
#if defined(GUIKIT_HAS_FREETYPE) && GUIKIT_HAS_FREETYPE
    return "FreeType (GPU Atlas + LCD)";
#elif GUIKIT_HAS_TEXT_RASTERIZER
    return "keel::font (GPU Atlas + LCD)";
#else
    return "None";
#endif
}

bool GlEs3Canvas::SupportsFontHinting() const noexcept {
#if GUIKIT_HAS_TEXT_RASTERIZER
    return true;
#else
    return false;
#endif
}

void GlEs3Canvas::SetTextRenderSettings(const TextRenderSettings& settings) noexcept {
    if (!m_impl) return;
    const bool hintingChanged = (m_impl->textSettings.hinting != settings.hinting);
    m_impl->textSettings = settings;
#if GUIKIT_HAS_TEXT_RASTERIZER
    if (hintingChanged && m_impl->initialized) {
        m_impl->ResetAtlas();
    }
#else
    keel::unused(hintingChanged);
#endif
}

const TextRenderSettings& GlEs3Canvas::GetTextRenderSettings() const noexcept {
    return m_impl->textSettings;
}

} // namespace guikit::native
