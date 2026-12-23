#pragma once

#include "guikit/backend/i_platform_window.hpp"
#include "keel/core.h"
#if defined(__EMSCRIPTEN__)
#include <GLES3/gl3.h>
#else
#include "keel/dynlib.h"
#endif

namespace guikit::native::detail {

using GLenum = keel::u32;
using GLbitfield = keel::u32;
using GLuint = keel::u32;
using GLint = keel::i32;
using GLsizei = keel::i32;
using GLboolean = keel::u8;
using GLubyte = keel::u8;
using GLfloat = keel::f32;
using GLchar = char;
using GLsizeiptr = keel::isize;
using GLintptr = keel::isize;
using GLuint64 = keel::u64;

#if defined(_WIN32)
#define GUIKIT_GL_APIENTRY __stdcall
#else
#define GUIKIT_GL_APIENTRY
#endif

static constexpr GLenum kGlFalse = 0u;
static constexpr GLenum kGlTrue = 1u;

static constexpr GLbitfield kGlDepthBufferBit = 0x00000100u;
static constexpr GLbitfield kGlColorBufferBit = 0x00004000u;
static constexpr GLbitfield kGlStencilBufferBit = 0x00000400u;

static constexpr GLenum kGlTriangles = 0x0004u;
static constexpr GLenum kGlUnsignedByte = 0x1401u;
static constexpr GLenum kGlUnsignedInt = 0x1405u;
static constexpr GLenum kGlFloat = 0x1406u;

static constexpr GLenum kGlBlend = 0x0BE2u;
static constexpr GLenum kGlScissorTest = 0x0C11u;
static constexpr GLenum kGlDepthTest = 0x0B71u;
static constexpr GLenum kGlStencilTest = 0x0B90u;
static constexpr GLenum kGlCullFace = 0x0B44u;
static constexpr GLenum kGlMultisample = 0x809Du;
static constexpr GLenum kGlUnpackAlignment = 0x0CF5u;

static constexpr GLenum kGlZero = 0u;
static constexpr GLenum kGlOne = 1u;
static constexpr GLenum kGlLequal = 0x0203u;
static constexpr GLenum kGlNotEqual = 0x0205u;
static constexpr GLenum kGlAlways = 0x0207u;
static constexpr GLenum kGlFront = 0x0404u;
static constexpr GLenum kGlBack = 0x0405u;
static constexpr GLenum kGlKeep = 0x1E00u;
static constexpr GLenum kGlInvert = 0x150Au;
static constexpr GLenum kGlIncrWrap = 0x8507u;
static constexpr GLenum kGlDecrWrap = 0x8508u;

static constexpr GLenum kGlOneMinusSrcColor = 0x0301u;
static constexpr GLenum kGlSrcAlpha = 0x0302u;
static constexpr GLenum kGlOneMinusSrcAlpha = 0x0303u;
static constexpr GLenum kGlConstantColor = 0x8001u;
static constexpr GLenum kGlFuncAdd = 0x8006u;
static constexpr GLenum kGlSrc1Alpha = 0x8589u;
static constexpr GLenum kGlSrc1Color = 0x88F9u;
static constexpr GLenum kGlOneMinusSrc1Color = 0x88FAu;
static constexpr GLenum kGlOneMinusSrc1Alpha = 0x88FBu;
static constexpr GLenum kGlMaxDualSourceDrawBuffers = 0x88FCu;

static constexpr GLenum kGlFramebuffer = 0x8D40u;
static constexpr GLenum kGlReadFramebuffer = 0x8CA8u;
static constexpr GLenum kGlDrawFramebuffer = 0x8CA9u;
static constexpr GLenum kGlRenderbuffer = 0x8D41u;
static constexpr GLenum kGlColorAttachment0 = 0x8CE0u;
static constexpr GLenum kGlDepthStencilAttachment = 0x821Au;
static constexpr GLenum kGlStencilAttachment = 0x8D20u;
static constexpr GLenum kGlDepth24Stencil8 = 0x88F0u;
static constexpr GLenum kGlStencilIndex8 = 0x8D48u;
static constexpr GLenum kGlFramebufferComplete = 0x8CD5u;
static constexpr GLenum kGlStencil = 0x1802u;
static constexpr GLenum kGlFramebufferAttachmentStencilSize = 0x8217u;
static constexpr GLenum kGlStencilBits = 0x0D57u;
static constexpr GLenum kGlSamples = 0x80A9u;
static constexpr GLenum kGlMaxSamples = 0x8D57u;

static constexpr GLenum kGlTexture2D = 0x0DE1u;
static constexpr GLenum kGlTexture0 = 0x84C0u;
static constexpr GLenum kGlTexture1 = 0x84C1u;
static constexpr GLenum kGlTextureMagFilter = 0x2800u;
static constexpr GLenum kGlTextureMinFilter = 0x2801u;
static constexpr GLenum kGlTextureWrapS = 0x2802u;
static constexpr GLenum kGlTextureWrapT = 0x2803u;
static constexpr GLenum kGlNearest = 0x2600u;
static constexpr GLenum kGlLinear = 0x2601u;
static constexpr GLenum kGlLinearMipmapLinear = 0x2703u;
static constexpr GLenum kGlClampToEdge = 0x812Fu;

static constexpr GLenum kGlRed = 0x1903u;
static constexpr GLenum kGlRgba = 0x1908u;
static constexpr GLenum kGlR8 = 0x8229u;
static constexpr GLenum kGlRgba8 = 0x8058u;
static constexpr GLenum kGlRgba32f = 0x8814u;

static constexpr GLenum kGlArrayBuffer = 0x8892u;
static constexpr GLenum kGlElementArrayBuffer = 0x8893u;
static constexpr GLenum kGlStreamDraw = 0x88E0u;
static constexpr GLenum kGlStaticDraw = 0x88E4u;

static constexpr GLenum kGlFragmentShader = 0x8B30u;
static constexpr GLenum kGlVertexShader = 0x8B31u;
static constexpr GLenum kGlCompileStatus = 0x8B81u;
static constexpr GLenum kGlLinkStatus = 0x8B82u;
static constexpr GLenum kGlInfoLogLength = 0x8B84u;

static constexpr GLenum kGlVendor = 0x1F00u;
static constexpr GLenum kGlRenderer = 0x1F01u;
static constexpr GLenum kGlVersion = 0x1F02u;

static constexpr GLenum kGlQueryResult = 0x8866u;
static constexpr GLenum kGlQueryResultAvailable = 0x8867u;
static constexpr GLenum kGlTimeElapsed = 0x88BFu;

struct GlEs3Api {
#if !defined(__EMSCRIPTEN__)
    keel::DynLib fallbackLib;
#endif

    using PfnGetString = const GLubyte*(GUIKIT_GL_APIENTRY*)(GLenum name);
    using PfnGetError = GLenum(GUIKIT_GL_APIENTRY*)();
    using PfnGetIntegerv = void(GUIKIT_GL_APIENTRY*)(GLenum pname, GLint* data);
    using PfnGetFramebufferAttachmentParameteriv = void(GUIKIT_GL_APIENTRY*)(GLenum target, GLenum attachment, GLenum pname, GLint* params);
    using PfnViewport = void(GUIKIT_GL_APIENTRY*)(GLint x, GLint y, GLsizei width, GLsizei height);
    using PfnScissor = void(GUIKIT_GL_APIENTRY*)(GLint x, GLint y, GLsizei width, GLsizei height);
    using PfnEnable = void(GUIKIT_GL_APIENTRY*)(GLenum cap);
    using PfnDisable = void(GUIKIT_GL_APIENTRY*)(GLenum cap);
    using PfnClearColor = void(GUIKIT_GL_APIENTRY*)(GLfloat r, GLfloat g, GLfloat b, GLfloat a);
    using PfnClearDepthf = void(GUIKIT_GL_APIENTRY*)(GLfloat d);
    using PfnClearDepth = void(GUIKIT_GL_APIENTRY*)(double d);
    using PfnClearStencil = void(GUIKIT_GL_APIENTRY*)(GLint s);
    using PfnClear = void(GUIKIT_GL_APIENTRY*)(GLbitfield mask);
    using PfnDepthFunc = void(GUIKIT_GL_APIENTRY*)(GLenum func);
    using PfnDepthMask = void(GUIKIT_GL_APIENTRY*)(GLboolean flag);
    using PfnColorMask = void(GUIKIT_GL_APIENTRY*)(GLboolean r, GLboolean g, GLboolean b, GLboolean a);
    using PfnStencilFunc = void(GUIKIT_GL_APIENTRY*)(GLenum func, GLint ref, GLuint mask);
    using PfnStencilOp = void(GUIKIT_GL_APIENTRY*)(GLenum sfail, GLenum dpfail, GLenum dppass);
    using PfnStencilOpSeparate = void(GUIKIT_GL_APIENTRY*)(GLenum face, GLenum sfail, GLenum dpfail, GLenum dppass);
    using PfnStencilMask = void(GUIKIT_GL_APIENTRY*)(GLuint mask);
    using PfnBlendFuncSeparate = void(GUIKIT_GL_APIENTRY*)(GLenum sRGB, GLenum dRGB, GLenum sAlpha, GLenum dAlpha);
    using PfnBlendColor = void(GUIKIT_GL_APIENTRY*)(GLfloat r, GLfloat g, GLfloat b, GLfloat a);
    using PfnBlendEquation = void(GUIKIT_GL_APIENTRY*)(GLenum mode);
    using PfnPixelStorei = void(GUIKIT_GL_APIENTRY*)(GLenum pname, GLint param);

    using PfnCreateShader = GLuint(GUIKIT_GL_APIENTRY*)(GLenum type);
    using PfnShaderSource = void(GUIKIT_GL_APIENTRY*)(GLuint shader, GLsizei count, const GLchar* const* str, const GLint* len);
    using PfnCompileShader = void(GUIKIT_GL_APIENTRY*)(GLuint shader);
    using PfnGetShaderiv = void(GUIKIT_GL_APIENTRY*)(GLuint shader, GLenum pname, GLint* params);
    using PfnGetShaderInfoLog = void(GUIKIT_GL_APIENTRY*)(GLuint shader, GLsizei maxLen, GLsizei* len, GLchar* infoLog);
    using PfnDeleteShader = void(GUIKIT_GL_APIENTRY*)(GLuint shader);

    using PfnCreateProgram = GLuint(GUIKIT_GL_APIENTRY*)();
    using PfnAttachShader = void(GUIKIT_GL_APIENTRY*)(GLuint program, GLuint shader);
    using PfnLinkProgram = void(GUIKIT_GL_APIENTRY*)(GLuint program);
    using PfnGetProgramiv = void(GUIKIT_GL_APIENTRY*)(GLuint program, GLenum pname, GLint* params);
    using PfnGetProgramInfoLog = void(GUIKIT_GL_APIENTRY*)(GLuint program, GLsizei maxLen, GLsizei* len, GLchar* infoLog);
    using PfnUseProgram = void(GUIKIT_GL_APIENTRY*)(GLuint program);
    using PfnDeleteProgram = void(GUIKIT_GL_APIENTRY*)(GLuint program);

    using PfnGetUniformLocation = GLint(GUIKIT_GL_APIENTRY*)(GLuint program, const GLchar* name);
    using PfnUniform1i = void(GUIKIT_GL_APIENTRY*)(GLint loc, GLint v0);
    using PfnUniform1f = void(GUIKIT_GL_APIENTRY*)(GLint loc, GLfloat v0);
    using PfnUniform2f = void(GUIKIT_GL_APIENTRY*)(GLint loc, GLfloat v0, GLfloat v1);
    using PfnUniform3f = void(GUIKIT_GL_APIENTRY*)(GLint loc, GLfloat v0, GLfloat v1, GLfloat v2);
    using PfnUniform4f = void(GUIKIT_GL_APIENTRY*)(GLint loc, GLfloat v0, GLfloat v1, GLfloat v2, GLfloat v3);
    using PfnUniform4fv = void(GUIKIT_GL_APIENTRY*)(GLint loc, GLsizei count, const GLfloat* value);

    using PfnGenVertexArrays = void(GUIKIT_GL_APIENTRY*)(GLsizei n, GLuint* arrays);
    using PfnBindVertexArray = void(GUIKIT_GL_APIENTRY*)(GLuint array);
    using PfnDeleteVertexArrays = void(GUIKIT_GL_APIENTRY*)(GLsizei n, const GLuint* arrays);

    using PfnGenBuffers = void(GUIKIT_GL_APIENTRY*)(GLsizei n, GLuint* buffers);
    using PfnBindBuffer = void(GUIKIT_GL_APIENTRY*)(GLenum target, GLuint buffer);
    using PfnBufferData = void(GUIKIT_GL_APIENTRY*)(GLenum target, GLsizeiptr size, const void* data, GLenum usage);
    using PfnBufferSubData = void(GUIKIT_GL_APIENTRY*)(GLenum target, GLintptr offset, GLsizeiptr size, const void* data);
    using PfnDeleteBuffers = void(GUIKIT_GL_APIENTRY*)(GLsizei n, const GLuint* buffers);

    using PfnEnableVertexAttribArray = void(GUIKIT_GL_APIENTRY*)(GLuint index);
    using PfnVertexAttribPointer = void(GUIKIT_GL_APIENTRY*)(GLuint index, GLint size, GLenum type, GLboolean normalized, GLsizei stride, const void* pointer);
    using PfnVertexAttribDivisor = void(GUIKIT_GL_APIENTRY*)(GLuint index, GLuint divisor);

    using PfnDrawArrays = void(GUIKIT_GL_APIENTRY*)(GLenum mode, GLint first, GLsizei count);
    using PfnDrawArraysInstanced = void(GUIKIT_GL_APIENTRY*)(GLenum mode, GLint first, GLsizei count, GLsizei instancecount);
    using PfnDrawElements = void(GUIKIT_GL_APIENTRY*)(GLenum mode, GLsizei count, GLenum type, const void* indices);

    using PfnGenTextures = void(GUIKIT_GL_APIENTRY*)(GLsizei n, GLuint* textures);
    using PfnBindTexture = void(GUIKIT_GL_APIENTRY*)(GLenum target, GLuint texture);
    using PfnActiveTexture = void(GUIKIT_GL_APIENTRY*)(GLenum texture);
    using PfnTexParameteri = void(GUIKIT_GL_APIENTRY*)(GLenum target, GLenum pname, GLint param);
    using PfnTexImage2D = void(GUIKIT_GL_APIENTRY*)(GLenum target, GLint level, GLint internalformat, GLsizei width, GLsizei height, GLint border, GLenum format, GLenum type, const void* pixels);
    using PfnTexSubImage2D = void(GUIKIT_GL_APIENTRY*)(GLenum target, GLint level, GLint xoffset, GLint yoffset, GLsizei width, GLsizei height, GLenum format, GLenum type, const void* pixels);
    using PfnDeleteTextures = void(GUIKIT_GL_APIENTRY*)(GLsizei n, const GLuint* textures);

    using PfnGenQueries = void(GUIKIT_GL_APIENTRY*)(GLsizei n, GLuint* ids);
    using PfnDeleteQueries = void(GUIKIT_GL_APIENTRY*)(GLsizei n, const GLuint* ids);
    using PfnBeginQuery = void(GUIKIT_GL_APIENTRY*)(GLenum target, GLuint id);
    using PfnEndQuery = void(GUIKIT_GL_APIENTRY*)(GLenum target);
    using PfnGetQueryObjectiv = void(GUIKIT_GL_APIENTRY*)(GLuint id, GLenum pname, GLint* params);
    using PfnGetQueryObjectui64v = void(GUIKIT_GL_APIENTRY*)(GLuint id, GLenum pname, GLuint64* params);

    using PfnGenFramebuffers = void(GUIKIT_GL_APIENTRY*)(GLsizei n, GLuint* framebuffers);
    using PfnDeleteFramebuffers = void(GUIKIT_GL_APIENTRY*)(GLsizei n, const GLuint* framebuffers);
    using PfnBindFramebuffer = void(GUIKIT_GL_APIENTRY*)(GLenum target, GLuint framebuffer);
    using PfnFramebufferTexture2D = void(GUIKIT_GL_APIENTRY*)(GLenum target, GLenum attachment, GLenum textarget, GLuint texture, GLint level);
    using PfnCheckFramebufferStatus = GLenum(GUIKIT_GL_APIENTRY*)(GLenum target);
    using PfnBlitFramebuffer = void(GUIKIT_GL_APIENTRY*)(GLint srcX0, GLint srcY0, GLint srcX1, GLint srcY1, GLint dstX0, GLint dstY0, GLint dstX1, GLint dstY1, GLbitfield mask, GLenum filter);
    using PfnGenRenderbuffers = void(GUIKIT_GL_APIENTRY*)(GLsizei n, GLuint* renderbuffers);
    using PfnDeleteRenderbuffers = void(GUIKIT_GL_APIENTRY*)(GLsizei n, const GLuint* renderbuffers);
    using PfnBindRenderbuffer = void(GUIKIT_GL_APIENTRY*)(GLenum target, GLuint renderbuffer);
    using PfnRenderbufferStorage = void(GUIKIT_GL_APIENTRY*)(GLenum target, GLenum internalformat, GLsizei width, GLsizei height);
    using PfnRenderbufferStorageMultisample = void(GUIKIT_GL_APIENTRY*)(GLenum target, GLsizei samples, GLenum internalformat, GLsizei width, GLsizei height);
    using PfnFramebufferRenderbuffer = void(GUIKIT_GL_APIENTRY*)(GLenum target, GLenum attachment, GLenum renderbuffertarget, GLuint renderbuffer);

    PfnGetString GetString{nullptr};
    PfnGetError GetError{nullptr};
    PfnGetIntegerv GetIntegerv{nullptr};
    PfnGetFramebufferAttachmentParameteriv GetFramebufferAttachmentParameteriv{nullptr};
    PfnViewport Viewport{nullptr};
    PfnScissor Scissor{nullptr};
    PfnEnable Enable{nullptr};
    PfnDisable Disable{nullptr};
    PfnClearColor ClearColor{nullptr};
    PfnClearDepthf ClearDepthf{nullptr};
    PfnClearDepth ClearDepth{nullptr};
    PfnClearStencil ClearStencil{nullptr};
    PfnClear Clear{nullptr};
    PfnDepthFunc DepthFunc{nullptr};
    PfnDepthMask DepthMask{nullptr};
    PfnColorMask ColorMask{nullptr};
    PfnStencilFunc StencilFunc{nullptr};
    PfnStencilOp StencilOp{nullptr};
    PfnStencilOpSeparate StencilOpSeparate{nullptr};
    PfnStencilMask StencilMask{nullptr};
    PfnBlendFuncSeparate BlendFuncSeparate{nullptr};
    PfnBlendColor BlendColor{nullptr};
    PfnBlendEquation BlendEquation{nullptr};
    PfnPixelStorei PixelStorei{nullptr};

    PfnCreateShader CreateShader{nullptr};
    PfnShaderSource ShaderSource{nullptr};
    PfnCompileShader CompileShader{nullptr};
    PfnGetShaderiv GetShaderiv{nullptr};
    PfnGetShaderInfoLog GetShaderInfoLog{nullptr};
    PfnDeleteShader DeleteShader{nullptr};

    PfnCreateProgram CreateProgram{nullptr};
    PfnAttachShader AttachShader{nullptr};
    PfnLinkProgram LinkProgram{nullptr};
    PfnGetProgramiv GetProgramiv{nullptr};
    PfnGetProgramInfoLog GetProgramInfoLog{nullptr};
    PfnUseProgram UseProgram{nullptr};
    PfnDeleteProgram DeleteProgram{nullptr};

    PfnGetUniformLocation GetUniformLocation{nullptr};
    PfnUniform1i Uniform1i{nullptr};
    PfnUniform1f Uniform1f{nullptr};
    PfnUniform2f Uniform2f{nullptr};
    PfnUniform3f Uniform3f{nullptr};
    PfnUniform4f Uniform4f{nullptr};
    PfnUniform4fv Uniform4fv{nullptr};

    PfnGenVertexArrays GenVertexArrays{nullptr};
    PfnBindVertexArray BindVertexArray{nullptr};
    PfnDeleteVertexArrays DeleteVertexArrays{nullptr};

    PfnGenBuffers GenBuffers{nullptr};
    PfnBindBuffer BindBuffer{nullptr};
    PfnBufferData BufferData{nullptr};
    PfnBufferSubData BufferSubData{nullptr};
    PfnDeleteBuffers DeleteBuffers{nullptr};

    PfnEnableVertexAttribArray EnableVertexAttribArray{nullptr};
    PfnVertexAttribPointer VertexAttribPointer{nullptr};
    PfnVertexAttribDivisor VertexAttribDivisor{nullptr};

    PfnDrawArrays DrawArrays{nullptr};
    PfnDrawArraysInstanced DrawArraysInstanced{nullptr};
    PfnDrawElements DrawElements{nullptr};

    PfnGenTextures GenTextures{nullptr};
    PfnBindTexture BindTexture{nullptr};
    PfnActiveTexture ActiveTexture{nullptr};
    PfnTexParameteri TexParameteri{nullptr};
    PfnTexImage2D TexImage2D{nullptr};
    PfnTexSubImage2D TexSubImage2D{nullptr};
    PfnDeleteTextures DeleteTextures{nullptr};

    PfnGenQueries GenQueries{nullptr};
    PfnDeleteQueries DeleteQueries{nullptr};
    PfnBeginQuery BeginQuery{nullptr};
    PfnEndQuery EndQuery{nullptr};
    PfnGetQueryObjectiv GetQueryObjectiv{nullptr};
    PfnGetQueryObjectui64v GetQueryObjectui64v{nullptr};

    PfnGenFramebuffers GenFramebuffers{nullptr};
    PfnDeleteFramebuffers DeleteFramebuffers{nullptr};
    PfnBindFramebuffer BindFramebuffer{nullptr};
    PfnFramebufferTexture2D FramebufferTexture2D{nullptr};
    PfnCheckFramebufferStatus CheckFramebufferStatus{nullptr};
    PfnBlitFramebuffer BlitFramebuffer{nullptr};
    PfnGenRenderbuffers GenRenderbuffers{nullptr};
    PfnDeleteRenderbuffers DeleteRenderbuffers{nullptr};
    PfnBindRenderbuffer BindRenderbuffer{nullptr};
    PfnRenderbufferStorage RenderbufferStorage{nullptr};
    PfnRenderbufferStorageMultisample RenderbufferStorageMultisample{nullptr};
    PfnFramebufferRenderbuffer FramebufferRenderbuffer{nullptr};

    [[nodiscard]] bool HasFramebufferOps() const noexcept {
        return GenFramebuffers && DeleteFramebuffers && BindFramebuffer &&
               FramebufferTexture2D && CheckFramebufferStatus && BlitFramebuffer &&
               GenRenderbuffers && DeleteRenderbuffers && BindRenderbuffer &&
               RenderbufferStorage && FramebufferRenderbuffer;
    }

    [[nodiscard]] bool HasDepthOps() const noexcept {
        return DepthFunc && DepthMask && (ClearDepthf || ClearDepth);
    }

    void ClearDepthBuffer1() const noexcept {
        if (ClearDepthf) {
            ClearDepthf(1.0f);
        } else if (ClearDepth) {
            ClearDepth(1.0);
        }
    }

    template <typename Fn>
    bool LoadFn(GlProcAddressFn procLoader, const char* name, Fn& out) noexcept {
#if defined(__EMSCRIPTEN__)
        keel::unused(procLoader);
        keel::unused(name);
        keel::unused(out);
        return false;
#else
        void* raw = procLoader ? procLoader(name) : nullptr;
        if (!raw && fallbackLib.is_open()) {
            raw = fallbackLib.symbol_raw(name);
        }
        if (!raw) {
            out = nullptr;
            return false;
        }
        keel::mem_copy(&out, &raw, sizeof(out));
        return true;
#endif
    }

    bool Load(GlProcAddressFn procLoader) noexcept {
        if (!procLoader) {
            return false;
        }
#if defined(__EMSCRIPTEN__)
        GetString = ::glGetString;
        GetError = ::glGetError;
        GetIntegerv = ::glGetIntegerv;
        GetFramebufferAttachmentParameteriv = ::glGetFramebufferAttachmentParameteriv;
        Viewport = ::glViewport;
        Scissor = ::glScissor;
        Enable = ::glEnable;
        Disable = ::glDisable;
        ClearColor = ::glClearColor;
        ClearDepthf = ::glClearDepthf;
        ClearDepth = nullptr;
        ClearStencil = ::glClearStencil;
        Clear = ::glClear;
        DepthFunc = ::glDepthFunc;
        DepthMask = ::glDepthMask;
        ColorMask = ::glColorMask;
        StencilFunc = ::glStencilFunc;
        StencilOp = ::glStencilOp;
        StencilOpSeparate = ::glStencilOpSeparate;
        StencilMask = ::glStencilMask;
        BlendFuncSeparate = ::glBlendFuncSeparate;
        BlendColor = ::glBlendColor;
        BlendEquation = ::glBlendEquation;
        PixelStorei = ::glPixelStorei;

        CreateShader = ::glCreateShader;
        ShaderSource = ::glShaderSource;
        CompileShader = ::glCompileShader;
        GetShaderiv = ::glGetShaderiv;
        GetShaderInfoLog = ::glGetShaderInfoLog;
        DeleteShader = ::glDeleteShader;

        CreateProgram = ::glCreateProgram;
        AttachShader = ::glAttachShader;
        LinkProgram = ::glLinkProgram;
        GetProgramiv = ::glGetProgramiv;
        GetProgramInfoLog = ::glGetProgramInfoLog;
        UseProgram = ::glUseProgram;
        DeleteProgram = ::glDeleteProgram;

        GetUniformLocation = ::glGetUniformLocation;
        Uniform1i = ::glUniform1i;
        Uniform1f = ::glUniform1f;
        Uniform2f = ::glUniform2f;
        Uniform3f = ::glUniform3f;
        Uniform4f = ::glUniform4f;
        Uniform4fv = ::glUniform4fv;

        GenVertexArrays = ::glGenVertexArrays;
        BindVertexArray = ::glBindVertexArray;
        DeleteVertexArrays = ::glDeleteVertexArrays;

        GenBuffers = ::glGenBuffers;
        BindBuffer = ::glBindBuffer;
        BufferData = ::glBufferData;
        BufferSubData = ::glBufferSubData;
        DeleteBuffers = ::glDeleteBuffers;

        EnableVertexAttribArray = ::glEnableVertexAttribArray;
        VertexAttribPointer = ::glVertexAttribPointer;
        VertexAttribDivisor = ::glVertexAttribDivisor;

        DrawArrays = ::glDrawArrays;
        DrawArraysInstanced = ::glDrawArraysInstanced;
        DrawElements = ::glDrawElements;

        GenTextures = ::glGenTextures;
        BindTexture = ::glBindTexture;
        ActiveTexture = ::glActiveTexture;
        TexParameteri = ::glTexParameteri;
        TexImage2D = ::glTexImage2D;
        TexSubImage2D = ::glTexSubImage2D;
        DeleteTextures = ::glDeleteTextures;

        GenFramebuffers = ::glGenFramebuffers;
        DeleteFramebuffers = ::glDeleteFramebuffers;
        BindFramebuffer = ::glBindFramebuffer;
        FramebufferTexture2D = ::glFramebufferTexture2D;
        CheckFramebufferStatus = ::glCheckFramebufferStatus;
        BlitFramebuffer = ::glBlitFramebuffer;
        GenRenderbuffers = ::glGenRenderbuffers;
        DeleteRenderbuffers = ::glDeleteRenderbuffers;
        BindRenderbuffer = ::glBindRenderbuffer;
        RenderbufferStorage = ::glRenderbufferStorage;
        RenderbufferStorageMultisample = ::glRenderbufferStorageMultisample;
        FramebufferRenderbuffer = ::glFramebufferRenderbuffer;
        return true;
#else
#if defined(_WIN32)
        if (auto lib = keel::DynLib::open("opengl32.dll")) {
            fallbackLib = keel::move(*lib);
        }
#elif defined(__linux__)
        if (auto lib = keel::DynLib::open("libGLESv2.so.2")) {
            fallbackLib = keel::move(*lib);
        } else if (auto glLib = keel::DynLib::open("libGL.so.1")) {
            fallbackLib = keel::move(*glLib);
        }
#endif
        bool ok = true;
        ok = LoadFn(procLoader, "glGetString", GetString) && ok;
        ok = LoadFn(procLoader, "glGetError", GetError) && ok;
        keel::discard(LoadFn(procLoader, "glGetIntegerv", GetIntegerv));
        keel::discard(LoadFn(procLoader, "glGetFramebufferAttachmentParameteriv", GetFramebufferAttachmentParameteriv));
        ok = LoadFn(procLoader, "glViewport", Viewport) && ok;
        ok = LoadFn(procLoader, "glScissor", Scissor) && ok;
        ok = LoadFn(procLoader, "glEnable", Enable) && ok;
        ok = LoadFn(procLoader, "glDisable", Disable) && ok;
        ok = LoadFn(procLoader, "glClearColor", ClearColor) && ok;
        keel::discard(LoadFn(procLoader, "glClearDepthf", ClearDepthf));
        keel::discard(LoadFn(procLoader, "glClearDepth", ClearDepth));
        keel::discard(LoadFn(procLoader, "glClearStencil", ClearStencil));
        ok = LoadFn(procLoader, "glClear", Clear) && ok;
        keel::discard(LoadFn(procLoader, "glDepthFunc", DepthFunc));
        keel::discard(LoadFn(procLoader, "glDepthMask", DepthMask));
        keel::discard(LoadFn(procLoader, "glColorMask", ColorMask));
        keel::discard(LoadFn(procLoader, "glStencilFunc", StencilFunc));
        keel::discard(LoadFn(procLoader, "glStencilOp", StencilOp));
        keel::discard(LoadFn(procLoader, "glStencilOpSeparate", StencilOpSeparate));
        keel::discard(LoadFn(procLoader, "glStencilMask", StencilMask));
        ok = LoadFn(procLoader, "glBlendFuncSeparate", BlendFuncSeparate) && ok;
        ok = LoadFn(procLoader, "glBlendColor", BlendColor) && ok;
        ok = LoadFn(procLoader, "glBlendEquation", BlendEquation) && ok;
        ok = LoadFn(procLoader, "glPixelStorei", PixelStorei) && ok;

        ok = LoadFn(procLoader, "glCreateShader", CreateShader) && ok;
        ok = LoadFn(procLoader, "glShaderSource", ShaderSource) && ok;
        ok = LoadFn(procLoader, "glCompileShader", CompileShader) && ok;
        ok = LoadFn(procLoader, "glGetShaderiv", GetShaderiv) && ok;
        ok = LoadFn(procLoader, "glGetShaderInfoLog", GetShaderInfoLog) && ok;
        ok = LoadFn(procLoader, "glDeleteShader", DeleteShader) && ok;

        ok = LoadFn(procLoader, "glCreateProgram", CreateProgram) && ok;
        ok = LoadFn(procLoader, "glAttachShader", AttachShader) && ok;
        ok = LoadFn(procLoader, "glLinkProgram", LinkProgram) && ok;
        ok = LoadFn(procLoader, "glGetProgramiv", GetProgramiv) && ok;
        ok = LoadFn(procLoader, "glGetProgramInfoLog", GetProgramInfoLog) && ok;
        ok = LoadFn(procLoader, "glUseProgram", UseProgram) && ok;
        ok = LoadFn(procLoader, "glDeleteProgram", DeleteProgram) && ok;

        ok = LoadFn(procLoader, "glGetUniformLocation", GetUniformLocation) && ok;
        ok = LoadFn(procLoader, "glUniform1i", Uniform1i) && ok;
        ok = LoadFn(procLoader, "glUniform1f", Uniform1f) && ok;
        ok = LoadFn(procLoader, "glUniform2f", Uniform2f) && ok;
        ok = LoadFn(procLoader, "glUniform3f", Uniform3f) && ok;
        ok = LoadFn(procLoader, "glUniform4f", Uniform4f) && ok;
        ok = LoadFn(procLoader, "glUniform4fv", Uniform4fv) && ok;

        ok = LoadFn(procLoader, "glGenVertexArrays", GenVertexArrays) && ok;
        ok = LoadFn(procLoader, "glBindVertexArray", BindVertexArray) && ok;
        ok = LoadFn(procLoader, "glDeleteVertexArrays", DeleteVertexArrays) && ok;

        ok = LoadFn(procLoader, "glGenBuffers", GenBuffers) && ok;
        ok = LoadFn(procLoader, "glBindBuffer", BindBuffer) && ok;
        ok = LoadFn(procLoader, "glBufferData", BufferData) && ok;
        ok = LoadFn(procLoader, "glBufferSubData", BufferSubData) && ok;
        ok = LoadFn(procLoader, "glDeleteBuffers", DeleteBuffers) && ok;

        ok = LoadFn(procLoader, "glEnableVertexAttribArray", EnableVertexAttribArray) && ok;
        ok = LoadFn(procLoader, "glVertexAttribPointer", VertexAttribPointer) && ok;
        ok = LoadFn(procLoader, "glVertexAttribDivisor", VertexAttribDivisor) && ok;

        ok = LoadFn(procLoader, "glDrawArrays", DrawArrays) && ok;
        ok = LoadFn(procLoader, "glDrawArraysInstanced", DrawArraysInstanced) && ok;
        keel::discard(LoadFn(procLoader, "glDrawElements", DrawElements));

        ok = LoadFn(procLoader, "glGenTextures", GenTextures) && ok;
        ok = LoadFn(procLoader, "glBindTexture", BindTexture) && ok;
        ok = LoadFn(procLoader, "glActiveTexture", ActiveTexture) && ok;
        ok = LoadFn(procLoader, "glTexParameteri", TexParameteri) && ok;
        ok = LoadFn(procLoader, "glTexImage2D", TexImage2D) && ok;
        ok = LoadFn(procLoader, "glTexSubImage2D", TexSubImage2D) && ok;
        ok = LoadFn(procLoader, "glDeleteTextures", DeleteTextures) && ok;

        // Optional OpenGL 3.3+ asynchronous GPU timer queries (GL_TIME_ELAPSED)
        keel::discard(LoadFn(procLoader, "glGenQueries", GenQueries));
        keel::discard(LoadFn(procLoader, "glDeleteQueries", DeleteQueries));
        keel::discard(LoadFn(procLoader, "glBeginQuery", BeginQuery));
        keel::discard(LoadFn(procLoader, "glEndQuery", EndQuery));
        keel::discard(LoadFn(procLoader, "glGetQueryObjectiv", GetQueryObjectiv));
        keel::discard(LoadFn(procLoader, "glGetQueryObjectui64v", GetQueryObjectui64v));

        // Standard OpenGL 3.3 Core / ES 3.0 framebuffer & renderbuffer ops (for GPU backdrop blur / Glass)
        keel::discard(LoadFn(procLoader, "glGenFramebuffers", GenFramebuffers));
        keel::discard(LoadFn(procLoader, "glDeleteFramebuffers", DeleteFramebuffers));
        keel::discard(LoadFn(procLoader, "glBindFramebuffer", BindFramebuffer));
        keel::discard(LoadFn(procLoader, "glFramebufferTexture2D", FramebufferTexture2D));
        keel::discard(LoadFn(procLoader, "glCheckFramebufferStatus", CheckFramebufferStatus));
        keel::discard(LoadFn(procLoader, "glBlitFramebuffer", BlitFramebuffer));
        keel::discard(LoadFn(procLoader, "glGenRenderbuffers", GenRenderbuffers));
        keel::discard(LoadFn(procLoader, "glDeleteRenderbuffers", DeleteRenderbuffers));
        keel::discard(LoadFn(procLoader, "glBindRenderbuffer", BindRenderbuffer));
        keel::discard(LoadFn(procLoader, "glRenderbufferStorage", RenderbufferStorage));
        keel::discard(LoadFn(procLoader, "glRenderbufferStorageMultisample", RenderbufferStorageMultisample));
        keel::discard(LoadFn(procLoader, "glFramebufferRenderbuffer", FramebufferRenderbuffer));
        return ok;
#endif
    }
};

} // namespace guikit::native::detail
