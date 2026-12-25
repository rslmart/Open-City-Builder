// cSC4Tank — the U-Drive-It tank's pure parts: the class id, the barrel's pitch and velocity clamps under the barrel keys
// (5 / 6 / 11 / 12), the velocity step of command 9 and its wrap, the turret angle brought into [0, 2pi], the dashboard dials
// it writes into the drive state, and the record (version 2 + the turret / barrel indices; version 3 refused). No hosts:
// the vehicle's own command translation answers false without its host, after the tank's part ran.
#include <cmath>
#include <cstdint>
#include <cstdio>

#include "rz/PortMemoryStreams.h"
#include "sc4/AutomataStates.h"
#include "sc4/Tank.h"

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)
#define CHECK_NEAR(a, b) do { if (!(std::fabs((a) - (b)) <= 1e-4f)) { \
    std::printf("FAIL line %d: %s == %f, expected %f\n", __LINE__, #a, static_cast<double>(a), static_cast<double>(b)); \
    ++failures; } } while (0)

using namespace sc4;

namespace {

// One translation with command `command` held `held` ms longer than at the last translation.
void Hold(cSC4Tank& tank, tAutomataStatePlayerDrive& state, int command, float held) {
    for (int i = 0; i < 13; ++i) state.history[i] = -1.0f;
    state.previous[command] = 0.0f;
    state.history[command] = held;
    tank.TranslatePlayerDriveCommands(&state, 16.0f);
}

void TestIdentity() {
    cSC4Tank tank;
    CHECK(tank.GetGZCLSID() == 0xebe0dcad);
    CHECK(tank.SavedTurretIndex() == -1);
    CHECK(tank.SavedBarrelIndex() == -1);
    CHECK(!tank.Driven());
}

void TestBarrelPitchClamps() {
    cSC4Tank tank;
    tAutomataStatePlayerDrive state;
    tank.SetBarrelPitch(0.2f);
    Hold(tank, state, 5, 100.0f);                     // up: 100 ms * 0.0005 * 0.5
    CHECK_NEAR(tank.BarrelPitch(), 0.225f);
    CHECK(tank.Driven());
    CHECK_NEAR(state.barrelPitch[2], 0.225f);
    Hold(tank, state, 5, 1000.0f);                    // past the top: 0.4
    CHECK_NEAR(tank.BarrelPitch(), kTankBarrelMaxUpwardPitch);
    Hold(tank, state, 6, 200.0f);                     // down: -200 * 0.0005 * 0.5
    CHECK_NEAR(tank.BarrelPitch(), 0.35f);
    Hold(tank, state, 6, 5000.0f);                    // past the bottom: 0
    CHECK_NEAR(tank.BarrelPitch(), kTankBarrelMinUpwardPitch);
    // a held time that did not grow moves nothing
    state.previous[5] = 300.0f;
    state.history[5] = 300.0f;
    tank.TranslatePlayerDriveCommands(&state, 16.0f);
    CHECK_NEAR(tank.BarrelPitch(), 0.0f);
}

void TestBarrelVelocityClamps() {
    cSC4Tank tank;
    tAutomataStatePlayerDrive state;
    tank.SetBarrelVelocity(65.0f);
    Hold(tank, state, 11, 500.0f);                    // power up: 500 * 0.02
    CHECK_NEAR(tank.BarrelVelocity(), 75.0f);
    CHECK_NEAR(state.barrelVelocity[2], 75.0f);
    Hold(tank, state, 11, 10000.0f);                  // the top: 100
    CHECK_NEAR(tank.BarrelVelocity(), kTankBarrelMaxVelocity);
    Hold(tank, state, 12, 250.0f);                    // power down: -250 * 0.02
    CHECK_NEAR(tank.BarrelVelocity(), 95.0f);
    Hold(tank, state, 12, 10000.0f);                  // the bottom: 30
    CHECK_NEAR(tank.BarrelVelocity(), kTankBarrelMinVelocity);
}

void TestVelocityStep() {
    cSC4Tank tank;
    tAutomataStatePlayerDrive state;
    tank.SetBarrelVelocity(65.0f);
    Hold(tank, state, 9, 249.0f);                     // not held long enough
    CHECK_NEAR(tank.BarrelVelocity(), 65.0f);
    Hold(tank, state, 9, 250.0f);                     // +5, and the held time starts over
    CHECK_NEAR(tank.BarrelVelocity(), 70.0f);
    CHECK_NEAR(state.history[9], 0.0f);
    tank.SetBarrelVelocity(98.0f);
    Hold(tank, state, 9, 300.0f);                     // past the top: back to the minimum
    CHECK_NEAR(tank.BarrelVelocity(), kTankBarrelMinVelocity);
}

void TestTurretAngleAndDials() {
    cSC4Tank tank;
    tAutomataStatePlayerDrive state;
    tank.SetTurretAngle(7.0f);
    state.mouseX214 = 120;
    state.mouseY218 = 45;
    tank.TranslatePlayerDriveCommands(&state, 16.0f);
    CHECK_NEAR(tank.TurretAngle(), 7.0f - 6.2831855f);
    CHECK_NEAR(state.barrelTurn[2], 6.2831855f - (7.0f - 6.2831855f));
    tank.SetTurretAngle(-1.0f);
    tank.TranslatePlayerDriveCommands(&state, 16.0f);
    CHECK_NEAR(tank.TurretAngle(), 6.2831855f - 1.0f);
    // no view to pick from: command 8 leaves the turret where it is
    state.history[8] = 10.0f;
    tank.TranslatePlayerDriveCommands(&state, 16.0f);
    CHECK_NEAR(tank.TurretAngle(), 6.2831855f - 1.0f);
}

void TestEnterStateDials() {
    cSC4Tank tank;
    tank.SetBarrelPitch(0.1f);
    tank.SetBarrelVelocity(40.0f);
    auto* state = new tAutomataStatePlayerDrive();
    state->stateType = kStatePlayerDrive;
    tank.StateStack().push_back(state);
    tank.HandleEnterState(state);
    CHECK_NEAR(state->barrelPitch[0], 0.0f);
    CHECK_NEAR(state->barrelPitch[1], 0.4f);
    CHECK_NEAR(state->barrelPitch[2], 0.1f);
    CHECK_NEAR(state->barrelTurn[1], 6.2831855f);
    CHECK_NEAR(state->barrelVelocity[0], 30.0f);
    CHECK_NEAR(state->barrelVelocity[1], 100.0f);
    CHECK_NEAR(state->barrelVelocity[2], 40.0f);
    CHECK(state->limit[tAutomataStatePlayerDrive::kFireCommand] == 12);
    CHECK(state->used[tAutomataStatePlayerDrive::kFireCommand] == 0);
    CHECK_NEAR(state->reload[tAutomataStatePlayerDrive::kFireCommand], 2000.0f);
    CHECK(state->cursor == 0xac0ece77);
    tank.StateStack().clear();
    delete state;
}

void TestRecord() {
    cSC4Tank tank;
    PortMemoryOStream out;
    CHECK(tank.Write(out));
    const auto& bytes = out.bytes();
    CHECK(bytes.size() > 4);
    CHECK(bytes[0] == 2 && bytes[1] == 0);                                  // the tank's version
    CHECK(bytes[bytes.size() - 2] == 0xff && bytes[bytes.size() - 1] == 0xff);   // no turret / barrel instance
    cSC4Tank copy;
    PortMemoryIStream in(bytes.data(), bytes.size());
    CHECK(copy.Read(in));
    CHECK(copy.SavedTurretIndex() == -1 && copy.SavedBarrelIndex() == -1);
    CHECK(in.RemainingBytes() == 0);
    const std::uint8_t newer[2] = {3, 0};
    PortMemoryIStream badStream(newer, sizeof(newer));
    CHECK(!copy.Read(badStream));
}

}  // namespace

int main() {
    TestIdentity();
    TestBarrelPitchClamps();
    TestBarrelVelocityClamps();
    TestVelocityStep();
    TestTurretAngleAndDials();
    TestEnterStateDials();
    TestRecord();
    if (failures) {
        std::printf("sc4_tank: %d failure(s)\n", failures);
        return 1;
    }
    std::printf("sc4_tank: ok\n");
    return 0;
}
