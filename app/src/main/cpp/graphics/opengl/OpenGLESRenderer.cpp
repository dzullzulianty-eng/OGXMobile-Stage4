#include "../RendererTypes.h"
#include "OpenGLTextureManager.h"
#include "../common/DiskCache.h"
#include "../common/TestTexture.h"
#include "../performance/PerformanceController.h"
#include "../streaming/TextureUploadQueue.h"

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl3.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <iomanip>
#include <limits>
#include <vector>
#include <cstddef>
#include <chrono>
#include <cmath>
#include <sstream>
#include <thread>
#include <utility>

#ifndef EGL_OPENGL_ES3_BIT_KHR
#define EGL_OPENGL_ES3_BIT_KHR 0x00000040
#endif

namespace ogx::graphics {
namespace {

GLuint CompileShader(GLenum type, const char* source, std::string* error) {
    GLuint shader = glCreateShader(type);
    if (shader == 0) {
        if (error) *error = "glCreateShader returned 0.";
        return 0;
    }
    glShaderSource(shader, 1, &source, nullptr);
    glCompileShader(shader);

    GLint compiled = GL_FALSE;
    glGetShaderiv(shader, GL_COMPILE_STATUS, &compiled);
    if (compiled != GL_TRUE) {
        GLint length = 0;
        glGetShaderiv(shader, GL_INFO_LOG_LENGTH, &length);
        std::string log(static_cast<size_t>(length > 1 ? length : 1), '\0');
        glGetShaderInfoLog(shader, length, nullptr, log.data());
        if (error) *error = "GLSL compile failed: " + log;
        glDeleteShader(shader);
        return 0;
    }
    return shader;
}

#pragma pack(push, 1)
struct GlProgramCacheHeader {
    char magic[8];
    uint32_t version;
    uint32_t binaryFormat;
    uint64_t sourceKey;
    uint32_t payloadSize;
};
#pragma pack(pop)
static_assert(sizeof(GlProgramCacheHeader) == 28);

uint64_t MakeProgramKey(const char* vertexSource, const char* fragmentSource,
                        const std::string& rendererIdentity) {
    uint64_t hash = cache::Hash64(vertexSource, std::strlen(vertexSource));
    hash = cache::Hash64(fragmentSource, std::strlen(fragmentSource), hash);
    hash = cache::Hash64(rendererIdentity.data(), rendererIdentity.size(), hash);
    return hash;
}

GLuint CreateProgram(const std::string& cacheDirectory,
                     const std::string& rendererIdentity,
                     std::string* error,
                     std::string* cacheStatus) {
    static constexpr char kVertexShader[] = R"GLSL(
        #version 300 es
        precision highp float;
        out vec2 textureUv;
        const vec2 positions[3] = vec2[3](
            vec2(0.0, -0.58),
            vec2(0.58, 0.48),
            vec2(-0.58, 0.48)
        );
        const vec2 uvs[3] = vec2[3](
            vec2(0.5, 0.0),
            vec2(1.0, 1.0),
            vec2(0.0, 1.0)
        );
        void main() {
            gl_Position = vec4(positions[gl_VertexID], 0.0, 1.0);
            textureUv = uvs[gl_VertexID];
        }
    )GLSL";

    static constexpr char kFragmentShader[] = R"GLSL(
        #version 300 es
        precision mediump float;
        in vec2 textureUv;
        uniform sampler2D uDiagnosticTexture;
        out vec4 fragmentColor;
        void main() {
            fragmentColor = texture(uDiagnosticTexture, textureUv);
        }
    )GLSL";

    const uint64_t programKey = MakeProgramKey(kVertexShader, kFragmentShader, rendererIdentity);
    std::ostringstream filename;
    filename << "gles_program_" << std::hex << programKey << ".bin";
    const std::string cachePath = cache::JoinPath(cacheDirectory, filename.str());

    GLint binaryFormatCount = 0;
    glGetIntegerv(GL_NUM_PROGRAM_BINARY_FORMATS, &binaryFormatCount);
    if (binaryFormatCount > 0 && !cachePath.empty()) {
        std::vector<uint8_t> bytes;
        if (cache::ReadFile(cachePath, &bytes) && bytes.size() >= sizeof(GlProgramCacheHeader)) {
            GlProgramCacheHeader header{};
            std::memcpy(&header, bytes.data(), sizeof(header));
            const bool headerValid = std::memcmp(header.magic, "OGXGLBIN", 8) == 0
                    && header.version == 1U && header.sourceKey == programKey
                    && header.payloadSize == bytes.size() - sizeof(header)
                    && header.payloadSize > 0U
                    && header.payloadSize <= 16U * 1024U * 1024U;
            if (headerValid) {
                GLuint cachedProgram = glCreateProgram();
                if (cachedProgram != 0) {
                    glProgramBinary(cachedProgram, header.binaryFormat,
                            bytes.data() + sizeof(header), static_cast<GLsizei>(header.payloadSize));
                    GLint linked = GL_FALSE;
                    glGetProgramiv(cachedProgram, GL_LINK_STATUS, &linked);
                    if (linked == GL_TRUE) {
                        if (cacheStatus) *cacheStatus = "program binary cache HIT";
                        return cachedProgram;
                    }
                    glDeleteProgram(cachedProgram);
                    while (glGetError() != GL_NO_ERROR) { }
                }
            }
        }
    }

    GLuint vertex = CompileShader(GL_VERTEX_SHADER, kVertexShader, error);
    if (vertex == 0) return 0;
    GLuint fragment = CompileShader(GL_FRAGMENT_SHADER, kFragmentShader, error);
    if (fragment == 0) {
        glDeleteShader(vertex);
        return 0;
    }

    GLuint program = glCreateProgram();
    if (program == 0) {
        if (error) *error = "glCreateProgram returned 0.";
        glDeleteShader(vertex);
        glDeleteShader(fragment);
        return 0;
    }
    if (binaryFormatCount > 0) {
        glProgramParameteri(program, GL_PROGRAM_BINARY_RETRIEVABLE_HINT, GL_TRUE);
    }
    glAttachShader(program, vertex);
    glAttachShader(program, fragment);
    glLinkProgram(program);
    glDeleteShader(vertex);
    glDeleteShader(fragment);

    GLint linked = GL_FALSE;
    glGetProgramiv(program, GL_LINK_STATUS, &linked);
    if (linked != GL_TRUE) {
        GLint length = 0;
        glGetProgramiv(program, GL_INFO_LOG_LENGTH, &length);
        std::string log(static_cast<size_t>(length > 1 ? length : 1), '\0');
        glGetProgramInfoLog(program, length, nullptr, log.data());
        if (error) *error = "GLSL program link failed: " + log;
        glDeleteProgram(program);
        return 0;
    }

    bool binaryStored = false;
    if (binaryFormatCount > 0 && !cachePath.empty()) {
        GLint binaryLength = 0;
        glGetProgramiv(program, GL_PROGRAM_BINARY_LENGTH, &binaryLength);
        if (binaryLength > 0 && binaryLength <= 16 * 1024 * 1024) {
            std::vector<uint8_t> binary(static_cast<size_t>(binaryLength));
            GLsizei written = 0;
            GLenum format = 0;
            glGetProgramBinary(program, binaryLength, &written, &format, binary.data());
            if (written > 0 && static_cast<size_t>(written) <= binary.size()) {
                binary.resize(static_cast<size_t>(written));
                GlProgramCacheHeader header{};
                std::memcpy(header.magic, "OGXGLBIN", 8);
                header.version = 1U;
                header.binaryFormat = format;
                header.sourceKey = programKey;
                header.payloadSize = static_cast<uint32_t>(binary.size());
                std::vector<uint8_t> cacheBytes(sizeof(header) + binary.size());
                std::memcpy(cacheBytes.data(), &header, sizeof(header));
                std::memcpy(cacheBytes.data() + sizeof(header), binary.data(), binary.size());
                binaryStored = cache::WriteFileAtomically(cachePath,
                        cacheBytes.data(), cacheBytes.size());
            }
        }
    }
    if (cacheStatus) {
        if (binaryFormatCount <= 0) {
            *cacheStatus = "program binary cache unsupported by this driver";
        } else if (binaryStored) {
            *cacheStatus = "program binary cache MISS (compiled and saved)";
        } else {
            *cacheStatus = "program binary cache MISS (compiled; persistence unavailable)";
        }
    }
    return program;
}

class EglSession {
public:
    bool Initialize(ANativeWindow* window, std::string* error) {
        display_ = eglGetDisplay(EGL_DEFAULT_DISPLAY);
        if (display_ == EGL_NO_DISPLAY) {
            SetEglError("eglGetDisplay", error);
            return false;
        }

        EGLint major = 0;
        EGLint minor = 0;
        if (eglInitialize(display_, &major, &minor) != EGL_TRUE) {
            SetEglError("eglInitialize", error);
            return false;
        }

        const EGLint configAttributes[] = {
            EGL_SURFACE_TYPE, EGL_WINDOW_BIT,
            EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT_KHR,
            EGL_RED_SIZE, 8,
            EGL_GREEN_SIZE, 8,
            EGL_BLUE_SIZE, 8,
            EGL_ALPHA_SIZE, 8,
            EGL_NONE
        };
        EGLint count = 0;
        if (eglChooseConfig(display_, configAttributes, &config_, 1, &count) != EGL_TRUE
                || count < 1) {
            SetEglError("eglChooseConfig (OpenGL ES 3)", error);
            return false;
        }

        const EGLint contextAttributes[] = {
            EGL_CONTEXT_CLIENT_VERSION, 3,
            EGL_NONE
        };
        context_ = eglCreateContext(display_, config_, EGL_NO_CONTEXT, contextAttributes);
        if (context_ == EGL_NO_CONTEXT) {
            SetEglError("eglCreateContext (OpenGL ES 3)", error);
            return false;
        }

        surface_ = eglCreateWindowSurface(display_, config_, window, nullptr);
        if (surface_ == EGL_NO_SURFACE) {
            SetEglError("eglCreateWindowSurface", error);
            return false;
        }

        if (eglMakeCurrent(display_, surface_, surface_, context_) != EGL_TRUE) {
            SetEglError("eglMakeCurrent", error);
            return false;
        }
        // The window system handles display synchronization; the app applies its own
        // conservative frame cap on top of the driver's presentation behavior.
        eglSwapInterval(display_, 1);
        return true;
    }

    bool Swap(std::string* error) {
        if (eglSwapBuffers(display_, surface_) == EGL_TRUE) return true;
        SetEglError("eglSwapBuffers", error);
        return false;
    }

    std::string RendererName() const {
        const GLubyte* vendor = glGetString(GL_VENDOR);
        const GLubyte* renderer = glGetString(GL_RENDERER);
        const GLubyte* version = glGetString(GL_VERSION);
        std::ostringstream out;
        out << (vendor ? reinterpret_cast<const char*>(vendor) : "Unknown GL vendor")
            << " | " << (renderer ? reinterpret_cast<const char*>(renderer) : "Unknown OpenGL GPU")
            << " | " << (version ? reinterpret_cast<const char*>(version) : "Unknown GLES version");
        return out.str();
    }

    void Destroy() {
        if (display_ != EGL_NO_DISPLAY) {
            eglMakeCurrent(display_, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
            if (surface_ != EGL_NO_SURFACE) eglDestroySurface(display_, surface_);
            if (context_ != EGL_NO_CONTEXT) eglDestroyContext(display_, context_);
            eglTerminate(display_);
        }
        display_ = EGL_NO_DISPLAY;
        surface_ = EGL_NO_SURFACE;
        context_ = EGL_NO_CONTEXT;
        config_ = nullptr;
    }

    ~EglSession() { Destroy(); }

private:
    static void SetEglError(const char* operation, std::string* error) {
        if (!error) return;
        std::ostringstream out;
        out << operation << " failed (EGL error 0x" << std::hex << eglGetError() << ").";
        *error = out.str();
    }

    EGLDisplay display_ = EGL_NO_DISPLAY;
    EGLConfig config_ = nullptr;
    EGLSurface surface_ = EGL_NO_SURFACE;
    EGLContext context_ = EGL_NO_CONTEXT;
};

}  // namespace

bool OpenGLESRenderer::Run(ANativeWindow* window,
                           const RendererConfig& config,
                           const std::vector<uint32_t>& vertexSpirv,
                           const std::vector<uint32_t>& fragmentSpirv,
                           const StopPredicate& shouldStop,
                           const StatusCallback& status) {
    (void)vertexSpirv;
    (void)fragmentSpirv;
    if (window == nullptr) {
        if (status) status("OpenGL ES: Android native window is null.");
        return false;
    }

    EglSession egl;
    std::string error;
    if (!egl.Initialize(window, &error)) {
        if (status) status("OpenGL ES initialization failed: " + error);
        return false;
    }

    const std::string rendererIdentity = egl.RendererName();
    std::string shaderCacheStatus;
    GLuint program = CreateProgram(cache::MakeCacheDirectory(config.cacheDirectory),
            rendererIdentity, &error, &shaderCacheStatus);
    if (program == 0) {
        if (status) status("OpenGL ES shader setup failed: " + error);
        return false;
    }

    const RgbaTextureData diagnosticTexture = MakeDiagnosticTexture();
    const uint64_t textureKey = cache::Hash64(diagnosticTexture.pixels.data(),
            diagnosticTexture.pixels.size());
    streaming::TextureUploadQueue uploadQueue(2U * 1024U * 1024U);
    streaming::TextureUploadRequest uploadRequest;
    uploadRequest.key = textureKey;
    uploadRequest.width = diagnosticTexture.width;
    uploadRequest.height = diagnosticTexture.height;
    uploadRequest.rgba8 = diagnosticTexture.pixels;
    if (!uploadQueue.Enqueue(std::move(uploadRequest))) {
        if (status) status("OpenGL ES texture streaming queue rejected the diagnostic texture.");
        glDeleteProgram(program);
        return false;
    }
    streaming::TextureUploadRequest queuedTexture;
    if (!uploadQueue.TryPop(&queuedTexture)) {
        if (status) status("OpenGL ES texture streaming queue unexpectedly returned empty.");
        glDeleteProgram(program);
        return false;
    }

    OpenGLTextureManager textureManager(8U * 1024U * 1024U);
    GLuint diagnosticTextureId = 0;
    if (!textureManager.GetOrCreateRgba8(queuedTexture.key, queuedTexture.width,
            queuedTexture.height, queuedTexture.rgba8.data(),
            queuedTexture.rgba8.size(), &diagnosticTextureId, &error)) {
        if (status) status("OpenGL ES texture setup failed: " + error);
        glDeleteProgram(program);
        return false;
    }
    const GLint textureUniform = glGetUniformLocation(program, "uDiagnosticTexture");
    if (textureUniform < 0) {
        if (status) status("OpenGL ES shader setup failed: diagnostic texture uniform is missing.");
        textureManager.Destroy();
        glDeleteProgram(program);
        return false;
    }

    GLint maxTextureSize = 0;
    glGetIntegerv(GL_MAX_TEXTURE_SIZE, &maxTextureSize);
    const int requestedWidth = std::clamp(config.internalWidth, 320, 3840);
    const int requestedHeight = std::clamp(config.internalHeight, 180, 2160);
    const float maxScale = (maxTextureSize > 0)
            ? std::min(1.0f, std::min(
                static_cast<float>(maxTextureSize) / static_cast<float>(requestedWidth),
                static_cast<float>(maxTextureSize) / static_cast<float>(requestedHeight)))
            : 1.0f;
    const int gpuClampedWidth = std::max(1, static_cast<int>(requestedWidth * maxScale));
    const int gpuClampedHeight = std::max(1, static_cast<int>(requestedHeight * maxScale));
    performance::GpuMemoryBudget memoryBudget(config.gpuMemoryBudgetBytes);
    const size_t diagnosticBytes = diagnosticTexture.pixels.size();
    if (!memoryBudget.Reserve("diagnostic-texture", diagnosticBytes)) {
        if (status) status("OpenGL ES memory budget is too small for the diagnostic texture.");
        textureManager.Destroy();
        glDeleteProgram(program);
        return false;
    }
    performance::AdaptiveResolutionController resolutionController(
            gpuClampedWidth, gpuClampedHeight, config.fpsLimit,
            config.dynamicResolutionEnabled, memoryBudget.AvailableBytes());
    int internalWidth = resolutionController.Width();
    int internalHeight = resolutionController.Height();
    size_t offscreenBytes = static_cast<size_t>(internalWidth)
            * static_cast<size_t>(internalHeight) * 4U;
    if (!memoryBudget.Reserve("offscreen-render-target", offscreenBytes)) {
        if (status) status("OpenGL ES render target exceeds OGX's application GPU-memory budget.");
        textureManager.Destroy();
        glDeleteProgram(program);
        return false;
    }

    GLuint colorTexture = 0;
    GLuint renderFramebuffer = 0;
    glGenTextures(1, &colorTexture);
    glBindTexture(GL_TEXTURE_2D, colorTexture);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, internalWidth, internalHeight,
                 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    glGenFramebuffers(1, &renderFramebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, renderFramebuffer);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D,
                           colorTexture, 0);
    const GLenum framebufferStatus = glCheckFramebufferStatus(GL_FRAMEBUFFER);
    if (framebufferStatus != GL_FRAMEBUFFER_COMPLETE) {
        std::ostringstream out;
        out << "Offscreen framebuffer incomplete (0x" << std::hex << framebufferStatus << ").";
        if (status) status("OpenGL ES render-target setup failed: " + out.str());
        glDeleteFramebuffers(1, &renderFramebuffer);
        glDeleteTextures(1, &colorTexture);
        textureManager.Destroy();
        glDeleteProgram(program);
        return false;
    }

    glDisable(GL_DEPTH_TEST);
    glDisable(GL_CULL_FACE);
    glDisable(GL_SCISSOR_TEST);
    glUseProgram(program);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, diagnosticTextureId);
    glUniform1i(textureUniform, 0);

    const std::string rendererName = rendererIdentity;
    if (status) {
        std::ostringstream out;
        out << "RUNNING | OpenGL ES 3.x | " << rendererName
            << " | internal " << internalWidth << 'x' << internalHeight
            << " | " << shaderCacheStatus
            << " | texture cache " << textureManager.EntryCount() << " item(s), "
            << textureManager.ResidentBytes() / 1024U << " KiB accounted"
            << " -> surface";
        if (internalWidth != requestedWidth || internalHeight != requestedHeight) {
            out << " | clamped by GL_MAX_TEXTURE_SIZE";
        }
        status(out.str());
    }

    performance::FramePacer framePacer(config.fpsLimit, config.enableFramePacing);
    auto fpsWindowStart = std::chrono::steady_clock::now();
    uint32_t frameCount = 0;
    double latestFrameMs = 0.0;
    bool success = true;

    while (!shouldStop()) {
        const auto frameStart = std::chrono::steady_clock::now();
        const int surfaceWidth = ANativeWindow_getWidth(window);
        const int surfaceHeight = ANativeWindow_getHeight(window);
        if (surfaceWidth <= 0 || surfaceHeight <= 0) {
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
            continue;
        }

        // Render the scene at the requested internal resolution first.
        glBindFramebuffer(GL_FRAMEBUFFER, renderFramebuffer);
        glViewport(0, 0, internalWidth, internalHeight);
        const float pulse = 0.035f * std::sin(
                static_cast<float>(std::chrono::duration_cast<std::chrono::milliseconds>(
                        std::chrono::steady_clock::now().time_since_epoch()).count()) * 0.001f);
        glClearColor(0.018f + pulse, 0.035f, 0.085f + pulse, 1.0f);
        glClear(GL_COLOR_BUFFER_BIT);
        glDrawArrays(GL_TRIANGLES, 0, 3);

        // Scale the internal target to a centered 16:9 viewport on the Android surface.
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        glViewport(0, 0, surfaceWidth, surfaceHeight);
        glClearColor(0.006f, 0.010f, 0.022f, 1.0f);
        glClear(GL_COLOR_BUFFER_BIT);
        const float targetAspect = static_cast<float>(internalWidth)
                / static_cast<float>(internalHeight);
        const float surfaceAspect = static_cast<float>(surfaceWidth)
                / static_cast<float>(surfaceHeight);
        int destinationWidth = surfaceWidth;
        int destinationHeight = surfaceHeight;
        if (surfaceAspect > targetAspect) {
            destinationWidth = static_cast<int>(static_cast<float>(surfaceHeight) * targetAspect);
        } else {
            destinationHeight = static_cast<int>(static_cast<float>(surfaceWidth) / targetAspect);
        }
        destinationWidth = std::max(1, destinationWidth);
        destinationHeight = std::max(1, destinationHeight);
        const int destinationX = (surfaceWidth - destinationWidth) / 2;
        const int destinationY = (surfaceHeight - destinationHeight) / 2;
        glBindFramebuffer(GL_READ_FRAMEBUFFER, renderFramebuffer);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
        glBlitFramebuffer(0, 0, internalWidth, internalHeight,
                destinationX, destinationY,
                destinationX + destinationWidth, destinationY + destinationHeight,
                GL_COLOR_BUFFER_BIT, GL_LINEAR);
        glBindFramebuffer(GL_FRAMEBUFFER, 0);

        const GLenum glError = glGetError();
        if (glError != GL_NO_ERROR) {
            std::ostringstream out;
            out << "OpenGL ES render-target/blit error 0x" << std::hex << glError << '.';
            if (status) status(out.str());
            success = false;
            break;
        }

        if (!egl.Swap(&error)) {
            if (status) status("OpenGL ES stopped: " + error);
            success = false;
            break;
        }

        ++frameCount;
        const auto renderedAt = std::chrono::steady_clock::now();
        latestFrameMs = std::chrono::duration<double, std::milli>(renderedAt - frameStart).count();
        const performance::ResolutionDecision decision =
                resolutionController.ObserveFrame(latestFrameMs);
        if (decision.changed && (decision.width != internalWidth || decision.height != internalHeight)) {
            const size_t newBytes = static_cast<size_t>(decision.width)
                    * static_cast<size_t>(decision.height) * 4U;
            memoryBudget.Release("offscreen-render-target");
            if (memoryBudget.Reserve("offscreen-render-target", newBytes)) {
                glBindTexture(GL_TEXTURE_2D, colorTexture);
                glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, decision.width, decision.height,
                        0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
                glBindFramebuffer(GL_FRAMEBUFFER, renderFramebuffer);
                const GLenum resizeError = glGetError();
                const GLenum resizedFramebufferStatus = glCheckFramebufferStatus(GL_FRAMEBUFFER);
                glBindFramebuffer(GL_FRAMEBUFFER, 0);
                if (resizeError == GL_NO_ERROR
                        && resizedFramebufferStatus == GL_FRAMEBUFFER_COMPLETE) {
                    internalWidth = decision.width;
                    internalHeight = decision.height;
                    offscreenBytes = newBytes;
                } else {
                    glBindTexture(GL_TEXTURE_2D, colorTexture);
                    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, internalWidth, internalHeight,
                            0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
                    memoryBudget.Release("offscreen-render-target");
                    memoryBudget.Reserve("offscreen-render-target", offscreenBytes);
                    resolutionController.Disable();
                    if (status) status("WARNING | Dynamic resolution resize failed; keeping last valid target and disabling DRS.");
                }
            } else {
                memoryBudget.Reserve("offscreen-render-target", offscreenBytes);
                resolutionController.Disable();
                if (status) status("WARNING | Dynamic resolution reached OGX's tracked GPU-memory budget; DRS disabled.");
            }
        }

        const auto now = std::chrono::steady_clock::now();
        if (now - fpsWindowStart >= std::chrono::seconds(1)) {
            const double fps = static_cast<double>(frameCount)
                    / std::chrono::duration<double>(now - fpsWindowStart).count();
            std::ostringstream text;
            text.setf(std::ios::fixed);
            text.precision(1);
            text << "RUNNING | OpenGL ES 3.x | " << rendererName
                 << " | " << internalWidth << 'x' << internalHeight
                 << " | " << fps << " FPS | frame " << latestFrameMs << " ms"
                 << " | DRS " << (resolutionController.Enabled() ? "ON" : "OFF")
                 << " " << (resolutionController.Scale() * 100.0f) << "%"
                 << " | OGX GPU budget " << (memoryBudget.UsedBytes() / (1024U * 1024U))
                 << "/" << (memoryBudget.BudgetBytes() / (1024U * 1024U)) << " MiB";
            if (status) status(text.str());
            frameCount = 0;
            fpsWindowStart = now;
        }
        framePacer.Pace();
    }

    glFinish();
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glDeleteFramebuffers(1, &renderFramebuffer);
    glDeleteTextures(1, &colorTexture);
    memoryBudget.Release("offscreen-render-target");
    memoryBudget.Release("diagnostic-texture");
    textureManager.Destroy();
    glDeleteProgram(program);
    if (success && status) status("STOPPED | OpenGL ES render target released.");
    return success;
}

}  // namespace ogx::graphics
