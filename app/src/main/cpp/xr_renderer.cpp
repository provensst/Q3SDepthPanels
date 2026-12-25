#include "xr_renderer.h"
#include <android/log.h>
#include <vector>

#define LOG_TAG "QuestDepthPanels"
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, LOG_TAG, __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, __VA_ARGS__)

namespace {

const char* kPanelVS = R"(#version 320 es
layout(location = 0) in vec3 aPos;
layout(location = 1) in vec2 aUv;

uniform mat4 uVP;
uniform mat4 uModel;

out vec2 vUv;
out vec3 vWorldPos;

void main() {
    vec4 worldPos = uModel * vec4(aPos, 1.0);
    vWorldPos = worldPos.xyz;
    vUv = aUv;
    gl_Position = uVP * worldPos;
}
)";

const char* kPanelFS = R"(#version 320 es
#extension GL_OES_EGL_image_external_essl3 : require
precision highp float;
precision highp sampler2DArray;

in vec2 vUv;
in vec3 vWorldPos;

uniform samplerExternalOES uTex;
uniform int uIsBar;
uniform int uHovered;

uniform sampler2DArray uDepthTex;
uniform mat4 uDepthReproj;
uniform int uDepthEye;
uniform int uDepthEnabled;
uniform int uOccMode; // 0 = Off, 1 = Hard, 2 = Soft, 3 = DebugView
uniform float uDepthBias; // meters
uniform float uNearZ;
uniform float uFarZ;
uniform int uIsInf;

out vec4 fragColor;

float linearizeDepth(float dTex) {
    float d = clamp(dTex, 0.0, 0.99999);
    if (uIsInf == 1) {
        return uNearZ / max(1.0 - d, 0.00001);
    }
    float denom = uFarZ - d * (uFarZ - uNearZ);
    return (uNearZ * uFarZ) / max(denom, 0.00001);
}

float sampleEnvMeters(vec2 uv) {
    float d = texture(uDepthTex, vec3(clamp(uv, 0.0, 1.0), float(uDepthEye))).r;
    return linearizeDepth(d);
}

float computeOcclusion(vec3 worldPos, out float outVirtualMeters, out float outEnvMeters, out float outRawTex) {
    outVirtualMeters = 10.0;
    outEnvMeters = 10.0;
    outRawTex = 1.0;

    if (uDepthEnabled == 0 || uOccMode == 0) {
        return 1.0;
    }

    vec4 depthClip = uDepthReproj * vec4(worldPos, 1.0);
    if (depthClip.w <= 0.0001) {
        return 1.0;
    }
    vec3 ndc = depthClip.xyz / depthClip.w;
    vec2 uv = ndc.xy * 0.5 + 0.5;
    if (uv.x < 0.0 || uv.x > 1.0 || uv.y < 0.0 || uv.y > 1.0) {
        return 1.0;
    }

    float virtualDepthTex = ndc.z * 0.5 + 0.5;
    float virtualMeters = linearizeDepth(virtualDepthTex);
    float rawEnv = texture(uDepthTex, vec3(uv, float(uDepthEye))).r;
    float envMeters = linearizeDepth(rawEnv);

    outVirtualMeters = virtualMeters;
    outEnvMeters = envMeters;
    outRawTex = rawEnv;

    // Positive diffMeters => real hand/object is closer than the virtual panel (in meters)
    float diffMeters = virtualMeters - envMeters;

    if (uOccMode == 1) {
        return (diffMeters > uDepthBias) ? 0.0 : 1.0;
    }

    if (uOccMode == 2) {
        // Soft occlusion with 4 cm feather band and light spatial smoothing
        float softness = 0.04;
        float vis = 1.0 - smoothstep(uDepthBias, uDepthBias + softness, diffMeters);

        vec2 texel = vec2(1.0) / vec2(max(textureSize(uDepthTex, 0).xy, ivec2(1)));
        float sum = vis * 2.0;
        float w = 2.0;
        vec2 offsets[4] = vec2[4](
            vec2(texel.x, 0.0), vec2(-texel.x, 0.0),
            vec2(0.0, texel.y), vec2(0.0, -texel.y)
        );
        for (int i = 0; i < 4; ++i) {
            float nMeters = sampleEnvMeters(uv + offsets[i]);
            float nDiff = virtualMeters - nMeters;
            sum += (1.0 - smoothstep(uDepthBias, uDepthBias + softness, nDiff));
            w += 1.0;
        }
        return sum / w;
    }

    return 1.0;
}

void main() {
    float vM = 10.0;
    float eM = 10.0;
    float rawEnv = 1.0;
    float vis = computeOcclusion(vWorldPos, vM, eM, rawEnv);

    if (uOccMode == 3 && uIsBar == 0) {
        if (uDepthEnabled == 0) {
            fragColor = vec4(0.85, 0.08, 0.08, 0.9);
            return;
        }
        // Bright red = closer real object (hand occludes panel)
        // Grayscale = live Quest 3S depth map distance (near = bright, far = dark)
        float distShade = clamp(1.0 - (eM / 3.5), 0.05, 1.0);
        if (vM - eM > uDepthBias) {
            fragColor = vec4(1.0, 0.15, 0.15, 0.92);
        } else {
            fragColor = vec4(distShade * 0.4, distShade, distShade * 0.65, 0.92);
        }
        return;
    }

    if (vis <= 0.01) {
        discard;
    }

    vec4 col;
    if (uIsBar == 1) {
        vec3 base = (uHovered == 1) ? vec3(0.24, 0.56, 0.98) : vec3(0.14, 0.16, 0.22);
        vec2 p = vUv - vec2(0.5, 0.5);
        float pill = (abs(p.x) < 0.16 && abs(p.y) < 0.14) ? 1.0 : 0.0;
        base = mix(base, vec3(0.92, 0.95, 1.0), pill * 0.75);
        col = vec4(base, 0.92);
    } else {
        vec2 texUv = vec2(vUv.x, 1.0 - vUv.y);
        col = texture(uTex, texUv);
        col.a = 1.0;

        float border = min(min(vUv.x, 1.0 - vUv.x), min(vUv.y, 1.0 - vUv.y));
        if (border < 0.008) {
            vec3 frameCol = (uHovered == 1) ? vec3(0.28, 0.64, 1.0) : vec3(0.28, 0.32, 0.42);
            col.rgb = mix(frameCol, col.rgb, 0.25);
        }
    }

    col.a *= vis;
    col.rgb *= vis;
    fragColor = col;
}
)";

const char* kSolidVS = R"(#version 320 es
layout(location = 0) in vec3 aPos;
uniform mat4 uVP;
uniform mat4 uModel;
void main() {
    gl_Position = uVP * uModel * vec4(aPos, 1.0);
}
)";

const char* kSolidFS = R"(#version 320 es
precision mediump float;
uniform vec4 uColor;
out vec4 fragColor;
void main() {
    fragColor = vec4(uColor.rgb * uColor.a, uColor.a);
}
)";

} // namespace

GLuint XrRenderer::CompileShader(GLenum type, const char* source) {
    GLuint s = glCreateShader(type);
    glShaderSource(s, 1, &source, nullptr);
    glCompileShader(s);
    GLint ok = 0;
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        GLint len = 0;
        glGetShaderiv(s, GL_INFO_LOG_LENGTH, &len);
        std::vector<char> log(len + 1, 0);
        glGetShaderInfoLog(s, len, nullptr, log.data());
        LOGE("Shader compile error: %s", log.data());
        glDeleteShader(s);
        return 0;
    }
    return s;
}

GLuint XrRenderer::LinkProgram(const char* vsSrc, const char* fsSrc) {
    GLuint vs = CompileShader(GL_VERTEX_SHADER, vsSrc);
    GLuint fs = CompileShader(GL_FRAGMENT_SHADER, fsSrc);
    if (!vs || !fs) {
        if (vs) glDeleteShader(vs);
        if (fs) glDeleteShader(fs);
        return 0;
    }
    GLuint p = glCreateProgram();
    glAttachShader(p, vs);
    glAttachShader(p, fs);
    glLinkProgram(p);
    GLint ok = 0;
    glGetProgramiv(p, GL_LINK_STATUS, &ok);
    if (!ok) {
        GLint len = 0;
        glGetProgramiv(p, GL_INFO_LOG_LENGTH, &len);
        std::vector<char> log(len + 1, 0);
        glGetProgramInfoLog(p, len, nullptr, log.data());
        LOGE("Program link error: %s", log.data());
        glDeleteProgram(p);
        p = 0;
    }
    glDeleteShader(vs);
    glDeleteShader(fs);
    return p;
}

bool XrRenderer::Init() {
    panelProgram_ = LinkProgram(kPanelVS, kPanelFS);
    solidProgram_ = LinkProgram(kSolidVS, kSolidFS);
    if (!panelProgram_ || !solidProgram_) {
        LOGE("Failed to initialize OpenGL ES shaders");
        return false;
    }

    uPanelVP_ = glGetUniformLocation(panelProgram_, "uVP");
    uPanelModel_ = glGetUniformLocation(panelProgram_, "uModel");
    uPanelTex_ = glGetUniformLocation(panelProgram_, "uTex");
    uPanelIsBar_ = glGetUniformLocation(panelProgram_, "uIsBar");
    uPanelHovered_ = glGetUniformLocation(panelProgram_, "uHovered");
    uPanelDepthTex_ = glGetUniformLocation(panelProgram_, "uDepthTex");
    uPanelDepthReproj_ = glGetUniformLocation(panelProgram_, "uDepthReproj");
    uPanelDepthEye_ = glGetUniformLocation(panelProgram_, "uDepthEye");
    uPanelDepthEnabled_ = glGetUniformLocation(panelProgram_, "uDepthEnabled");
    uPanelOccMode_ = glGetUniformLocation(panelProgram_, "uOccMode");
    uPanelDepthBias_ = glGetUniformLocation(panelProgram_, "uDepthBias");
    uPanelNearZ_ = glGetUniformLocation(panelProgram_, "uNearZ");
    uPanelFarZ_ = glGetUniformLocation(panelProgram_, "uFarZ");
    uPanelIsInf_ = glGetUniformLocation(panelProgram_, "uIsInf");

    uSolidVP_ = glGetUniformLocation(solidProgram_, "uVP");
    uSolidModel_ = glGetUniformLocation(solidProgram_, "uModel");
    uSolidColor_ = glGetUniformLocation(solidProgram_, "uColor");

    const float quadVerts[] = {
        -0.5f, -0.5f, 0.0f,  0.0f, 0.0f,
         0.5f, -0.5f, 0.0f,  1.0f, 0.0f,
         0.5f,  0.5f, 0.0f,  1.0f, 1.0f,

        -0.5f, -0.5f, 0.0f,  0.0f, 0.0f,
         0.5f,  0.5f, 0.0f,  1.0f, 1.0f,
        -0.5f,  0.5f, 0.0f,  0.0f, 1.0f
    };

    glGenVertexArrays(1, &quadVao_);
    glBindVertexArray(quadVao_);
    glGenBuffers(1, &quadVbo_);
    glBindBuffer(GL_ARRAY_BUFFER, quadVbo_);
    glBufferData(GL_ARRAY_BUFFER, sizeof(quadVerts), quadVerts, GL_STATIC_DRAW);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 5 * sizeof(float), (void*)0);
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 5 * sizeof(float), (void*)(3 * sizeof(float)));

    glGenVertexArrays(1, &lineVao_);
    glBindVertexArray(lineVao_);
    glGenBuffers(1, &lineVbo_);
    glBindBuffer(GL_ARRAY_BUFFER, lineVbo_);
    glBufferData(GL_ARRAY_BUFFER, 6 * sizeof(float), nullptr, GL_DYNAMIC_DRAW);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 3 * sizeof(float), (void*)0);

    glBindVertexArray(0);
    return true;
}

void XrRenderer::Shutdown() {
    if (quadVbo_) glDeleteBuffers(1, &quadVbo_);
    if (quadVao_) glDeleteVertexArrays(1, &quadVao_);
    if (lineVbo_) glDeleteBuffers(1, &lineVbo_);
    if (lineVao_) glDeleteVertexArrays(1, &lineVao_);
    if (panelProgram_) glDeleteProgram(panelProgram_);
    if (solidProgram_) glDeleteProgram(solidProgram_);
    quadVbo_ = quadVao_ = lineVbo_ = lineVao_ = panelProgram_ = solidProgram_ = 0;
}

GLuint XrRenderer::CreateExternalTexture() {
    GLuint tex = 0;
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_EXTERNAL_OES, tex);
    glTexParameteri(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glBindTexture(GL_TEXTURE_EXTERNAL_OES, 0);
    return tex;
}

void XrRenderer::BindDepthTexture(const DepthRenderParams& depth, GLint unit) {
    if (!depth.enabled || depth.textureArrayId == 0) return;
    glActiveTexture(GL_TEXTURE0 + unit);
    glBindTexture(GL_TEXTURE_2D_ARRAY, depth.textureArrayId);
    // Crucial on Qualcomm Adreno (Quest 3S): disable mipmap requirement & shadow compare mode
    glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_COMPARE_MODE, GL_NONE);
}

void XrRenderer::DrawPanel(
    const Mat4& viewProj,
    const Mat4& model,
    GLuint externalTexId,
    bool isGrabBar,
    bool hovered,
    const DepthRenderParams& depth) {

    glUseProgram(panelProgram_);
    glUniformMatrix4fv(uPanelVP_, 1, GL_FALSE, viewProj.m);
    glUniformMatrix4fv(uPanelModel_, 1, GL_FALSE, model.m);
    glUniform1i(uPanelIsBar_, isGrabBar ? 1 : 0);
    glUniform1i(uPanelHovered_, hovered ? 1 : 0);

    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_EXTERNAL_OES, externalTexId);
    glUniform1i(uPanelTex_, 0);

    glUniform1i(uPanelDepthEnabled_, depth.enabled ? 1 : 0);
    glUniform1i(uPanelOccMode_, static_cast<int>(depth.mode));
    glUniform1i(uPanelDepthEye_, depth.eyeIndex);
    glUniform1f(uPanelDepthBias_, depth.depthBias);
    glUniform1f(uPanelNearZ_, depth.nearZ);
    glUniform1f(uPanelFarZ_, depth.farZ);
    glUniform1i(uPanelIsInf_, depth.isInfiniteFar ? 1 : 0);
    glUniformMatrix4fv(uPanelDepthReproj_, 1, GL_FALSE, depth.reprojectionMatrix.m);

    if (depth.enabled && depth.textureArrayId != 0) {
        BindDepthTexture(depth, 1);
        glUniform1i(uPanelDepthTex_, 1);
    }

    glBindVertexArray(quadVao_);
    glDrawArrays(GL_TRIANGLES, 0, 6);
    glBindVertexArray(0);
}

void XrRenderer::DrawLine(
    const Mat4& viewProj,
    const Vec3& start,
    const Vec3& end,
    const float color[4],
    const DepthRenderParams&) {

    const float verts[6] = {
        start.x, start.y, start.z,
        end.x, end.y, end.z
    };
    Mat4 id = Mat4::Identity();
    glUseProgram(solidProgram_);
    glUniformMatrix4fv(uSolidVP_, 1, GL_FALSE, viewProj.m);
    glUniformMatrix4fv(uSolidModel_, 1, GL_FALSE, id.m);
    glUniform4fv(uSolidColor_, 1, color);
    glBindVertexArray(lineVao_);
    glBindBuffer(GL_ARRAY_BUFFER, lineVbo_);
    glBufferSubData(GL_ARRAY_BUFFER, 0, sizeof(verts), verts);
    glLineWidth(3.0f);
    glDrawArrays(GL_LINES, 0, 2);
    glBindVertexArray(0);
}

void XrRenderer::DrawDot(
    const Mat4& viewProj,
    const Vec3& pos,
    float radius,
    const float color[4],
    const DepthRenderParams&) {

    Mat4 model = Mat4::Mul(Mat4::Translation(pos), Mat4::Scale({radius, radius, radius}));
    glUseProgram(solidProgram_);
    glUniformMatrix4fv(uSolidVP_, 1, GL_FALSE, viewProj.m);
    glUniformMatrix4fv(uSolidModel_, 1, GL_FALSE, model.m);
    glUniform4fv(uSolidColor_, 1, color);
    glBindVertexArray(quadVao_);
    glDrawArrays(GL_TRIANGLES, 0, 6);
    glBindVertexArray(0);
}
