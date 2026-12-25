#include "render/gd/HostGDriver.h"

#include <atomic>

namespace gd {

namespace {
RendererFacts g_facts;
bool g_softwareRendering = false;
std::atomic<std::uint32_t> g_onlyTexture{0};   // set by whichever thread loads the model, read while drawing
}  // namespace

void SetRendererFacts(const RendererFacts& facts) { g_facts = facts; g_facts.valid = true; }
const RendererFacts& CurrentRendererFacts() { return g_facts; }

void cHostGDriver::SetSoftwareRendering(bool on) { g_softwareRendering = on; }
bool cHostGDriver::SoftwareRendering() { return g_softwareRendering; }
void cHostGDriver::SetDebugOnlyTexture(std::uint32_t id) { g_onlyTexture.store(id, std::memory_order_relaxed); }
std::uint32_t cHostGDriver::DebugOnlyTexture() { return g_onlyTexture.load(std::memory_order_relaxed); }

}  // namespace gd
