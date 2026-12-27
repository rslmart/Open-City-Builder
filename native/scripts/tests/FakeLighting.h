#pragma once
#include <cstdint>
#include <vector>

#include "sc4/LightingManager.h"

// A cISC4LightingManager that does nothing except GetVertexColors (vslot 0xd8), which records its arguments so that a test can check the
// strides and the buffers the model processor passes.
struct FakeLighting : sc4::cISC4LightingManager {
    int refs = 1;
    int calls = 0;
    int count = 0, normalStride = 0, colourStride = 0;
    std::vector<cS3DVector3> normals;
    std::uint8_t colours[4] = {};
    nS3D::Matrix3 rotation;
    const std::uint8_t* coloursPointer = nullptr;

    bool QueryInterface(std::uint32_t, void**) override { return false; }
    std::uint32_t AddRef() override { return std::uint32_t(++refs); }
    std::uint32_t Release() override { return std::uint32_t(--refs); }
    bool Init() override { return true; }
    bool Shutdown() override { return true; }
    float GetTimeOfDay() const override { return 0.0f; }
    bool SetTimeOfDay(float) override { return false; }
    void SetLightingTint(const cS3DVector3&, float) override {}
    void ResetLightingTint() override {}
    bool IsNight() const override { return false; }
    void GetGlobalLight(cS3DVector3* out) const override { if (out) *out = cS3DVector3{1, 1, 1}; }
    bool GetModelLight(s3d::cIS3DModelInstance*, cS3DVector3*) override { return false; }
    void GetTerrainLighting(const cS3DVector3&, std::uint8_t& r, std::uint8_t& g, std::uint8_t& b) override {
        r = g = b = 0;
    }
    cS3DVector3 GetShadowDirection() const override { return cS3DVector3{}; }
    void GetShadowParams(float& strength, float& threshold, cS3DVector3& colour) override {
        strength = threshold = 0.0f;
        colour = cS3DVector3{};
    }
    float GetShadowStrengthFromLocation(const cS3DVector2&) override { return 0.0f; }
    void GetDecalShadowParams(sc4::cISCPropertyHolder*, std::uint32_t& textureID, float& strength, float& threshold,
                              float& size, cS3DVector2& offset, cS3DVector3& colour) override {
        textureID = 0;
        strength = threshold = size = 0.0f;
        offset = cS3DVector2{};
        colour = cS3DVector3{};
    }
    bool CalcShadowProjection(int, const cS3DVector3*, const cS3DVector2*, const cS3DTransform&, cS3DMatrix4*) override {
        return false;
    }
    bool CalcShadowTerrainRect(int, const cS3DVector3*, const cS3DBoundingBox&, cRZRect*) override { return false; }
    cS3DVector3 GetColor() override { return cS3DVector3{}; }
    cS3DVector3 GetColor(const cS3DVector3&) override { return cS3DVector3{}; }
    cS3DVector3 GetColor(const cS3DVector3&, const cS3DVector3&) override { return cS3DVector3{}; }
    void GetColor(std::uint8_t& r, std::uint8_t& g, std::uint8_t& b) override { r = g = b = 0; }
    void GetColor(const cS3DVector3&, std::uint8_t& r, std::uint8_t& g, std::uint8_t& b) override { r = g = b = 0; }
    void GetColor(const cS3DVector3&, const cS3DVector3&, std::uint8_t& r, std::uint8_t& g,
                  std::uint8_t& b) override {
        r = g = b = 0;
    }
    void GetTerrainColor(const cS3DVector3&, const cS3DVector3&, std::uint8_t& r, std::uint8_t& g,
                         std::uint8_t& b) override {
        r = g = b = 0;
    }
    void GetTerrainColorFloor(const cS3DVector3&, const cS3DVector3&, std::uint8_t& r, std::uint8_t& g,
                              std::uint8_t& b) override {
        r = g = b = 0;
    }
    void GetVertexColors(int normalCount, const cS3DVector3* normalData, int normalStrideIn,
                         std::uint8_t* colourData, int colourStrideIn, const nS3D::Matrix3& rotationIn) override {
        ++calls;
        count = normalCount;
        normalStride = normalStrideIn;
        colourStride = colourStrideIn;
        normals.assign(normalData, normalData + normalCount);
        coloursPointer = colourData;
        rotation = rotationIn;
        for (int i = 0; i < 4; ++i) colours[i] = colourData[i];   // the first record's colour
    }
    void GetTerrainVertexColors(int, int, int, const cS3DVector3*, int, std::uint8_t*, int) override {}
};
