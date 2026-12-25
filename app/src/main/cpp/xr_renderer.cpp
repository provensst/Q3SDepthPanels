#include "xr_renderer.h"
#include <android/log.h>
#include <string>
#include <vector>

#define LOG_TAG "QuestDepthPanels"
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, LOG_TAG, __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, __VA_ARGS__)

namespace {

// Common edge-aware bilateral + halo-erosion GLSL helper shared by panels & Plank game world
const char* kDepthHelperGLSL = R"(
float linearizeDepth(float dTex, float nearZ, float farZ, int isInf) {
    float d = clamp(dTex, 0.0, 0.99999);
    if (isInf == 1) {
        return nearZ / max(1.0 - d, 0.00001);
    }
    float denom = farZ - d * (farZ - nearZ);
    return (nearZ * farZ) / max(denom, 0.00001);
}

// Edge-aware bilinear depth sampling that avoids smearing background depth across finger edges
float sampleEdgeAwareEnvMeters(
    sampler2DArray depthTex,
    vec2 uv,
    int eye,
    float nearZ,
    float farZ,
    int isInf) {

    vec2 texSize = vec2(max(textureSize(depthTex, 0).xy, ivec2(1)));
    vec2 fCoord = uv * texSize - 0.5;
    vec2 base = floor(fCoord);
    vec2 frac = fCoord - base;

    vec2 uv00 = clamp((base + vec2(0.5, 0.5)) / texSize, 0.0, 1.0);
    vec2 uv10 = clamp((base + vec2(1.5, 0.5)) / texSize, 0.0, 1.0);
    vec2 uv01 = clamp((base + vec2(0.5, 1.5)) / texSize, 0.0, 1.0);
    vec2 uv11 = clamp((base + vec2(1.5, 1.5)) / texSize, 0.0, 1.0);

    float d00 = linearizeDepth(texture(depthTex, vec3(uv00, float(eye))).r, nearZ, farZ, isInf);
    float d10 = linearizeDepth(texture(depthTex, vec3(uv10, float(eye))).r, nearZ, farZ, isInf);
    float d01 = linearizeDepth(texture(depthTex, vec3(uv01, float(eye))).r, nearZ, farZ, isInf);
    float d11 = linearizeDepth(texture(depthTex, vec3(uv11, float(eye))).r, nearZ, farZ, isInf);

    // Choose center reference from the nearest bilinear tap for sharp silhouette preservation
    float dMin = min(min(d00, d10), min(d01, d11));
    float dMax = max(max(d00, d10), max(d01, d11));

    // If the texels straddle a strong depth jump (finger vs wall), snap sharply without blending wall into finger
    if (dMax - dMin > 0.14) {
        float bil = mix(mix(d00, d10, frac.x), mix(d01, d11, frac.x), frac.y);
        float w00 = (1.0 - frac.x) * (1.0 - frac.y) * step(d00 - dMin, 0.12);
        float w10 = frac.x * (1.0 - frac.y) * step(d10 - dMin, 0.12);
        float w01 = (1.0 - frac.x) * frac.y * step(d01 - dMin, 0.12);
        float w11 = frac.x * frac.y * step(d11 - dMin, 0.12);
        float sumW = w00 + w10 + w01 + w11;
        return (sumW > 0.001) ? ((d00 * w00 + d10 * w10 + d01 * w01 + d11 * w11) / sumW) : bil;
    }

    return mix(mix(d00, d10, frac.x), mix(d01, d11, frac.x), frac.y);
}

// Halo erosion: trims the puffy outer dilation around fingers in the Quest 3S depth map
// By taking a conservative "farthest neighbor" estimate around the pixel, the false halo melts away!
float computeSharpVisibility(
    sampler2DArray depthTex,
    mat4 reproj,
    int eye,
    vec3 worldPos,
    int occMode,
    float biasMeters,
    float softMeters,
    float haloTrimMeters,
    float maxBodyDist,
    float nearZ,
    float farZ,
    int isInf,
    out float outVM,
    out float outEM) {

    outVM = 10.0;
    outEM = 10.0;
    if (occMode == 0) return 1.0;

    vec4 clip = reproj * vec4(worldPos, 1.0);
    if (clip.w <= 0.0001) return 1.0;
    vec3 ndc = clip.xyz / clip.w;
    vec2 uv = ndc.xy * 0.5 + 0.5;
    if (uv.x < 0.0 || uv.x > 1.0 || uv.y < 0.0 || uv.y > 1.0) return 1.0;

    float vMeters = linearizeDepth(ndc.z * 0.5 + 0.5, nearZ, farZ, isInf);
    float eCenter = sampleEdgeAwareEnvMeters(depthTex, uv, eye, nearZ, farZ, isInf);
    outVM = vMeters;
    outEM = eCenter;

    // Body-only filter (used in Plank game): ignore room walls/tables beyond maxBodyDist
    if (maxBodyDist > 0.0 && eCenter > maxBodyDist) {
        return 1.0;
    }

    // Ignore noisy near-lens artifacts (< 0.18 m)
    if (eCenter < 0.18) {
        return 1.0;
    }

    // Erosion check: sample 8 tight neighbors around the finger silhouette.
    // A real solid finger pixel has neighbors ALSO close to the finger depth.
    // A puffy halo pixel has at least one neighbor at background depth => trim it back!
    vec2 texel = vec2(1.0) / vec2(max(textureSize(depthTex, 0).xy, ivec2(1)));
    float erodeRadius = (haloTrimMeters > 0.001) ? 1.0 : 0.0;
    float eEroded = eCenter;
    if (erodeRadius > 0.0) {
        float n1 = sampleEdgeAwareEnvMeters(depthTex, uv + vec2( texel.x,  0.0), eye, nearZ, farZ, isInf);
        float n2 = sampleEdgeAwareEnvMeters(depthTex, uv + vec2(-texel.x,  0.0), eye, nearZ, farZ, isInf);
        float n3 = sampleEdgeAwareEnvMeters(depthTex, uv + vec2( 0.0,  texel.y), eye, nearZ, farZ, isInf);
        float n4 = sampleEdgeAwareEnvMeters(depthTex, uv + vec2( 0.0, -texel.y), eye, nearZ, farZ, isInf);

        float farN = max(max(n1, n2), max(n3, n4));
        // Blend toward the farthest neighbor only across a real edge jump to shave the thick outline
        float edgeMask = smoothstep(0.06, 0.22, farN - eCenter);
        eEroded = mix(eCenter, farN, edgeMask * clamp(haloTrimMeters * 22.0, 0.0, 0.85));
    }

    float diff = vMeters - (eEroded + haloTrimMeters * 0.4);

    if (occMode == 1) {
        return (diff > biasMeters) ? 0.0 : 1.0;
    }

    // Crisp soft edge (default 1.5 cm instead of 4 cm)
    return 1.0 - smoothstep(biasMeters, biasMeters + max(softMeters, 0.003), diff);
}
)";

const char* kPanelVS = R"(#version 320 es
layout(location = 0) in vec3 aPos;
layout(location = 1) in vec2 aUv;
uniform mat4 uVP;
uniform mat4 uModel;
out vec2 vUv;
out vec3 vWorldPos;
void main() {
    vec4 wp = uModel * vec4(aPos, 1.0);
    vWorldPos = wp.xyz;
    vUv = aUv;
    gl_Position = uVP * wp;
}
)";

const std::string BuildPanelFS() {
    return std::string(R"(#version 320 es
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
uniform int uOccMode;
uniform float uDepthBias;
uniform float uSoftness;
uniform float uHaloTrim;
uniform float uNearZ;
uniform float uFarZ;
uniform int uIsInf;

out vec4 fragColor;
)") + kDepthHelperGLSL + R"(
void main() {
    float vM = 10.0;
    float eM = 10.0;
    float vis = 1.0;
    if (uDepthEnabled == 1) {
        vis = computeSharpVisibility(
            uDepthTex, uDepthReproj, uDepthEye, vWorldPos,
            uOccMode, uDepthBias, uSoftness, uHaloTrim, 0.0,
            uNearZ, uFarZ, uIsInf, vM, eM);
    }

    if (uOccMode == 3 && uIsBar == 0) {
        if (uDepthEnabled == 0) {
            fragColor = vec4(0.85, 0.08, 0.08, 0.9);
            return;
        }
        float shade = clamp(1.0 - (eM / 3.0), 0.05, 1.0);
        vec3 dbg = (vM - eM > uDepthBias)
            ? vec3(1.0, 0.16, 0.16)
            : vec3(shade * 0.35, shade, shade * 0.6);
        fragColor = vec4(dbg * 0.92, 0.92);
        return;
    }

    if (vis <= 0.01) discard;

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
}

const char* kWorldVS = R"(#version 320 es
layout(location = 0) in vec3 aPos;
layout(location = 1) in vec3 aNormal;
uniform mat4 uVP;
uniform mat4 uModel;
out vec3 vWorldPos;
out vec3 vNormal;
void main() {
    vec4 wp = uModel * vec4(aPos, 1.0);
    vWorldPos = wp.xyz;
    vNormal = normalize(mat3(uModel) * aNormal);
    gl_Position = uVP * wp;
}
)";

const std::string BuildWorldFS() {
    return std::string(R"(#version 320 es
precision highp float;
precision highp sampler2DArray;

in vec3 vWorldPos;
in vec3 vNormal;

uniform vec4 uColor;
uniform int uMatType; // 0=building, 1=wood plank, 2=concrete ledge, 3=sky dome
uniform sampler2DArray uDepthTex;
uniform mat4 uDepthReproj;
uniform int uDepthEye;
uniform int uDepthEnabled;
uniform int uOccMode;
uniform float uDepthBias;
uniform float uSoftness;
uniform float uHaloTrim;
uniform float uMaxBodyDist;
uniform float uNearZ;
uniform float uFarZ;
uniform int uIsInf;

out vec4 fragColor;
)") + kDepthHelperGLSL + R"(
float hash21(vec2 p) {
    p = fract(p * vec2(123.34, 456.21));
    p += dot(p, p + 45.32);
    return fract(p.x * p.y);
}

void main() {
    float vM = 10.0;
    float eM = 10.0;
    float vis = 1.0;
    if (uDepthEnabled == 1 && uOccMode != 0) {
        int mode = (uOccMode == 3) ? 2 : uOccMode;
        vis = computeSharpVisibility(
            uDepthTex, uDepthReproj, uDepthEye, vWorldPos,
            mode, uDepthBias, uSoftness, uHaloTrim, uMaxBodyDist,
            uNearZ, uFarZ, uIsInf, vM, eM);
    }

    if (vis <= 0.01) discard;

    vec3 lightDir = normalize(vec3(0.4, 0.9, 0.35));
    float diff = max(dot(normalize(vNormal), lightDir), 0.0);
    vec3 col = uColor.rgb;

    if (uMatType == 1) {
        // Realistic wooden plank grain + side edges
        float grain = sin(vWorldPos.z * 38.0 + sin(vWorldPos.x * 16.0) * 1.4) * 0.5 + 0.5;
        float fine = sin(vWorldPos.x * 140.0) * 0.5 + 0.5;
        vec3 woodA = vec3(0.48, 0.30, 0.16);
        vec3 woodB = vec3(0.32, 0.19, 0.09);
        col = mix(woodA, woodB, grain * 0.65 + fine * 0.25);
        col *= (0.55 + 0.55 * diff);
    } else if (uMatType == 2) {
        // Rooftop concrete tiles
        float tile = abs(sin(vWorldPos.x * 12.0)) * abs(sin(vWorldPos.z * 12.0));
        float speck = hash21(floor(vWorldPos.xz * 25.0)) * 0.08;
        col = vec3(0.34, 0.36, 0.40) + vec3(speck) - vec3(0.05 * step(tile, 0.08));
        col *= (0.5 + 0.55 * diff);
    } else if (uMatType == 0) {
        // Skyscraper with lit apartment/office windows
        col *= (0.45 + 0.55 * diff);
        if (abs(vNormal.y) < 0.5) {
            vec2 winUv = vec2(vWorldPos.x + vWorldPos.z, vWorldPos.y);
            vec2 cell = floor(winUv * vec2(0.45, 0.32));
            vec2 f = fract(winUv * vec2(0.45, 0.32));
            float frame = step(0.18, f.x) * step(f.x, 0.82) * step(0.24, f.y) * step(f.y, 0.78);
            float lit = step(0.58, hash21(cell));
            vec3 winCol = mix(vec3(0.08, 0.12, 0.19), vec3(0.98, 0.84, 0.58), lit);
            col = mix(col, winCol, frame * 0.88);
        }
        // Atmospheric height fog far below the plank
        float fog = clamp((-vWorldPos.y) / 135.0, 0.0, 0.85);
        col = mix(col, vec3(0.11, 0.17, 0.28), fog);
    } else if (uMatType == 3) {
        // Twilight / golden-blue sky void gradient
        float h = clamp((vWorldPos.y + 120.0) / 240.0, 0.0, 1.0);
        col = mix(vec3(0.07, 0.12, 0.22), vec3(0.24, 0.42, 0.68), pow(h, 0.75));
        float horizon = exp(-abs(vWorldPos.y - 8.0) * 0.025);
        col += vec3(0.42, 0.22, 0.12) * horizon * 0.45;
    }

    float a = uColor.a * vis;
    fragColor = vec4(col * a, a);
}
)";
}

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
    std::string pFS = BuildPanelFS();
    std::string wFS = BuildWorldFS();
    panelProgram_ = LinkProgram(kPanelVS, pFS.c_str());
    worldProgram_ = LinkProgram(kWorldVS, wFS.c_str());
    solidProgram_ = LinkProgram(kSolidVS, kSolidFS);
    if (!panelProgram_ || !worldProgram_ || !solidProgram_) {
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
    uPanelSoftness_ = glGetUniformLocation(panelProgram_, "uSoftness");
    uPanelHaloTrim_ = glGetUniformLocation(panelProgram_, "uHaloTrim");
    uPanelNearZ_ = glGetUniformLocation(panelProgram_, "uNearZ");
    uPanelFarZ_ = glGetUniformLocation(panelProgram_, "uFarZ");
    uPanelIsInf_ = glGetUniformLocation(panelProgram_, "uIsInf");

    uWorldVP_ = glGetUniformLocation(worldProgram_, "uVP");
    uWorldModel_ = glGetUniformLocation(worldProgram_, "uModel");
    uWorldColor_ = glGetUniformLocation(worldProgram_, "uColor");
    uWorldMatType_ = glGetUniformLocation(worldProgram_, "uMatType");
    uWorldDepthTex_ = glGetUniformLocation(worldProgram_, "uDepthTex");
    uWorldDepthReproj_ = glGetUniformLocation(worldProgram_, "uDepthReproj");
    uWorldDepthEye_ = glGetUniformLocation(worldProgram_, "uDepthEye");
    uWorldDepthEnabled_ = glGetUniformLocation(worldProgram_, "uDepthEnabled");
    uWorldOccMode_ = glGetUniformLocation(worldProgram_, "uOccMode");
    uWorldDepthBias_ = glGetUniformLocation(worldProgram_, "uDepthBias");
    uWorldSoftness_ = glGetUniformLocation(worldProgram_, "uSoftness");
    uWorldHaloTrim_ = glGetUniformLocation(worldProgram_, "uHaloTrim");
    uWorldMaxBodyDist_ = glGetUniformLocation(worldProgram_, "uMaxBodyDist");
    uWorldNearZ_ = glGetUniformLocation(worldProgram_, "uNearZ");
    uWorldFarZ_ = glGetUniformLocation(worldProgram_, "uFarZ");
    uWorldIsInf_ = glGetUniformLocation(worldProgram_, "uIsInf");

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

    // Unit cube with normals (36 vertices)
    const float cubeVerts[] = {
        // Front (+Z)
        -0.5f,-0.5f, 0.5f,  0, 0, 1,   0.5f,-0.5f, 0.5f,  0, 0, 1,   0.5f, 0.5f, 0.5f,  0, 0, 1,
        -0.5f,-0.5f, 0.5f,  0, 0, 1,   0.5f, 0.5f, 0.5f,  0, 0, 1,  -0.5f, 0.5f, 0.5f,  0, 0, 1,
        // Back (-Z)
         0.5f,-0.5f,-0.5f,  0, 0,-1,  -0.5f,-0.5f,-0.5f,  0, 0,-1,  -0.5f, 0.5f,-0.5f,  0, 0,-1,
         0.5f,-0.5f,-0.5f,  0, 0,-1,  -0.5f, 0.5f,-0.5f,  0, 0,-1,   0.5f, 0.5f,-0.5f,  0, 0,-1,
        // Right (+X)
         0.5f,-0.5f, 0.5f,  1, 0, 0,   0.5f,-0.5f,-0.5f,  1, 0, 0,   0.5f, 0.5f,-0.5f,  1, 0, 0,
         0.5f,-0.5f, 0.5f,  1, 0, 0,   0.5f, 0.5f,-0.5f,  1, 0, 0,   0.5f, 0.5f, 0.5f,  1, 0, 0,
        // Left (-X)
        -0.5f,-0.5f,-0.5f, -1, 0, 0,  -0.5f,-0.5f, 0.5f, -1, 0, 0,  -0.5f, 0.5f, 0.5f, -1, 0, 0,
        -0.5f,-0.5f,-0.5f, -1, 0, 0,  -0.5f, 0.5f, 0.5f, -1, 0, 0,  -0.5f, 0.5f,-0.5f, -1, 0, 0,
        // Top (+Y)
        -0.5f, 0.5f, 0.5f,  0, 1, 0,   0.5f, 0.5f, 0.5f,  0, 1, 0,   0.5f, 0.5f,-0.5f,  0, 1, 0,
        -0.5f, 0.5f, 0.5f,  0, 1, 0,   0.5f, 0.5f,-0.5f,  0, 1, 0,  -0.5f, 0.5f,-0.5f,  0, 1, 0,
        // Bottom (-Y)
        -0.5f,-0.5f,-0.5f,  0,-1, 0,   0.5f,-0.5f,-0.5f,  0,-1, 0,   0.5f,-0.5f, 0.5f,  0,-1, 0,
        -0.5f,-0.5f,-0.5f,  0,-1, 0,   0.5f,-0.5f, 0.5f,  0,-1, 0,  -0.5f,-0.5f, 0.5f,  0,-1, 0
    };

    glGenVertexArrays(1, &cubeVao_);
    glBindVertexArray(cubeVao_);
    glGenBuffers(1, &cubeVbo_);
    glBindBuffer(GL_ARRAY_BUFFER, cubeVbo_);
    glBufferData(GL_ARRAY_BUFFER, sizeof(cubeVerts), cubeVerts, GL_STATIC_DRAW);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 6 * sizeof(float), (void*)0);
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, 6 * sizeof(float), (void*)(3 * sizeof(float)));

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
    if (cubeVbo_) glDeleteBuffers(1, &cubeVbo_);
    if (cubeVao_) glDeleteVertexArrays(1, &cubeVao_);
    if (lineVbo_) glDeleteBuffers(1, &lineVbo_);
    if (lineVao_) glDeleteVertexArrays(1, &lineVao_);
    if (panelProgram_) glDeleteProgram(panelProgram_);
    if (worldProgram_) glDeleteProgram(worldProgram_);
    if (solidProgram_) glDeleteProgram(solidProgram_);
    quadVbo_ = quadVao_ = cubeVbo_ = cubeVao_ = lineVbo_ = lineVao_ = 0;
    panelProgram_ = worldProgram_ = solidProgram_ = 0;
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
    glUniform1f(uPanelSoftness_, depth.softness);
    glUniform1f(uPanelHaloTrim_, depth.haloTrim);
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

void XrRenderer::DrawWorldBox(
    const Mat4& viewProj,
    const Vec3& center,
    const Vec3& size,
    const float color[4],
    int materialType,
    const DepthRenderParams& depth) {

    Mat4 model = Mat4::Mul(Mat4::Translation(center), Mat4::Scale(size));
    glUseProgram(worldProgram_);
    glUniformMatrix4fv(uWorldVP_, 1, GL_FALSE, viewProj.m);
    glUniformMatrix4fv(uWorldModel_, 1, GL_FALSE, model.m);
    glUniform4fv(uWorldColor_, 1, color);
    glUniform1i(uWorldMatType_, materialType);

    glUniform1i(uWorldDepthEnabled_, depth.enabled ? 1 : 0);
    glUniform1i(uWorldOccMode_, static_cast<int>(depth.mode));
    glUniform1i(uWorldDepthEye_, depth.eyeIndex);
    glUniform1f(uWorldDepthBias_, depth.depthBias);
    glUniform1f(uWorldSoftness_, depth.softness);
    glUniform1f(uWorldHaloTrim_, depth.haloTrim);
    glUniform1f(uWorldMaxBodyDist_, depth.maxBodyDist);
    glUniform1f(uWorldNearZ_, depth.nearZ);
    glUniform1f(uWorldFarZ_, depth.farZ);
    glUniform1i(uWorldIsInf_, depth.isInfiniteFar ? 1 : 0);
    glUniformMatrix4fv(uWorldDepthReproj_, 1, GL_FALSE, depth.reprojectionMatrix.m);

    if (depth.enabled && depth.textureArrayId != 0) {
        BindDepthTexture(depth, 1);
        glUniform1i(uWorldDepthTex_, 1);
    }

    glBindVertexArray(cubeVao_);
    glDrawArrays(GL_TRIANGLES, 0, 36);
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
