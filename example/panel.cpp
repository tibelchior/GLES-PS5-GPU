// Text as textured quads: a font atlas, one dynamic vertex buffer, drawn twice (shadow, then the text).
#include <GLES3/gl3.h>

#include <cstdio>
#include <string>
#include <vector>

#include "font.h"
#include "panel.h"

namespace {

const char *kVS = R"(#version 300 es
in vec2 aPosition;   // pixels from the top left
in vec2 aUV;
uniform vec2 uScreen;
uniform vec2 uOffset;
out vec2 vUV;
void main() {
    vUV = aUV;
    vec2 p = (aPosition + uOffset) / uScreen;
    gl_Position = vec4(p.x * 2.0 - 1.0, 1.0 - p.y * 2.0, 0.0, 1.0);
}
)";
const char *kFS = R"(#version 300 es
precision mediump float;
in vec2 vUV;
uniform sampler2D uFont;
uniform vec4 uColour;
out vec4 color;
void main() { color = vec4(uColour.rgb, uColour.a * texture(uFont, vUV).a); }
)";

constexpr int kCellW = 6, kCellH = 9, kColumns = 16, kRows = 8;
GLuint program, vao, buffer, atlas;
GLint u_screen, u_offset, u_font, u_colour;

constexpr struct { uint32_t bit; const char *name; } kButtons[] = {
    {ps5pad::CROSS, "CROSS"}, {ps5pad::CIRCLE, "CIRCLE"}, {ps5pad::SQUARE, "SQUARE"}, {ps5pad::TRIANGLE, "TRIANGLE"},
    {ps5pad::TOUCHPAD, "TOUCHPAD"}, {ps5pad::OPTIONS, "OPTIONS"}, {ps5pad::L3, "L3"}, {ps5pad::R3, "R3"},
    {ps5pad::L1, "L1"}, {ps5pad::R1, "R1"}, {ps5pad::UP, "UP"}, {ps5pad::DOWN, "DOWN"}, {ps5pad::LEFT, "LEFT"},
    {ps5pad::RIGHT, "RIGHT"},
};

std::string compose(const ps5pad::State &pad, uint32_t seen, int fps) {
    std::string held;
    int count = 0, total = 0;
    for (const auto &b : kButtons) {
        if (pad.buttons & b.bit) held += std::string(" ") + b.name;
        count += (seen & b.bit) != 0;
        ++total;
    }
    char text[768];
    std::snprintf(text, sizeof(text),
                  "%s\n"
                  "left %5.2f %5.2f   right %5.2f %5.2f\n"
                  "L2 %.2f   R2 %.2f\n"
                  "held:%s\n"
                  "buttons seen: %d of %d\n"
                  "\n"
                  "LEFT STICK   move cube\n"
                  "RIGHT STICK  camera\n"
                  "R2 / L2      zoom\n"
                  "CROSS        pause\n"
                  "TRIANGLE     reset\n"
                  "OPTIONS      hold to close\n"
                  "\n",
                  pad.connected ? "Controller connected" : "No controller", pad.left_x, pad.left_y, pad.right_x, pad.right_y,
                  pad.l2, pad.r2, held.c_str(), count, total);
    std::string out = text;
    if (fps >= 0) out += std::to_string(fps) + " fps";
    return out;
}

}  // namespace

bool panel_init() {
    const GLuint v = glCreateShader(GL_VERTEX_SHADER), f = glCreateShader(GL_FRAGMENT_SHADER);
    program = glCreateProgram();
    glShaderSource(v, 1, &kVS, nullptr);
    glShaderSource(f, 1, &kFS, nullptr);
    glCompileShader(v);
    glCompileShader(f);
    glAttachShader(program, v);
    glAttachShader(program, f);
    glBindAttribLocation(program, 0, "aPosition");
    glBindAttribLocation(program, 1, "aUV");
    glLinkProgram(program);
    GLint ok = 0;
    glGetProgramiv(program, GL_LINK_STATUS, &ok);
    if (!ok) return false;
    u_screen = glGetUniformLocation(program, "uScreen");
    u_offset = glGetUniformLocation(program, "uOffset");
    u_font = glGetUniformLocation(program, "uFont");
    u_colour = glGetUniformLocation(program, "uColour");

    static uint32_t pixels[kColumns * kCellW * kRows * kCellH];
    for (int c = 0; c < 128; ++c)
        for (int y = 0; y < 8; ++y)
            for (int x = 0; x < 5; ++x)
                if (kFont[c][y] & (0x10 >> x)) pixels[(c / kColumns * kCellH + y) * kColumns * kCellW + c % kColumns * kCellW + x] = 0xFFFFFFFFu;
    glGenTextures(1, &atlas);
    glBindTexture(GL_TEXTURE_2D, atlas);
    glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, kColumns * kCellW, kRows * kCellH);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, kColumns * kCellW, kRows * kCellH, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);

    glGenVertexArrays(1, &vao);
    glBindVertexArray(vao);
    glGenBuffers(1, &buffer);
    glBindBuffer(GL_ARRAY_BUFFER, buffer);
    for (int i = 0; i < 2; ++i) {
        glEnableVertexAttribArray(i);
        glVertexAttribPointer(i, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(float), reinterpret_cast<void *>(uintptr_t(i * 2 * sizeof(float))));
    }
    glBindVertexArray(0);
    return true;
}

void panel_draw(int width, int height, const ps5pad::State &pad, uint32_t seen, int fps) {
    const float scale = height >= 1080 ? float(height / 360) : 2.0f;
    std::vector<float> vertices;
    float x = 20 * scale, y = 14 * scale;
    for (const char c : compose(pad, seen, fps)) {
        if (c == '\n') {
            x = 20 * scale;
            y += 11 * scale;
            continue;
        }
        const float u0 = float(c % kColumns) / kColumns, v0 = float(c / kColumns) / kRows;
        const float u1 = u0 + 5.0f / (kColumns * kCellW), v1 = v0 + 8.0f / (kRows * kCellH);
        const float x1 = x + 5 * scale, y1 = y + 8 * scale;
        const float quad[] = {x, y, u0, v0, x, y1, u0, v1, x1, y, u1, v0, x1, y, u1, v0, x, y1, u0, v1, x1, y1, u1, v1};
        if (c != ' ') vertices.insert(vertices.end(), quad, quad + 24);
        x += 6 * scale;
    }

    glDisable(GL_DEPTH_TEST);
    glDisable(GL_CULL_FACE);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glUseProgram(program);
    glUniform2f(u_screen, float(width), float(height));
    glUniform1i(u_font, 0);
    glBindTexture(GL_TEXTURE_2D, atlas);
    glBindVertexArray(vao);
    glBindBuffer(GL_ARRAY_BUFFER, buffer);
    glBufferData(GL_ARRAY_BUFFER, GLsizeiptr(vertices.size() * sizeof(float)), vertices.data(), GL_STREAM_DRAW);
    const int count = int(vertices.size() / 4);
    glUniform2f(u_offset, scale, scale);
    glUniform4f(u_colour, 0.0f, 0.0f, 0.0f, 0.8f);
    glDrawArrays(GL_TRIANGLES, 0, count);
    glUniform2f(u_offset, 0.0f, 0.0f);
    glUniform4f(u_colour, 0.95f, 0.96f, 1.0f, 1.0f);
    glDrawArrays(GL_TRIANGLES, 0, count);
    glBindVertexArray(0);
}
