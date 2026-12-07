// A lit, textured cube; the same cube drawn into a texture, which is then blended into the top right corner.
// It exercises buffers, vertex arrays, indexed draws, textures, uniforms, depth, culling, blending and render targets.
#include <GLES3/gl3.h>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>

#include "scene.h"

namespace {

const char *kCubeVS = R"(#version 300 es
in vec3 aPosition;
in vec3 aNormal;
in vec2 aUV;
uniform mat4 uMVP;
uniform mat4 uModel;
out vec3 vNormal;
out vec2 vUV;
void main() {
    vNormal = mat3(uModel) * aNormal;
    vUV = aUV;
    gl_Position = uMVP * vec4(aPosition, 1.0);
}
)";
const char *kCubeFS = R"(#version 300 es
precision mediump float;
in vec3 vNormal;
in vec2 vUV;
uniform sampler2D uTexture;
uniform vec3 uLight;
out vec4 color;
void main() {
    float light = 0.3 + 0.7 * max(dot(normalize(vNormal), uLight), 0.0);
    color = vec4(texture(uTexture, vUV).rgb * light, 1.0);
}
)";
const char *kQuadVS = R"(#version 300 es
in vec2 aPosition;
uniform vec4 uRect;
out vec2 vUV;
void main() {
    vUV = aPosition;
    gl_Position = vec4(uRect.xy + aPosition * uRect.zw, 0.0, 1.0);
}
)";
const char *kQuadFS = R"(#version 300 es
precision mediump float;
in vec2 vUV;
uniform sampler2D uTexture;
out vec4 color;
void main() { color = vec4(texture(uTexture, vUV).rgb, 0.9); }
)";

constexpr int kTarget = 256;
GLuint cube_program, quad_program, cube_vao, quad_vao, checker, target_texture, target_fbo, target_depth;
GLint u_mvp, u_model, u_light, u_texture, u_rect, u_quad_texture;

GLuint program(const char *vs, const char *fs, const char *const *attributes, int count) {
    const GLuint v = glCreateShader(GL_VERTEX_SHADER), f = glCreateShader(GL_FRAGMENT_SHADER), p = glCreateProgram();
    glShaderSource(v, 1, &vs, nullptr);
    glShaderSource(f, 1, &fs, nullptr);
    glCompileShader(v);
    glCompileShader(f);
    glAttachShader(p, v);
    glAttachShader(p, f);
    for (int i = 0; i < count; ++i) glBindAttribLocation(p, i, attributes[i]);
    glLinkProgram(p);
    GLint ok = 0;
    glGetProgramiv(p, GL_LINK_STATUS, &ok);
    if (!ok) {
        char log[2048] = {};
        glGetProgramInfoLog(p, sizeof(log), nullptr, log);
        std::fprintf(stderr, "link failed: %s\n", log);
        return 0;
    }
    return p;
}

// column-major, as GL takes them
struct Mat { float m[16]; };
Mat multiply(const Mat &a, const Mat &b) {
    Mat r{};
    for (int c = 0; c < 4; ++c)
        for (int row = 0; row < 4; ++row)
            for (int k = 0; k < 4; ++k) r.m[c * 4 + row] += a.m[k * 4 + row] * b.m[c * 4 + k];
    return r;
}
Mat rotation(float angle, int a, int b) {  // in the plane of axes a and b
    Mat r{{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1}};
    r.m[a * 4 + a] = r.m[b * 4 + b] = std::cos(angle);
    r.m[a * 4 + b] = std::sin(angle);
    r.m[b * 4 + a] = -std::sin(angle);
    return r;
}
Mat perspective(float aspect) {
    const float f = 2.0f, n = 0.5f, z = 20.0f;
    return Mat{{f / aspect, 0, 0, 0, 0, f, 0, 0, 0, 0, (z + n) / (n - z), -1, 0, 0, 2 * z * n / (n - z), 0}};
}

void draw_cube(float aspect, const View &v) {
    const float t = v.spin;
    const Mat model = multiply(rotation(t * 0.7f, 2, 0), rotation(t * 0.4f + 0.5f, 1, 2));
    const Mat back = {{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, -v.distance, 1}};
    const Mat orbit = multiply(rotation(v.pitch, 1, 2), rotation(-v.yaw, 2, 0));
    const Mat place = {{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, v.x, v.y, 0, 1}};
    const Mat mvp = multiply(perspective(aspect), multiply(back, multiply(orbit, multiply(place, model))));
    const float light[3] = {0.40f, 0.55f, 0.73f};
    glEnable(GL_DEPTH_TEST);
    glEnable(GL_CULL_FACE);
    glDisable(GL_BLEND);
    glUseProgram(cube_program);
    glUniformMatrix4fv(u_mvp, 1, GL_FALSE, mvp.m);
    glUniformMatrix4fv(u_model, 1, GL_FALSE, model.m);
    glUniform3fv(u_light, 1, light);
    glUniform1i(u_texture, 0);
    glBindTexture(GL_TEXTURE_2D, checker);
    glBindVertexArray(cube_vao);
    glDrawElements(GL_TRIANGLES, 36, GL_UNSIGNED_SHORT, nullptr);
}

}  // namespace

bool scene_init() {
    const char *cube_attributes[] = {"aPosition", "aNormal", "aUV"}, *quad_attributes[] = {"aPosition"};
    cube_program = program(kCubeVS, kCubeFS, cube_attributes, 3);
    quad_program = program(kQuadVS, kQuadFS, quad_attributes, 1);
    if (!cube_program || !quad_program) return false;
    u_mvp = glGetUniformLocation(cube_program, "uMVP");
    u_model = glGetUniformLocation(cube_program, "uModel");
    u_light = glGetUniformLocation(cube_program, "uLight");
    u_texture = glGetUniformLocation(cube_program, "uTexture");
    u_rect = glGetUniformLocation(quad_program, "uRect");
    u_quad_texture = glGetUniformLocation(quad_program, "uTexture");

    // six faces, four corners each: position, normal, texture coordinate; wound counter-clockwise seen from outside
    float vertices[6 * 4 * 8];
    uint16_t indices[36];
    float *out = vertices;
    for (int face = 0; face < 6; ++face) {
        const int axis = face / 2, u = (axis + 1) % 3, v = (axis + 2) % 3;
        const float sign = face & 1 ? -1.0f : 1.0f;
        const float corner[4][2] = {{0, 0}, {1, 0}, {1, 1}, {0, 1}};
        for (int c = 0; c < 4; ++c, out += 8) {
            std::memset(out, 0, 8 * sizeof(float));
            out[axis] = sign;
            out[u] = (corner[c][0] * 2 - 1) * sign;
            out[v] = corner[c][1] * 2 - 1;
            out[3 + axis] = sign;
            out[6] = corner[c][0];
            out[7] = corner[c][1];
        }
        const int order[6] = {0, 1, 2, 0, 2, 3};
        for (int i = 0; i < 6; ++i) indices[face * 6 + i] = uint16_t(face * 4 + order[i]);
    }
    GLuint buffers[3];
    glGenBuffers(3, buffers);
    glGenVertexArrays(1, &cube_vao);
    glBindVertexArray(cube_vao);
    glBindBuffer(GL_ARRAY_BUFFER, buffers[0]);
    glBufferData(GL_ARRAY_BUFFER, sizeof(vertices), vertices, GL_STATIC_DRAW);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, buffers[1]);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof(indices), indices, GL_STATIC_DRAW);
    for (int i = 0; i < 3; ++i) {
        glEnableVertexAttribArray(i);
        glVertexAttribPointer(i, i == 2 ? 2 : 3, GL_FLOAT, GL_FALSE, 8 * sizeof(float), reinterpret_cast<void *>(uintptr_t(i * 3 * sizeof(float))));
    }
    const float quad[] = {0, 0, 1, 0, 0, 1, 1, 1};
    glGenVertexArrays(1, &quad_vao);
    glBindVertexArray(quad_vao);
    glBindBuffer(GL_ARRAY_BUFFER, buffers[2]);
    glBufferData(GL_ARRAY_BUFFER, sizeof(quad), quad, GL_STATIC_DRAW);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, nullptr);
    glBindVertexArray(0);

    static uint32_t pixels[64 * 64];
    for (int y = 0; y < 64; ++y)
        for (int x = 0; x < 64; ++x) pixels[y * 64 + x] = ((x / 8) ^ (y / 8)) & 1 ? 0xFF30A0F0u : 0xFFF0F0F0u;  // ABGR
    glGenTextures(1, &checker);
    glBindTexture(GL_TEXTURE_2D, checker);
    glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, 64, 64);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 64, 64, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);

    glGenTextures(1, &target_texture);
    glBindTexture(GL_TEXTURE_2D, target_texture);
    glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, kTarget, kTarget);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glGenRenderbuffers(1, &target_depth);
    glBindRenderbuffer(GL_RENDERBUFFER, target_depth);
    glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT24, kTarget, kTarget);
    glGenFramebuffers(1, &target_fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, target_fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, target_texture, 0);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, target_depth);
    const bool complete = glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    return complete;
}

void scene_draw(int width, int height, const View &view) {
    View inset;   // the corner picture: the same cube, spinning the other way, not moved by the controls
    inset.spin = -view.spin;
    glBindFramebuffer(GL_FRAMEBUFFER, target_fbo);
    glViewport(0, 0, kTarget, kTarget);
    glDepthMask(GL_TRUE);
    glClearColor(0.45f, 0.10f, 0.10f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    draw_cube(1.0f, inset);

    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glViewport(0, 0, width, height);
    glClearColor(0.08f, 0.10f, 0.16f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    draw_cube(float(width) / float(height), view);

    glDisable(GL_DEPTH_TEST);
    glDisable(GL_CULL_FACE);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glUseProgram(quad_program);
    const float w = 0.6f * float(height) / float(width);
    glUniform4f(u_rect, 0.96f - w, 0.36f, w, 0.6f);   // top right, in clip coordinates
    glUniform1i(u_quad_texture, 0);
    glBindTexture(GL_TEXTURE_2D, target_texture);
    glBindVertexArray(quad_vao);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
}
