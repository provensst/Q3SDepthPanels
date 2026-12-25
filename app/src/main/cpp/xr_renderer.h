#pragma once

#include <GLES3/gl32.h>
#include <GLES2/gl2ext.h>
#include "math_utils.h"

enum class OcclusionMode : int {
    Off = 0,
    Hard = 1,
    Soft = 2,
    DebugView = 3
};

struct DepthRenderParams {
    bool enabled = false;
    GLuint textureArrayId = 0;
    int eyeIndex = 0;
    OcclusionMode mode = OcclusionMode::Soft;
    float depthBias = 0.035f;   // meters
    float softness = 0.015f;    // meters (crisp edge)
    float haloTrim = 0.018f;    // erosion bias to shave thick background outline behind fingers
    float maxBodyDist = 0.0f;   // > 0 => body-only occlusion (ignore real world farther than this)
    float nearZ = 0.1f;
    float farZ = 100.0f;
    bool isInfiniteFar = false;
    Mat4 reprojectionMatrix = Mat4::Identity();
};

class XrRenderer {
public:
    bool Init();
    void Shutdown();

    GLuint CreateExternalTexture();

    void DrawPanel(
        const Mat4& viewProj,
        const Mat4& model,
        GLuint externalTexId,
        bool isGrabBar,
        bool hovered,
        const DepthRenderParams& depth);

    // 3D world geometry shader with sharp body-only Depth API occlusion (for Plank Walk game)
    void DrawWorldBox(
        const Mat4& viewProj,
        const Vec3& center,
        const Vec3& size,
        const float color[4],
        int materialType, // 0=solid/building, 1=wood plank, 2=concrete ledge, 3=sky/void
        const DepthRenderParams& depth);

    void DrawLine(
        const Mat4& viewProj,
        const Vec3& start,
        const Vec3& end,
        const float color[4],
        const DepthRenderParams& depth);

    void DrawDot(
        const Mat4& viewProj,
        const Vec3& pos,
        float radius,
        const float color[4],
        const DepthRenderParams& depth);

private:
    GLuint CompileShader(GLenum type, const char* source);
    GLuint LinkProgram(const char* vsSrc, const char* fsSrc);
    void BindDepthTexture(const DepthRenderParams& depth, GLint unit);

    GLuint panelProgram_ = 0;
    GLuint worldProgram_ = 0;
    GLuint solidProgram_ = 0;

    GLuint quadVao_ = 0;
    GLuint quadVbo_ = 0;
    GLuint cubeVao_ = 0;
    GLuint cubeVbo_ = 0;
    GLuint lineVao_ = 0;
    GLuint lineVbo_ = 0;

    // Panel uniforms
    GLint uPanelVP_ = -1;
    GLint uPanelModel_ = -1;
    GLint uPanelTex_ = -1;
    GLint uPanelIsBar_ = -1;
    GLint uPanelHovered_ = -1;
    GLint uPanelDepthTex_ = -1;
    GLint uPanelDepthReproj_ = -1;
    GLint uPanelDepthEye_ = -1;
    GLint uPanelDepthEnabled_ = -1;
    GLint uPanelOccMode_ = -1;
    GLint uPanelDepthBias_ = -1;
    GLint uPanelSoftness_ = -1;
    GLint uPanelHaloTrim_ = -1;
    GLint uPanelNearZ_ = -1;
    GLint uPanelFarZ_ = -1;
    GLint uPanelIsInf_ = -1;

    // World uniforms (Plank game)
    GLint uWorldVP_ = -1;
    GLint uWorldModel_ = -1;
    GLint uWorldColor_ = -1;
    GLint uWorldMatType_ = -1;
    GLint uWorldDepthTex_ = -1;
    GLint uWorldDepthReproj_ = -1;
    GLint uWorldDepthEye_ = -1;
    GLint uWorldDepthEnabled_ = -1;
    GLint uWorldOccMode_ = -1;
    GLint uWorldDepthBias_ = -1;
    GLint uWorldSoftness_ = -1;
    GLint uWorldHaloTrim_ = -1;
    GLint uWorldMaxBodyDist_ = -1;
    GLint uWorldNearZ_ = -1;
    GLint uWorldFarZ_ = -1;
    GLint uWorldIsInf_ = -1;

    // Solid uniforms
    GLint uSolidVP_ = -1;
    GLint uSolidModel_ = -1;
    GLint uSolidColor_ = -1;
};
