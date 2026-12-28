// SPDX-License-Identifier: MIT
// Headless GLES2 render and readback. Do not count a software fallback as Mali.
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES2/gl2.h>
#include <gbm.h>
#include <fcntl.h>
#include <unistd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static GLuint shader(GLenum type, const char *src) {
    GLuint s = glCreateShader(type);
    glShaderSource(s, 1, &src, NULL);
    glCompileShader(s);
    GLint ok = 0;
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char err[512] = "";
        glGetShaderInfoLog(s, sizeof(err), NULL, err);
        fprintf(stderr, "%s\n", err);
        exit(1);
    }
    return s;
}

int main(void) {
    EGLint cfgattrs[] = {EGL_SURFACE_TYPE, EGL_PBUFFER_BIT,
        EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT,
        EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_NONE};
    EGLint ctxattrs[] = {EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE};
    EGLint size[] = {EGL_WIDTH, 64, EGL_HEIGHT, 64, EGL_NONE};
    EGLint count = 0;
    EGLConfig config;
    struct gbm_device *gbm = NULL;
    int fd = -1;
    EGLDisplay d = EGL_NO_DISPLAY;
    if (getenv("R76S_MALI")) {
        // The proprietary GL driver uses the display controller as a GBM
        // device. The Mali GPU itself is exposed separately as /dev/mali0.
        for (int i = 0; i < 8; ++i) {
            char path[40];
            snprintf(path, sizeof(path), "/dev/dri/card%d", i);
            fd = open(path, O_RDWR | O_CLOEXEC);
            if (fd < 0) continue;
            gbm = gbm_create_device(fd);
            if (gbm) {
                d = eglGetPlatformDisplay(EGL_PLATFORM_GBM_KHR, gbm, NULL);
                if (d != EGL_NO_DISPLAY && eglInitialize(d, NULL, NULL)) break;
                gbm_device_destroy(gbm);
                gbm = NULL;
            }
            close(fd);
            fd = -1;
            d = EGL_NO_DISPLAY;
        }
        if (!gbm) d = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    } else {
        d = eglGetPlatformDisplay(EGL_PLATFORM_SURFACELESS_MESA, EGL_DEFAULT_DISPLAY, NULL);
    }
    if ((!gbm && !eglInitialize(d, NULL, NULL)) || !eglBindAPI(EGL_OPENGL_ES_API) ||
        !eglChooseConfig(d, cfgattrs, &config, 1, &count) || !count) {
        fprintf(stderr, "EGL configuration failed (%#x)\n", eglGetError());
        return 1;
    }
    EGLSurface surface = eglCreatePbufferSurface(d, config, size);
    EGLContext ctx = eglCreateContext(d, config, EGL_NO_CONTEXT, ctxattrs);
    if (!surface || !ctx || !eglMakeCurrent(d, surface, surface, ctx)) {
        fprintf(stderr, "EGL context failed (%#x)\n", eglGetError());
        return 1;
    }
    const char *renderer = (const char *)glGetString(GL_RENDERER);
    if (!renderer) return 1;
    printf("GL renderer: %s, %s\n", renderer, glGetString(GL_VERSION));
    int hw = strstr(renderer, "Mali") || strstr(renderer, "Panfrost");
    const GLfloat verts[] = {-.9f,-.9f, .9f,-.9f, 0,.9f};
    GLuint p = glCreateProgram();
    GLuint v = shader(GL_VERTEX_SHADER,
        "attribute vec2 pos; void main() { gl_Position = vec4(pos,0.,1.); }");
    GLuint f = shader(GL_FRAGMENT_SHADER,
        "precision mediump float; void main(){ gl_FragColor=vec4(0.,1.,0.,1.); }");
    glAttachShader(p, v);
    glAttachShader(p, f);
    glBindAttribLocation(p, 0, "pos");
    glLinkProgram(p);
    GLint ok = 0;
    glGetProgramiv(p, GL_LINK_STATUS, &ok);
    if (!ok) return 1;
    glUseProgram(p);
    glViewport(0, 0, 64, 64);
    glClearColor(0, 0, 1, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, verts);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    unsigned char center[4] = {0}, corner[4] = {0};
    glReadPixels(32, 32, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, center);
    glReadPixels(1, 62, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, corner);
    ok = !glGetError() && center[1] == 255 && !center[0] && !center[2]
         && corner[2] == 255 && !corner[0] && !corner[1];
    glDeleteProgram(p);
    glDeleteShader(v);
    glDeleteShader(f);
    eglMakeCurrent(d, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    eglDestroySurface(d, surface);
    eglDestroyContext(d, ctx);
    eglTerminate(d);
    if (gbm) gbm_device_destroy(gbm);
    if (fd >= 0) close(fd);
    printf("GLES2 readback %s\n", ok ? "OK" : "FAILED");
    if (!ok) return 1;
    if (!hw) {
        fprintf(stderr, "No Mali hardware renderer detected\n");
        return 2;
    }
    return 0;
}
