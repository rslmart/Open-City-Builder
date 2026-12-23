// What a class with a kept draw (sc4/KeptDraw.h) says its draw depends on. A change it does not name would leave a stale picture.
#pragma once
#include <string>

#include "fake_gdriver.h"
#include "sc4/KeptDraw.h"
#include "sc4/Occupant.h"

namespace sc4test {

inline std::uint64_t KeptState(IKeptDraw& model, const SC4DrawContext& context) {   // 0: written down for every picture
    struct Models final : IMoverModels {   // every model is a plain one without meshes
        s3d::cS3DMeshAndMaterial none;
        const s3d::cS3DMeshAndMaterial* PlainRecords(s3d::cIS3DModelInstance*) override { return &none; }
        scene::MoverResource* Take(s3d::cIS3DModelInstance*, const s3d::cS3DMeshAndMaterial&) override { return nullptr; }
        void Free(scene::MoverResource*) override {}
        bool IsSprite(s3d::cIS3DModelInstance*) override { return false; }
        bool ReadSprite(s3d::cIS3DModelInstance*, SC4DrawContext&, bool, scene::Sprite&) override { return false; }
    } models;
    DrawState state(models);
    return model.AddDrawState(context, state) ? state.Value() : 0;
}
// True: the change moves the state.
template <class Change>
bool Moves(IKeptDraw& model, const SC4DrawContext& context, Change&& change) {
    const std::uint64_t before = KeptState(model, context);
    change();
    const std::uint64_t after = KeptState(model, context);
    return before != 0 && after != 0 && before != after;
}
// True: the change moves the state and tells it for `shown`, the model the renderer has (s3d::LookChanged): a record is not looked at
// again without. Made by whoever changes the model, not by a new view or texture.
template <class Change>
bool Tells(IKeptDraw& model, s3d::cIS3DModelInstance& shown, const SC4DrawContext& context, Change&& change) {
    static s3d::cIS3DModelInstance* watched;
    static int told;
    watched = &shown;
    told = 0;
    shown.SetCustomData(&told);
    s3d::lookListener = [](s3d::cIS3DModelInstance* changed) { told += changed == watched; };
    const bool moved = Moves(model, context, change);
    s3d::lookListener = nullptr;
    shown.SetCustomData(nullptr);
    return moved && told != 0;
}
// An occupant's one model, for the occupants that draw through a model of their own.
struct OneModel final : sc4::cISC43DPlaceableObject {
    explicit OneModel(s3d::cIS3DModelInstance& model) : model(reinterpret_cast<sc4::cIS3DModelInstance*>(&model)) {}
    sc4::cIS3DModelInstance* model;
    std::uint32_t references = 1;
    bool QueryInterface(std::uint32_t, void**) override { return false; }
    std::uint32_t AddRef() override { return ++references; }
    std::uint32_t Release() override { return --references; }
    int GetModelCount() override { return 1; }
    std::uint32_t GetModels(sc4::cIS3DModelInstance** out, std::uint32_t& count) override {
        out[0] = model;
        return count = 1;
    }
    bool AddModel(sc4::cIS3DModelInstance*) override { return false; }
    bool RemoveModel(sc4::cIS3DModelInstance*) override { return false; }
    bool AddOverlay(std::uint32_t) override { return false; }
    void SetVisibility(bool) override {}
    void SetOverlaysVisible(bool) override {}
    bool IsVisible() const override { return true; }
    void RemoveAll() override {}
    std::uint32_t GetZoomLevelsCreatedFor() const override { return 0; }
    void SetZoomLevelsCreatedFor(std::uint32_t) override {}
    std::uint32_t GetRotationsCreatedFor() const override { return 0; }
    void SetRotationsCreatedFor(std::uint32_t) override {}
};

// What reaches the driver, every vertex of a draw with it.
struct CallLog final : FakeGDriver {
    std::string log;
    const std::byte* vertices = nullptr;
    int stride = 0;
    template <class T>
    void Add(char name, const T* values, std::size_t count) {
        log += name;
        log.append(reinterpret_cast<const char*>(values), count * sizeof(T));
    }
    template <class... T>
    void Call(char name, T... values) { log += name; (Add(' ', &values, 1), ...); }
    int VertexFormatStride(gd::eGDVertexFormat format) const override { return format == 2 ? 20 : 24; }
    void InterleavedArrays(gd::eGDVertexFormat format, int, const void* data) override {
        vertices = static_cast<const std::byte*>(data);
        stride = VertexFormatStride(format);
    }
    void DrawArrays(gd::eGDPrimType primitive, int first, int count) override {
        Call('D', primitive, count);
        Add('v', vertices + first * stride, static_cast<std::size_t>(count * stride));
    }
    void DrawElements(gd::eGDPrimType primitive, int count, gd::eGDType, const void* indices) override {
        Call('D', primitive, count);
        for (int i = 0; i < count; ++i) Add('v', vertices + static_cast<const std::uint16_t*>(indices)[i] * stride, static_cast<std::size_t>(stride));
    }
    void SetTexture(std::uint32_t texture, std::uint32_t stage) override { Call('T', texture, stage); }
    void Enable(gd::eGDDriverState what) override { Call('E', what); }
    void Disable(gd::eGDDriverState what) override { Call('e', what); }
    void BlendFunc(gd::eGDBlend from, gd::eGDBlend to) override { Call('B', from, to); }
    void AlphaFunc(gd::eGDTestFunc function, float reference) override { Call('A', function, reference); }
    void DepthFunc(gd::eGDTestFunc function) override { Call('Z', function); }
    void DepthMask(bool on) override { Call('M', on); }
    void TexParameter(gd::eGDTextureTarget, gd::eGDTextureParamType what, gd::eGDTextureParam value) override { Call('P', what, value); }
    void ColorMultiplier(float r, float g, float b) override { Call('C', r, g, b); }
    void AlphaMultiplier(float a) override { Call('a', a); }
    void LoadMatrix(const float* matrix) override { Add('m', matrix, 16); }
    void TexStageMatrix(const float* matrix, std::uint32_t, std::uint32_t, gd::eGDTexMatFlags) override { Add('t', matrix, matrix ? 16 : 0); }
};
// The driver's calls of one draw at this zoom; kept: written down on a tape first and played from it, `after` has run in between.
template <class After = void (*)()>
std::string Calls(s3d::cIS3DModelInstance& model, int zoom, bool kept, bool highlight = false, After&& after = [] {}) {
    CallLog driver;
    SC4DrawContext context, recorder;
    for (SC4DrawContext* c : {&context, &recorder}) {
        c->SetDriver(&driver);
        c->Init();
        c->SetZoomAndRotation(zoom, 0);
    }
    driver.log.clear();
    if (!kept) {
        model.Draw(&context, highlight);
        return driver.log;
    }
    SC4DrawContext::Tape tape;
    recorder.RecordOn(&tape, false);
    model.Draw(&recorder, highlight);
    recorder.RecordOn(nullptr);
    if (!driver.log.empty()) return "drew while it was written down";
    after();
    tape.Play(context, {0, tape.End()});
    return driver.log;
}

}  // namespace sc4test
