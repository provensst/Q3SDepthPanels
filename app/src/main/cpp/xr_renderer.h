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
    float depthBias = 0.02f; // meters (0.02 = 2 cm)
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
    GLuint solidProgram_ = 0;
    GLuint quadVao_ = 0;
    GLuint quadVbo_ = 0;
    GLuint lineVao_ = 0;
    GLuint lineVbo_ = 0;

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
    GLint uPanelNearZ_ = -1;
    GLint uPanelFarZ_ = -1;
    GLint uPanelIsInf_ = -1;

    GLint uSolidVP_ = -1;
    GLint uSolidModel_ = -1;
    GLint uSolidColor_ = -1;
};
