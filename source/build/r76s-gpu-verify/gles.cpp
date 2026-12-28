// SPDX-License-Identifier: MIT
#include "common.h"
#include "shaders.h"
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl3.h>
#include <vector>

namespace {
struct EGLState {
    EGLDisplay d = EGL_NO_DISPLAY;
    EGLContext ctx = EGL_NO_CONTEXT;
    EGLSurface surface = EGL_NO_SURFACE;
    GLuint framebuffer = 0, image = 0, program = 0;

    ~EGLState() {
        if (d == EGL_NO_DISPLAY) return;
        if (ctx != EGL_NO_CONTEXT && eglGetCurrentContext() == ctx) {
            if (program) glDeleteProgram(program);
            if (image) glDeleteTextures(1, &image);
            if (framebuffer) glDeleteFramebuffers(1, &framebuffer);
            eglMakeCurrent(d, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        }
        if (ctx != EGL_NO_CONTEXT) eglDestroyContext(d, ctx);
        if (surface != EGL_NO_SURFACE) eglDestroySurface(d, surface);
        eglTerminate(d);
    }

    void initialize() {
        // Match the headless Mesa path used by r76s-gpu-check.
        d = eglGetPlatformDisplay(EGL_PLATFORM_SURFACELESS_MESA, EGL_DEFAULT_DISPLAY, nullptr);
        available(d != EGL_NO_DISPLAY && eglInitialize(d, nullptr, nullptr), "EGL surfaceless display");
        available(eglBindAPI(EGL_OPENGL_ES_API), "EGL OpenGL ES API");
        const EGLint config[] = {
            EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT,
            EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_NONE
        };
        EGLConfig selected{};
        EGLint count = 0;
        available(eglChooseConfig(d, config, &selected, 1, &count) && count == 1, "EGL ES3 config");
        const EGLint size[] = {EGL_WIDTH, 1, EGL_HEIGHT, 1, EGL_NONE};
        const EGLint attrs[] = {EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE};
        surface = eglCreatePbufferSurface(d, selected, size);
        ctx = eglCreateContext(d, selected, EGL_NO_CONTEXT, attrs);
        available(surface != EGL_NO_SURFACE && ctx != EGL_NO_CONTEXT &&
                  eglMakeCurrent(d, surface, surface, ctx), "EGL ES3 context");
        const auto *name = reinterpret_cast<const char *>(glGetString(GL_RENDERER));
        const auto *version = reinterpret_cast<const char *>(glGetString(GL_VERSION));
        available(name && version, "Missing GL renderer or version");
        std::printf("GLES renderer=%s version=%s\n", name, version);
#ifdef R76S_LAB
        available(string(name).find("llvmpipe") != string::npos, "Lab requires llvmpipe");
#else
        available(mali_g52(name) && string(name).find("Panfrost") != string::npos &&
                  string(version).find("Mesa") != string::npos, "Mesa Panfrost Mali-G52 renderer required");
        require_render_fd();
#endif
        GLint major = 0, minor = 0;
        glGetIntegerv(GL_MAJOR_VERSION, &major);
        glGetIntegerv(GL_MINOR_VERSION, &minor);
        available(major > 3 || (major == 3 && minor >= 1), "OpenGL ES 3.1 required");
    }

    void attach(GLenum stage, const char *source) {
        GLuint shader = glCreateShader(stage);
        require(shader, "glCreateShader failed");
        glShaderSource(shader, 1, &source, nullptr);
        glCompileShader(shader);
        GLint ok = GL_FALSE;
        glGetShaderiv(shader, GL_COMPILE_STATUS, &ok);
        char log[1024]{};
        if (!ok) glGetShaderInfoLog(shader, sizeof(log), nullptr, log);
        if (ok) glAttachShader(program, shader);
        glDeleteShader(shader);
        require(ok, "GLES shader compile failed " + string(log));
    }
};

void gl_ok(const char *stage) {
    GLenum code = glGetError();
    if (code != GL_NO_ERROR)
        throw std::runtime_error(string(stage) + " GL error " + std::to_string(code));
}
}

void render_gles(uint32_t frames) {
    EGLState gl;
    gl.initialize();
    glGenTextures(1, &gl.image);
    glBindTexture(GL_TEXTURE_2D, gl.image);
    glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8UI, width, height);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glGenFramebuffers(1, &gl.framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, gl.framebuffer);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, gl.image, 0);
    require(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE, "GLES RGBA8UI framebuffer");
    gl.program = glCreateProgram();
    require(gl.program, "GLES program allocation");
    gl.attach(GL_VERTEX_SHADER, es_vert);
    gl.attach(GL_FRAGMENT_SHADER, es_frag);
    glLinkProgram(gl.program);
    GLint linked = GL_FALSE;
    glGetProgramiv(gl.program, GL_LINK_STATUS, &linked);
    if (!linked) {
        char log[1024]{};
        glGetProgramInfoLog(gl.program, sizeof(log), nullptr, log);
        throw std::runtime_error("GLES link failed " + string(log));
    }
    glUseProgram(gl.program);
    const auto seed_location = glGetUniformLocation(gl.program, "seed");
    require(seed_location >= 0, "Missing GLES seed uniform");
    glDisable(GL_DITHER);
    glDisable(GL_BLEND);
    glViewport(0, 0, width, height);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    gl_ok("setup");
    std::vector<GLuint> output(byte_count);
    std::vector<uint8_t> packed(byte_count);
    const GLuint clear[] = {57, 90, 131, 4};
    for (uint32_t frame=0; frame<frames; ++frame) {
        glClearBufferuiv(GL_COLOR, 0, clear);
        glUniform1ui(seed_location, seed_for(frame));
        glDrawArrays(GL_TRIANGLES, 0, 3);
        glFinish();
        glReadPixels(0, 0, width, height, GL_RGBA_INTEGER, GL_UNSIGNED_INT, output.data());
        gl_ok("draw/readback");
        for (size_t i=0; i<byte_count; ++i) {
            if (output[i] > 255) throw std::runtime_error("GLES channel out of range");
            packed[i] = static_cast<uint8_t>(output[i]);
        }
        check_pixels(packed.data(), frame);
    }
}
