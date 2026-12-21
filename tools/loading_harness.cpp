// SPDX-License-Identifier: GPL-3.0-or-later
// Offline render harness for the loading scene (#218): draws headless/loading_scene.glsl at
// 1920x1080 for a given loading state and optional card texture, and writes a PNG. It runs on
// the host with no console: OpenGL 4.1 core through CGL on macOS, or Mesa's surfaceless EGL on
// Linux (the script tools/loading-harness.sh sets the software renderer there).
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#if defined(__APPLE__)
#define GL_SILENCE_DEPRECATION
#include <OpenGL/OpenGL.h>
#include <OpenGL/gl3.h>
#else
#define GL_GLEXT_PROTOTYPES 1
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GL/gl.h>
#include <GL/glext.h>
#endif

#define STB_IMAGE_IMPLEMENTATION
#include "stb_image.h"
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "stb_image_write.h"
#define STB_TRUETYPE_IMPLEMENTATION
#include "loading_card.h"
#include "loading_fade.h"

namespace {

constexpr int kWidth = 1920;
constexpr int kHeight = 1080;

[[noreturn]] void Die(const std::string& what) {
    std::fprintf(stderr, "loading-harness: %s\n", what.c_str());
    std::exit(1);
}

std::string Slurp(const std::string& path) {
    std::ifstream file(path, std::ios::binary);
    if (!file) Die("cannot read " + path);
    std::stringstream text;
    text << file.rdbuf();
    return text.str();
}

struct Options {
    std::string shaders = "headless";
    std::string out;
    std::string texture;
    std::string cover;
    std::string position;
    std::string font;
    std::string state = "2,450,0,0,0";
    float seconds = 6.0f;
    bool fade = false;
    bool calm = false;
};

Options ParseOptions(int argc, char** argv) {
    Options options;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        auto value = [&](const char* name) -> std::string {
            if (i + 1 >= argc) Die(std::string("missing value for ") + name);
            return argv[++i];
        };
        if (arg == "--shaders") {
            options.shaders = value("--shaders");
        } else if (arg == "--out") {
            options.out = value("--out");
        } else if (arg == "--texture") {
            options.texture = value("--texture");
        } else if (arg == "--cover") {
            options.cover = value("--cover");
        } else if (arg == "--position") {
            options.position = value("--position");
        } else if (arg == "--font") {
            options.font = value("--font");
        } else if (arg == "--state") {
            options.state = value("--state");
        } else if (arg == "--seconds") {
            const std::string text = value("--seconds");
            char* end = nullptr;
            options.seconds = std::strtof(text.c_str(), &end);
            if (end == text.c_str() || *end != '\0')
                Die("--seconds needs a number, got " + text);
        } else if (arg == "--fade") {
            options.fade = true;
        } else if (arg == "--calm") {
            options.calm = true;
        } else if (arg == "--help" || arg == "-h") {
            std::printf(
                "usage: loading-harness [--shaders DIR] [--state STEP,PROGRESS,BUILT,TOTAL,ELAPSED]\n"
                "                       [--seconds S] [--texture CARD.png] [--fade] [--calm] --out RENDER.png\n");
            std::exit(0);
        } else {
            Die("unknown argument " + arg);
        }
    }
    if (options.out.empty()) Die("--out is required");
    return options;
}

std::array<std::uint32_t, 24> ParseState(const std::string& text) {
    std::array<std::uint32_t, 24> state{};
    std::stringstream stream(text);
    for (int i = 0; i < 5; ++i) {
        std::string part;
        if (!std::getline(stream, part, ',')) Die("--state needs five numbers, got " + text);
        char* end = nullptr;
        const unsigned long value = std::strtoul(part.c_str(), &end, 10);
        if (part.empty() || end == part.c_str() || *end != '\0')
            Die("--state has a part that is not a number: " + part);
        state[i] = static_cast<std::uint32_t>(value);
    }
    std::string extra;
    if (std::getline(stream, extra, ',')) Die("--state has more than five numbers: " + text);
    return state;
}

GLuint CompileShader(GLenum type, const std::string& source) {
    const GLuint shader = glCreateShader(type);
    const char* text = source.c_str();
    glShaderSource(shader, 1, &text, nullptr);
    glCompileShader(shader);
    GLint ok = 0;
    glGetShaderiv(shader, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[4096]{};
        glGetShaderInfoLog(shader, sizeof(log), nullptr, log);
        Die(std::string(type == GL_VERTEX_SHADER ? "vertex" : "fragment") +
            " shader compile failed: " + log);
    }
    return shader;
}

void MakeContext() {
#if defined(__APPLE__)
    const CGLPixelFormatAttribute attributes[] = {
        kCGLPFAOpenGLProfile,
        static_cast<CGLPixelFormatAttribute>(kCGLOGLPVersion_3_2_Core),
        kCGLPFAAllowOfflineRenderers,
        static_cast<CGLPixelFormatAttribute>(0),
    };
    CGLPixelFormatObj format = nullptr;
    GLint count = 0;
    if (CGLChoosePixelFormat(attributes, &format, &count) != kCGLNoError || !format)
        Die("no CGL pixel format for an offscreen OpenGL context");
    CGLContextObj context = nullptr;
    const CGLError error = CGLCreateContext(format, nullptr, &context);
    CGLDestroyPixelFormat(format);
    if (error != kCGLNoError || !context) Die("cannot create a CGL context");
    CGLSetCurrentContext(context);
#else
    auto get_platform_display =
        reinterpret_cast<PFNEGLGETPLATFORMDISPLAYEXTPROC>(eglGetProcAddress("eglGetPlatformDisplayEXT"));
    EGLDisplay display = EGL_NO_DISPLAY;
#ifdef EGL_PLATFORM_SURFACELESS_MESA
    if (get_platform_display) {
        display = get_platform_display(EGL_PLATFORM_SURFACELESS_MESA, EGL_DEFAULT_DISPLAY, nullptr);
    }
#endif
    if (display == EGL_NO_DISPLAY) display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    if (display == EGL_NO_DISPLAY) Die("no EGL display");
    EGLint major = 0, minor = 0;
    if (!eglInitialize(display, &major, &minor)) Die("eglInitialize failed");
    if (!eglBindAPI(EGL_OPENGL_API)) Die("eglBindAPI(EGL_OPENGL_API) failed");

    const EGLint config_attributes[] = {
        EGL_SURFACE_TYPE, EGL_PBUFFER_BIT,
        EGL_RENDERABLE_TYPE, EGL_OPENGL_BIT,
        EGL_RED_SIZE, 8,
        EGL_GREEN_SIZE, 8,
        EGL_BLUE_SIZE, 8,
        EGL_ALPHA_SIZE, 8,
        EGL_NONE,
    };
    EGLConfig config = nullptr;
    EGLint config_count = 0;
    if (!eglChooseConfig(display, config_attributes, &config, 1, &config_count) ||
        config_count == 0) {
        const EGLint surfaceless_attributes[] = {
            EGL_RENDERABLE_TYPE, EGL_OPENGL_BIT,
            EGL_RED_SIZE, 8,
            EGL_GREEN_SIZE, 8,
            EGL_BLUE_SIZE, 8,
            EGL_ALPHA_SIZE, 8,
            EGL_NONE,
        };
        if (!eglChooseConfig(display, surfaceless_attributes, &config, 1, &config_count) ||
            config_count == 0) {
            Die("no EGL config for an offscreen OpenGL context");
        }
    }
    const EGLint context_attributes[] = {
        EGL_CONTEXT_MAJOR_VERSION, 3,
        EGL_CONTEXT_MINOR_VERSION, 3,
        EGL_CONTEXT_OPENGL_PROFILE_MASK, EGL_CONTEXT_OPENGL_CORE_PROFILE_BIT,
        EGL_NONE,
    };
    EGLContext context = eglCreateContext(display, config, EGL_NO_CONTEXT, context_attributes);
    if (context == EGL_NO_CONTEXT) Die("cannot create an EGL OpenGL 3.3 core context");

    EGLSurface surface = EGL_NO_SURFACE;
    const EGLint surface_attributes[] = {
        EGL_WIDTH, 1,
        EGL_HEIGHT, 1,
        EGL_NONE,
    };
    surface = eglCreatePbufferSurface(display, config, surface_attributes);
    if (surface == EGL_NO_SURFACE) {
        // Surfaceless contexts (EGL_KHR_surfaceless_context) draw into our offscreen FBO.
        if (!eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, context))
            Die("eglMakeCurrent failed");
    } else if (!eglMakeCurrent(display, surface, surface, context)) {
        Die("eglMakeCurrent failed");
    }
#endif
}

} // namespace

int main(int argc, char** argv) {
    const Options options = ParseOptions(argc, argv);
    const auto state = ParseState(options.state);
    MakeContext();

    const std::string vertex_source =
        "#version 330 core\n"
        "void main(){vec2 p=vec2((gl_VertexID<<1)&2,gl_VertexID&2);"
        "gl_Position=vec4(p*2.0-1.0,0.0,1.0);}\n";
    const std::string fragment_source =
        "#version 330 core\n" + Slurp(options.shaders + "/loading_text.glsl") +
        Slurp(options.shaders + "/loading_scene.glsl") +
        "uniform vec2 size; uniform float seconds; uniform uint state[24];\n"
        "uniform sampler2D backdrop; uniform int has_backdrop; uniform float fade_in; "
        "uniform float settle; out vec4 color;\n"
        "void main(){ color = vec4(loading_scene(gl_FragCoord.xy, size, seconds, state, "
        "backdrop, has_backdrop != 0, fade_in, settle), 1.0); }\n";

    std::vector<unsigned char> texture_pixels;
    if (!options.texture.empty()) {
        int width = 0, height = 0, channels = 0;
        stbi_uc* pixels =
            stbi_load(options.texture.c_str(), &width, &height, &channels, STBI_rgb_alpha);
        if (!pixels) Die("cannot read texture " + options.texture);
        if (width != kWidth || height != kHeight) {
            stbi_image_free(pixels);
            Die("texture " + options.texture + " must be 1920x1080, got " +
                std::to_string(width) + "x" + std::to_string(height));
        }
        texture_pixels.assign(pixels, pixels + size_t(kWidth) * kHeight * 4);
        stbi_image_free(pixels);
    }

    if (!options.cover.empty()) {
        if (!options.texture.empty()) Die("--cover and --texture cannot both be given");
        if (!Eden::LoadingCard::Enabled()) Die("--cover needs EDEN_LOADING_CARD=1");
        int width = 0, height = 0, channels = 0;
        stbi_uc* cover = stbi_load(options.cover.c_str(), &width, &height, &channels, STBI_rgb_alpha);
        if (!cover) Die("cannot read cover " + options.cover);
        Eden::LoadingCard::Input input;
        input.cover_rgba.assign(cover, cover + size_t(width) * height * 4);
        input.cover_width = width;
        input.cover_height = height;
        stbi_image_free(cover);
        if (!Eden::Igdb::ReadFacts(options.cover, &input.facts))
            Die("no facts cache next to " + options.cover);
        if (!options.position.empty()) {
            const size_t slash = options.position.find('/');
            if (slash == std::string::npos) Die("--position needs N/TOTAL");
            input.index = std::atoi(options.position.substr(0, slash).c_str());
            input.total = std::atoi(options.position.substr(slash + 1).c_str());
        }
        const std::string font_path =
            options.font.empty() ? options.shaders + "/../third_party/fonts/Montserrat-Medium.ttf"
                                 : options.font;
        const std::string font_bytes = Slurp(font_path);
        input.font.assign(font_bytes.begin(), font_bytes.end());
        texture_pixels = Eden::LoadingCard::Compose(input);
        if (texture_pixels.size() != size_t(kWidth) * kHeight * 4) Die("the card did not compose");
    }

    const GLuint program = glCreateProgram();
    const GLuint vertex = CompileShader(GL_VERTEX_SHADER, vertex_source);
    const GLuint fragment = CompileShader(GL_FRAGMENT_SHADER, fragment_source);
    glAttachShader(program, vertex);
    glAttachShader(program, fragment);
    glLinkProgram(program);
    glDeleteShader(vertex);
    glDeleteShader(fragment);
    GLint linked = 0;
    glGetProgramiv(program, GL_LINK_STATUS, &linked);
    if (!linked) {
        char log[4096]{};
        glGetProgramInfoLog(program, sizeof(log), nullptr, log);
        Die(std::string("program link failed: ") + log);
    }

    GLuint framebuffer = 0;
    GLuint color = 0;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    glGenTextures(1, &color);
    glBindTexture(GL_TEXTURE_2D, color);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, kWidth, kHeight, 0, GL_RGBA, GL_UNSIGNED_BYTE,
                 nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, color, 0);
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
        Die("framebuffer is not complete");

    GLuint card = 0;
    if (!texture_pixels.empty()) {
        glGenTextures(1, &card);
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, card);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, kWidth, kHeight, 0, GL_RGBA, GL_UNSIGNED_BYTE,
                     texture_pixels.data());
    }

    GLuint vao = 0;
    glGenVertexArrays(1, &vao);
    glBindVertexArray(vao);
    glUseProgram(program);
    glViewport(0, 0, kWidth, kHeight);
    glDisable(GL_BLEND);
    glUniform2f(glGetUniformLocation(program, "size"), float(kWidth), float(kHeight));
    const float seconds = options.seconds + (options.calm ? float(Eden::LoadingFade::kCalmSeconds) : 0.0f);
    glUniform1f(glGetUniformLocation(program, "seconds"), seconds);
    glUniform1f(glGetUniformLocation(program, "fade_in"),
                float(Eden::LoadingFade::FadeInSeconds(options.fade)));
    glUniform1f(glGetUniformLocation(program, "settle"),
                float(Eden::LoadingFade::SettleOffsetAt(options.fade, seconds)));
    glUniform1uiv(glGetUniformLocation(program, "state[0]"), state.size(), state.data());
    glUniform1i(glGetUniformLocation(program, "backdrop"), 0);
    glUniform1i(glGetUniformLocation(program, "has_backdrop"), card ? 1 : 0);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glFinish();
    const GLenum error = glGetError();
    if (error != GL_NO_ERROR)
        Die("OpenGL error " + std::to_string(error) + " while drawing the loading scene");

    std::vector<unsigned char> pixels(size_t(kWidth) * kHeight * 4);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glReadPixels(0, 0, kWidth, kHeight, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
    std::vector<unsigned char> flipped(pixels.size());
    for (int y = 0; y < kHeight; ++y) {
        std::memcpy(&flipped[size_t(y) * kWidth * 4],
                    &pixels[size_t(kHeight - 1 - y) * kWidth * 4], size_t(kWidth) * 4);
    }
    if (!stbi_write_png(options.out.c_str(), kWidth, kHeight, 4, flipped.data(), kWidth * 4))
        Die("cannot write " + options.out);
    std::printf("wrote %s\n", options.out.c_str());
    return 0;
}
