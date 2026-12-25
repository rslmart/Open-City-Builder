// gAdviceDetokenizerFunction: the link prefix of the context advice (advisor id + SESSION id), the advisor's name, the
// trimmed case-insensitive token names, the "X@" format prefixes and the "_dasd_=(TOKEN)" Lua path, and the
// "%UNKNOWN TOKEN --name--%" answer when nothing resolves a token.
//
// The advisor system, advice, advisor and Lua are fakes. RZ::LM() answers null here (the language's number and date
// strings are not exercised), SC4MakeMoneyString writes "$N", and the situation manager is absent (its tokens resolve to
// the unknown text); its four out-of-line methods are defined here only to link.
#include <atomic>
#include <chrono>
#include <cstdio>
#include <string>
#include <thread>
#include <vector>

#include "gz/RZServices.h"
#include "lua/ISCLua.h"
#include "rz/cRZString.h"
#include "sc4/Advice.h"
#include "sc4/AdviceDetokenizer.h"
#include "sc4/NeighborDeal.h"
#include "sc4/AdviceSubject.h"
#include "sc4/Advisor.h"
#include "sc4/AdvisorSystem.h"
#include "sc4/CitySituationManager.h"
#include "sc4/FittedName.h"
#include "sc4/SC4Utilities.h"
#include "sc4/ShownAdvice.h"

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)
#define CHECK_EQ(a, b) do { if (!((a) == (b))) { std::printf("FAIL line %d: %s == %s\n", __LINE__, #a, #b); ++failures; } } while (0)

// Link stand-ins.
cIGZLanguageManager* RZ::LM() { return nullptr; }
namespace sc4 {
void SC4MakeMoneyString(std::int64_t value, cIGZString& out) { out.Sprintf("$%lld", static_cast<long long>(value)); }
std::uint32_t cSC4CitySituationManager::GetNumTargetsRemaining() const { return 0; }
void cSC4CitySituationManager::GetCurrentTargetName(cRZString&) const {}
bool cSC4CitySituationManager::GetSituationAura(float&, float&) const { return false; }
bool cSC4CitySituationManager::GetSituationMoney(std::int64_t&) const { return false; }
}  // namespace sc4

namespace {

using namespace sc4;

struct FakeSubject final : cISC4AdviceSubject {
    std::uint32_t data1 = 0, data2 = 0;
    bool QueryInterface(std::uint32_t, void**) override { return false; }
    std::uint32_t AddRef() override { return 1; }
    std::uint32_t Release() override { return 1; }
    void SetLocation(float, float) override {}
    float GetLocationX() override { return 0; }
    float GetLocationZ() override { return 0; }
    bool HasLocation() override { return false; }
    cIGZUnknown* object = nullptr;
    bool SetObject(cIGZUnknown* o) override { object = o; return true; }
    cIGZUnknown* GetObjectA() override { return object; }
    std::uint32_t GetData1() const override { return data1; }
    void SetData1(std::uint32_t v) override { data1 = v; }
    std::uint32_t GetData2() const override { return data2; }
    void SetData2(std::uint32_t v) override { data2 = v; }
    bool Clone(cISC4AdviceSubject**) override { return false; }
};

struct FakeAdvice final : cISC4Advice {
    int advisorId = 0, guid = 0, session = 0;
    FakeSubject* subject = nullptr;
    cRZString text;
    bool neighborDeal = false;   // answers cISC4AdviceNeighborDeal (0xea3848ba)
    bool QueryInterface(std::uint32_t iid, void** out) override {
        if (!neighborDeal || iid != 0xea3848ba) return false;
        *out = this;
        return true;
    }
    std::uint32_t AddRef() override { return 1; }
    std::uint32_t Release() override { return 1; }
    bool Init(int) override { return true; }
    bool Shutdown() override { return true; }
    bool Clone(cISC4Advice**) override { return false; }
    int GetMood() const override { return 3; }
    int GetPriority() const override { return 0; }
    bool GetTrigger() const override { return false; }
    cIGZString& GetTriggerString() override { return text; }
    int GetGUID() const override { return guid; }
    int GetAdvisorID() const override { return advisorId; }
    void SetAdvisorID(int id) override { advisorId = id; }
    int GetSessionID() const override { return session; }
    bool SetFlags(int, bool) override { return true; }
    bool CheckFlags(int) const override { return true; }
    int GetFrequencyInDays() const override { return 0; }
    int GetTimeOutInDays() const override { return 0; }
    const cIGZString& GetTextTitle() const override { return text; }
    std::uint32_t GetTextTitleGUID() const override { return 0; }
    const cIGZString& GetTextMessage() const override { return text; }
    std::uint32_t GetTextMessageGUID() const override { return 0; }
    bool DoLink(const cIGZString&) override { return false; }
    void NotifyGlobalEffectTriggerChanged() override {}
    bool SetEventSubject(cISC4AdviceSubject*) override { return false; }
    cISC4AdviceSubject* GetEventSubject() override { return subject; }
    int GetEventID() override { return 0; }
    int GetCommandID() override { return 0; }
    bool UpdateText() override { return true; }
    bool IsCurrent() const override { return true; }
};

// A neighbour deal (cISC4NeighborDeal, iid 0x773fef1) holding a city, an amount and a cost.
struct FakeDeal final : cISC4NeighborDeal {
    void* city = nullptr;
    int amount = 0;
    std::int64_t cost = 0;
    int refs = 1;
    bool QueryInterface(std::uint32_t iid, void** out) override {
        if (iid != kGZIID_cISC4NeighborDeal) return false;
        *out = static_cast<cISC4NeighborDeal*>(this);
        ++refs;
        return true;
    }
    std::uint32_t AddRef() override { return static_cast<std::uint32_t>(++refs); }
    std::uint32_t Release() override { return static_cast<std::uint32_t>(--refs); }
    void SetRegionCellOnCitySideOfConnection(int, int) override {}
    void GetRegionCellOnCitySideOfConnection(int&, int&) const override {}
    void SetRegionCellOnOtherSideOfConnection(int, int) override {}
    void GetRegionCellOnOtherSideOfConnection(int&, int&) const override {}
    void* GetCityOnOtherSideOfConnection() const override { return city; }
    std::uint32_t GetType() const override { return {}; }
    void SetType(std::uint32_t) override {}
    int GetAmount() const override { return amount; }
    void SetAmount(int) override {}
    int GetLastAmount() const override { return {}; }
    void SetLastAmount(int) override {}
    int GetLastIncAmount() const override { return {}; }
    void SetLastIncAmount(int) override {}
    int GetIncAmount() const override { return {}; }
    void SetIncAmount(int) override {}
    int GetIncAmount2() const override { return {}; }
    void SetIncAmount2(int) override {}
    int GetAmountUsed() const override { return {}; }
    void SetAmountUsed(int) override {}
    std::int64_t GetCost() const override { return cost; }
    void UpdateCost() override {}
    void GetStartDate(cIGZDate&) const override {}
    void SetStartDate(const cIGZDate&) override {}
    void GetExpirationDate(cIGZDate&) const override {}
    void SetExpirationDate(const cIGZDate&) override {}
    void GetCurrentDate(cIGZDate&) const override {}
    void SetCurrentDate(const cIGZDate&) override {}
    void GetSuspensionDate(cIGZDate&) const override {}
    void SetSuspensionDate(const cIGZDate&) override {}
    void Copy(const cISC4NeighborDeal&) override {}
    void UpdateState() override {}
    void Cancel() override {}
    bool Activate() override { return {}; }
    std::uint32_t GetFlags() const override { return {}; }
    std::uint32_t SetFlags(std::uint32_t, bool) override { return {}; }
    bool CheckFlagsAnd(std::uint32_t) const override { return {}; }
    bool CheckFlagsOr(std::uint32_t) const override { return {}; }
    bool Clone(cISC4NeighborDeal**, bool) const override { return {}; }
};

struct FakeAdvisor final : cISC4Advisor {
    int id = 0;
    cRZString name{"Utilities Advisor"}, personal{"Ben Wattson"};
    AdviceMap advices;
    bool QueryInterface(std::uint32_t, void**) override { return false; }
    std::uint32_t AddRef() override { return 1; }
    std::uint32_t Release() override { return 1; }
    int GetID() const override { return id; }
    cIGZString& GetPersonalName() override { return personal; }
    const AdviceMap& GetCurrentAdvices() const override { return advices; }
    AdviceMap& GetCurrentAdvices() override { return advices; }
    bool Init(int) override { return true; }
    bool Shutdown() override { return true; }
    const cIGZString& GetName() const override { return name; }
    void SetName(const cIGZString&) override {}
    void SetPersonalName(const cIGZString&) override {}
    cISC4Advice* GetAdviceByGUID(int) const override { return nullptr; }
    cISC4Advice* GetAdviceBySessionID(int) const override { return nullptr; }
    bool Simulate(int) override { return true; }
    int GetHeadAnimCount(bool) override { return 0; }
    bool SetHeadAnim(bool, int) override { return true; }
    int GetHeadAnimID(int) override { return 0; }
    bool PushEvent(int, cISC4AdviceSubject*) override { return false; }
    bool CommandWouldTrigger(std::uint32_t) override { return false; }
    bool RetireAdvice(cISC4Advice*) override { return false; }
};

// A Lua whose DoString records the code and answers the scripted status; "_dasd_" holds the scripted value.
struct FakeLua final : cISCLua {
    enum Kind { Nil, Number, Text, User };
    struct Value { Kind kind = Nil; double number = 0; std::string text; void* user = nullptr; int tag = 0; };
    std::vector<Value> stack;
    Value result;
    int status = 0;
    std::vector<std::string> code;
    int setTops = 0;
    Value& At(int i) { return stack[static_cast<std::size_t>(i < 0 ? static_cast<int>(stack.size()) + i : i - 1)]; }
    bool QueryInterface(std::uint32_t, void**) override { return false; }
    std::uint32_t AddRef() override { return 1; }
    std::uint32_t Release() override { return 1; }
    bool Open(int) override { return false; }
    bool Close() override { return false; }
    void* AsIGZLua5() override { return nullptr; }
    int GetTop() override { return static_cast<int>(stack.size()); }
    void SetTop(int i) override { ++setTops; stack.resize(static_cast<std::size_t>(i < 0 ? 0 : i)); }
    void PushValue(int) override {}
    void Remove(int) override {}
    void Insert(int) override {}
    void Pop(int n) override { stack.resize(stack.size() - static_cast<std::size_t>(n)); }
    int Type(int) override { return 0; }
    const char* TypeName(int) override { return ""; }
    bool IsNumber(int i) override { return At(i).kind == Number; }
    bool IsString(int i) override { return At(i).kind == Text || At(i).kind == Number; }   // Lua: numbers are strings too
    bool IsCFunction(int) override { return false; }
    int Tag(int i) override { return At(i).tag; }
    bool IsBoolean(int) override { return false; }
    bool Equal(int, int) override { return false; }
    bool LessThan(int, int) override { return false; }
    std::uint32_t ToUint32(int i) override { return static_cast<std::uint32_t>(At(i).number); }
    std::int32_t ToSint32(int i) override { return static_cast<std::int32_t>(At(i).number); }
    double ToNumber(int i) override { return At(i).number; }
    const char* ToString(int i) override { return At(i).text.c_str(); }
    int Strlen(int i) override { return static_cast<int>(At(i).text.size()); }
    CFunction ToCFunction(int) override { return nullptr; }
    void* ToUserData(int i) override { return At(i).user; }
    void* ToUserTag(int i) override { return At(i).user; }
    bool ToBoolean(int) override { return false; }
    void PushNil() override { stack.push_back({}); }
    void PushNumber(double) override {}
    void PushLString(const char*, int) override {}
    void PushString(const char*) override {}
    void PushCClosure(CFunction, int) override {}
    void PushUserTag(void*, int) override {}
    void PushBoolean(bool) override {}
    void GetGlobal(const char* name) override { stack.push_back(std::string(name) == "_dasd_" ? result : Value{}); }
    void GetTable(int) override {}
    void RawGet(int) override {}
    void RawGetI(int, int) override {}
    void GetGlobals() override {}
    void GetTagMethod(int, const char*) override {}
    bool GetRef(int) override { return false; }
    void NewTable() override {}
    void SetGlobal(const char*) override {}
    void SetTable(int) override {}
    void RawSet(int) override {}
    void RawSetI(int, int) override {}
    void SetTagMethod(int, const char*) override {}
    int Ref(int) override { return 0; }
    int CallProtected(int, int) override { return 0; }
    void RawCall(int, int) override {}
    int DoFile(const char*) override { return 0; }
    int DoString(const char* c) override { code.push_back(c); return status; }
    int DoBuffer(const char*, int, const char*) override { return 0; }
    int GetGCCount() override { return 0; }
    int GetGCThreshold() override { return 0; }
    void SetGCThreshold(int) override {}
    int NewTag() override { return 0; }
    void CopyTagMethods(int, int) override {}
    void SetTag(int) override {}
    void Unref(int) override {}
    int Next(int) override { return 0; }
    int GetN(int) override { return 0; }
    void Error(const char*) override {}
    void Concat(int) override {}
    void* NewUserData(int) override { return nullptr; }
    void Register(CFunction, const char*) override {}
    void PushUserData(void*, int) override {}
    int CloneTag(int) override { return 0; }
    bool IsFunction(int) override { return false; }
    bool IsTable(int) override { return false; }
    bool IsUserData(int i) override { return At(i).kind == User; }
    bool IsNil(int i) override { return At(i).kind == Nil; }
    std::uintptr_t ToDataRegistryEntryID(::cISC4GameDataRegistry*, int) override { return 0; }
    cIGZUnknown* ToDataRegistryNode(::cISC4GameDataRegistry*, int) override { return nullptr; }
    void* ToDataRegistryValue(::cISC4GameDataRegistry*, int) override { return nullptr; }
};

struct FakeSystem final : cISC4AdvisorSystem {
    FakeLua lua;
    FakeAdvice* context = nullptr;
    FakeAdvisor advisor;
    std::vector<int> tagsAsked;
    bool QueryInterface(std::uint32_t, void**) override { return false; }
    std::uint32_t AddRef() override { return 1; }
    std::uint32_t Release() override { return 1; }
    bool Init() override { return true; }
    bool Shutdown() override { return true; }
    bool AddAdvisor(cISC4Advisor*) override { return false; }
    bool RemoveAdvisor(int) override { return false; }
    cISC4Advisor* GetAdvisor(int id) override { return id == advisor.id ? &advisor : nullptr; }
    AdvisorMap* GetAdvisors() override { return nullptr; }
    cRZRandom* GetRandom() override { return nullptr; }
    cISCLua* GetScriptingContext() override { return &lua; }
    bool DoLink(const cIGZString&) override { return false; }
    bool SetGlobalValue(const char*, double) override { return false; }
    bool SetGlobalValue(const char*, cIGZString*) override { return false; }
    bool SetLocalValue(const char*, double, cISC4AdviceSubject*) override { return false; }
    bool PushEvent(int, cISC4AdviceSubject*) override { return false; }
    bool SubscribeToEvent(int, cISC4Advisor*) override { return false; }
    bool UnsubscribeFromEvent(int, cISC4Advisor*) override { return false; }
    void PushContextAdvice(cISC4Advice*) override {}
    cISC4Advice* PopContextAdvice() override { return nullptr; }
    cISC4Advice* GetContextAdvice() override { return context; }
    int GetAdvicePopupPriorityThreshold() const override { return 0; }
    int GetDataTag(int index) override { tagsAsked.push_back(index); return 77; }
};

struct Host final : IAdviceDetokenizerHost {
    FakeSystem* system = nullptr;
    cSC4CitySituationManager* SituationManager() override { return nullptr; }
    cISC4AdvisorSystem* System(void* context) override { return static_cast<FakeSystem*>(context); }
    bool RegionalCityName(void* city, cIGZString& out) override {
        if (!city) return false;
        out.AssignFromCString(static_cast<const char*>(city));
        return true;
    }
};

// gNeighborDealAdviceDetokenizerFunction (Windows 0x00421880): nd_city / nd_amount / nd_cost of the deal the context
// advice's event subject holds; nothing for other advices or tokens.
void TestNeighborDealTokens() {
    Host host;
    FakeSystem system;
    host.system = &system;
    SetAdviceDetokenizerHost(&host);
    FakeDeal deal;
    static const char kCity[] = "Fulham";
    deal.city = const_cast<char*>(kCity);
    deal.amount = 1500;
    deal.cost = 4200;
    FakeSubject subject;
    subject.object = &deal;
    FakeAdvice advice;
    advice.subject = &subject;
    system.context = &advice;
    auto run = [&](const char* token, bool* answered) {
        cRZString out;
        *answered = NeighborDealAdviceDetokenizerFunction(cRZString(token), out, &system);
        return std::string(out.ToChar(), out.Strlen());
    };
    bool ok = true;
    run("nd_city", &ok);
    CHECK(!ok);                                   // not a neighbour-deal advice
    advice.neighborDeal = true;
    CHECK(run("nd_city", &ok) == "Fulham" && ok);
    CHECK(run("ND_Cost", &ok) == "$4200" && ok);  // compared without case
    run("nd_amount", &ok);
    CHECK(ok);                                    // answered (the language's number string; no language here)
    run("nd_other", &ok);
    CHECK(!ok);
    CHECK(deal.refs == 1);                        // the query's reference is given back
    subject.object = nullptr;
    run("nd_city", &ok);
    CHECK(!ok);                                   // no deal on the subject
    SetAdviceDetokenizerHost(nullptr);
}

std::string Run(FakeSystem& system, const char* token, bool* answered = nullptr) {
    cRZString out;
    const bool ok = AdviceDetokenizerFunction(cRZString(token), out, &system);
    if (answered) *answered = ok;
    return std::string(out.ToChar(), out.Strlen());
}

void TestTokens() {
    Host host;
    SetAdviceDetokenizerHost(&host);
    FakeSystem system;
    FakeAdvice advice;
    advice.advisorId = 0x15;
    advice.guid = 0x1234;
    advice.session = 0x9a2;
    bool ok = false;

    // link_id: advisor id + SESSION id; sit_link_id the same; the name is trimmed and compared without case.
    CHECK_EQ(Run(system, "link_id", &ok), std::string("sc4://advice/0000000000000000"));   // no context advice
    CHECK(ok);
    system.context = &advice;
    CHECK_EQ(Run(system, "link_id"), std::string("sc4://advice/00000015000009a2"));
    CHECK_EQ(Run(system, " LINK_ID "), std::string("sc4://advice/00000015000009a2"));
    CHECK_EQ(Run(system, "sit_link_id"), std::string("sc4://advice/00000015000009a2"));

    // advisor: the personal name of the context advice's advisor; unknown without that advisor.
    system.advisor.id = 0x15;
    CHECK_EQ(Run(system, "advisor", &ok), std::string("Ben Wattson"));
    CHECK(ok);
    system.advisor.id = 0x16;
    CHECK_EQ(Run(system, "advisor", &ok), std::string("%UNKNOWN TOKEN --advisor--%"));
    CHECK(!ok);

    // building_initial_cost / building_monthly_cost: the subject's data1 / data2 as money.
    FakeSubject subject;
    subject.data1 = 5000;
    subject.data2 = 120;
    advice.subject = &subject;
    CHECK_EQ(Run(system, "building_initial_cost"), std::string("$5000"));
    CHECK_EQ(Run(system, "building_monthly_cost"), std::string("$120"));

    // Situation tokens without a situation manager: unknown, and Lua is not asked.
    system.lua.code.clear();
    CHECK_EQ(Run(system, "num_targets", &ok), std::string("%UNKNOWN TOKEN --num_targets--%"));
    CHECK(!ok);
    CHECK(system.lua.code.empty());

    // The Lua path: "_dasd_=(TOKEN)", the prefix stripped; s@ = "%i", m@ = money, p@ = number + "%".
    system.lua.result = {FakeLua::Number, 42.9, {}, nullptr, 0};
    CHECK_EQ(Run(system, "s@g_residents", &ok), std::string("42"));
    CHECK(ok);
    CHECK(!system.lua.code.empty() && system.lua.code.back() == "_dasd_=(g_residents)");
    CHECK_EQ(Run(system, "M@budget.total"), std::string("$42"));
    CHECK(system.lua.code.back() == "_dasd_=(budget.total)");
    CHECK_EQ(Run(system, "p@ratio"), std::string("%"));   // no language manager in the harness: only the sign
    CHECK_EQ(Run(system, "x@other"), std::string(""));     // any other letter: the number string, prefix stripped
    CHECK(system.lua.code.back() == "_dasd_=(other)");
    CHECK_EQ(Run(system, "plain"), std::string(""));
    CHECK(system.lua.code.back() == "_dasd_=(plain)");
    // The stack is put back after a successful run.
    CHECK(system.lua.stack.empty());

    // A string answer is copied (s@ formats numbers only).
    system.lua.result = {FakeLua::Text, 0, "Kensington"};
    CHECK_EQ(Run(system, "s@city_name", &ok), std::string("Kensington"));
    CHECK(ok);
    // A user value with the system's data tag 1 is a cIGZString; another tag answers unknown.
    cRZString held("held text");
    system.lua.result = {FakeLua::User, 0, "", &held, 77};
    CHECK_EQ(Run(system, "subject_name", &ok), std::string("held text"));
    CHECK(ok && !system.tagsAsked.empty() && system.tagsAsked.back() == 1);
    system.lua.result = {FakeLua::User, 0, "", &held, 5};
    CHECK_EQ(Run(system, "subject_name", &ok), std::string("%UNKNOWN TOKEN --subject_name--%"));
    CHECK(!ok);
    // nil, and a Lua error: unknown, with the stripped name.
    system.lua.result = {};
    CHECK_EQ(Run(system, "m@missing", &ok), std::string("%UNKNOWN TOKEN --missing--%"));
    CHECK(!ok);
    system.lua.status = 1;
    system.lua.result = {FakeLua::Number, 1, {}, nullptr, 0};
    CHECK_EQ(Run(system, "broken(", &ok), std::string("%UNKNOWN TOKEN --broken(--%"));
    CHECK(!ok);

    SetAdviceDetokenizerHost(nullptr);
}

// The windows' font: a name longer than 8 characters is cut there. Only the main thread may ask it.
struct NameFont final : gz::IWinFont {
    int cuts = 0;
    bool QueryInterface(std::uint32_t, void**) override { return false; }
    std::uint32_t AddRef() override { return 2; }
    std::uint32_t Release() override { return 1; }
    std::uint32_t DefaultTextColor() override { return 0; }
    std::uint32_t DefaultShadowColor() override { return 0; }
    std::int16_t LineHeight(int, int) override { return 16; }
    int CountLines(const char*, std::uint32_t, int) override { return 1; }
    int WrappedWidth(const char*, std::uint32_t, int) override { return 0; }
    void MeasureText(const char*, std::uint32_t, cRZRect&) override {}
    int TextWidth(const char*, std::uint32_t) override { return 0; }
    void DrawText(IWinBuffer*, int, int, const char*, std::uint32_t, std::uint32_t, std::uint32_t, const cRZRect*, int) override {}
    void DrawTextBox(IWinBuffer*, const cRZRect&, const char*, std::uint32_t, std::uint32_t, std::uint32_t, std::uint32_t, const cRZRect*, int) override {}
    bool FormatForEllipsis(cIGZString& text, const cIGZString& ellipsis, const cRZRect& area, bool) override {
        CHECK(platform::OnMainThread() && area.right == 200 && area.bottom == 16);
        ++cuts;
        const std::string all(text.ToChar(), text.Strlen());
        if (all.size() > 8) text.AssignFromCString((all.substr(0, 8) + ellipsis.ToChar()).c_str());
        return true;
    }
};
using namespace gz;
struct NameControls final : cIGZWinCtrlMgr {
    NameFont font;
    cRZString dots{"..."};
    std::uint32_t AddRef() override { return 2; }
    std::uint32_t Release() override { return 1; }
    bool QueryInterface(std::uint32_t, void**) override { return false; }
    bool Init() override { return true; }
    bool Shutdown() override { return true; }
    IWinFont* SystemFont(int id) override { return id == 0x68963c4c ? &font : nullptr; }
    cIGZString* DefaultText(int id) override { return id == 0x5377be31 ? &dots : nullptr; }
    void SetSystemFont(int, IWinFont*) override {}
    cIGZBuffer* SystemBMP(int) override { return nullptr; }
    void SetSystemBMP(int, cIGZBuffer*) override {}
    cIGZWinBtn* CreateButton(std::uint32_t, std::uint32_t, const cIGZString&, cIGZBuffer*, const cRZRect*, std::uint32_t) override { return nullptr; }
    cIGZWinBtn* CreateButton(std::uint32_t, const cIGZString&, cIGZBuffer*, const cRZRect*, std::uint32_t) override { return nullptr; }
    cIGZWinBtn* CreateToggleButton(std::uint32_t, const cIGZString&, cIGZBuffer*, const cRZRect*, std::uint32_t) override { return nullptr; }
    cIGZWinBtn* CreateRadioCheck(std::uint32_t, const cIGZString&, cIGZBuffer*, const cRZRect*, std::uint32_t) override { return nullptr; }
    cIGZWinText* CreateLabel(std::uint32_t, const cIGZString&) override { return nullptr; }
    cIGZWinOptGrp* CreateOptGrp(std::uint32_t, const cIGZString&, const cRZRect*) override { return nullptr; }
    cIGZWinBMP* CreateWinBMP(std::uint32_t, cIGZBuffer*, bool) override { return nullptr; }
    cIGZWinSlider* CreateSlider(std::uint32_t, int, int, int, int) override { return nullptr; }
    cIGZWinScrollbar* CreateScrollbar(std::uint32_t, int, int, int, int) override { return nullptr; }
    cIGZWinSpinner* CreateSpinner(std::uint32_t, int, int, int, int, int) override { return nullptr; }
    cIGZWinLineInput* CreateLineInput(std::uint32_t, bool) override { return nullptr; }
    cIGZWinBtn* CreateFixedButton(std::uint32_t, const cIGZString&, cIGZBuffer*, const cRZRect*, std::uint32_t) override { return nullptr; }
    cIGZWinBtn* CreateFixedToggleButton(std::uint32_t, const cIGZString&, cIGZBuffer*, const cRZRect*, std::uint32_t) override { return nullptr; }
    cIGZWinBtn* CreateCheckBox(std::uint32_t, const cIGZString&, cIGZBuffer*, const cRZRect*, std::uint32_t) override { return nullptr; }
    cIGZWinBtn* CreateRadioButton(std::uint32_t, const cIGZString&, cIGZBuffer*, const cRZRect*, std::uint32_t) override { return nullptr; }
    bool RegisterCtrlCreator(cIGZCtrlCreator*) override { return true; }
    bool RemoveCtrlCreator(cIGZCtrlCreator*) override { return true; }
    bool CreateCtrl(std::uint32_t, std::uint32_t, void**) override { return false; }
    void SetSystemSndVol(int) override {}
    int GetSystemSndVol() override { return 0; }
    std::uint32_t SystemSndID(int) override { return 0; }
    void SetSystemSndID(int, std::uint32_t) override {}
    std::uint32_t DefaultColor(int) override { return 0; }
    void SetDefaultColor(int, std::uint32_t) override {}
    void SetDefaultColor(int, std::uint8_t, std::uint8_t, std::uint8_t) override {}
    void DefaultColor(int, std::uint8_t& r, std::uint8_t& g, std::uint8_t& b) override { r = g = b = 0; }
    void SetDefaultText(int, const cIGZString*) override {}
    cIGZString* GetFontMapping(int) override { return nullptr; }
    int GetFontMappingID(const cIGZString*) override { return 0; }
    void SetFontMapping(int, const cIGZString*) override {}
    std::uint32_t GetDoubleClickTimeMilliseconds() const override { return 500; }
    void SetDoubleClickTimeMilliseconds(std::uint32_t) override {}
    bool CreateDefaultCtrl(std::uint32_t, std::uint32_t, void**) override { return false; }
};

// Port (simulation thread): the names of an adviser and of a work place go into a text whole and marked there, and are cut when a window asks for
// the text; elsewhere at once, and a window shows the same.
void TestNames() {
    NameControls controls;
    SetWinCtrlMgr(&controls);
    Host host;
    SetAdviceDetokenizerHost(&host);
    FakeSystem system;
    FakeAdvice advice;
    advice.advisorId = system.advisor.id = 0x15;
    system.context = &advice;
    system.advisor.personal = cRZString("A & <B> \"C\" &amp; D");
    cRZString work("Smith & Sons Steelworks"), town("Short");
    // the texts as cSCStringDetokenizer makes them: each token's answer escaped
    const auto escaped = [](const std::string& text) {
        std::string out;
        for (const char c : text) out += c == '"' ? "&quot;" : c == '&' ? "&amp;" : c == '<' ? "&lt;" : c == '>' ? "&gt;" : std::string(1, c);
        return out;
    };
    const auto write = [&] {
        FitName(work);
        FitName(work);   // the sim's figures are read again, the work place is the same
        FitName(town);
        advice.text = cRZString(escaped(Run(system, "advisor")).c_str());
        system.lua.result = {FakeLua::User, 0, "", &work, 77};
        advice.text.AppendString(cRZString((" at " + escaped(Run(system, "mysim.job_building")) + ", ").c_str()));
        system.lua.result.user = &town;
        advice.text.AppendString(cRZString((escaped(Run(system, "mysim.job_building")) + ".").c_str()));
    };
    const std::string shown = "A &amp; &lt;B&gt; ... at Smith &amp; ..., Short.";
    write();
    CHECK_EQ(std::string(advice.text.ToChar()), shown);
    CHECK_EQ(std::string(work.ToChar()), std::string("Smith & ..."));
    CHECK_EQ(std::string(CutMarkedNames(advice.text).ToChar()), shown);   // nothing is marked

    work = cRZString("Smith & Sons Steelworks");
    town = cRZString("Short");
    controls.font.cuts = 0;
    platform::MarkMainThread();
    struct Idle final : platform::CityWorkerHooks {
        bool CanTick() override { return false; }
        double MsUntilTick() override { return 1.0; }
        std::uint32_t Tick(std::uint32_t) override { return 0; }
        void HandleToolEvents() override { platform::ToolEventQueue().DrainCalls(); }
    } idle;
    platform::CityStartWorker(platform::SimThreadMode::Normal, &idle);
    {
        cRZAutoRefCount<cISC4Advice> copy;
        {
            const platform::CityReleaseWindow window;
            std::atomic<bool> done{false};
            platform::CityCall([&] {
                CHECK(platform::OnSimThread());
                write();
                copy = cShownAdvice::Of(&advice);
                done = true;
            });
            while (!done) std::this_thread::sleep_for(std::chrono::microseconds(200));
            CHECK(controls.font.cuts == 0 && copy.get() != &advice);
            CHECK_EQ(std::string(copy->GetTextTitle().ToChar()), shown);
            CHECK_EQ(std::string(copy->GetTextMessage().ToChar()), shown);
            CHECK(controls.font.cuts == 6);
            CHECK_EQ(std::string(copy->GetTextTitle().ToChar()), shown);
            CHECK(controls.font.cuts == 6);   // cut once
        }
        // a window that shows it as plain text
        CHECK_EQ(std::string(CutMarkedNames(work, false).ToChar()), std::string("Smith & ..."));
    }
    platform::CityShutdownRelease();
    SetWinCtrlMgr(nullptr);
    SetAdviceDetokenizerHost(nullptr);
}

}  // namespace

int main() {
    TestTokens();
    TestNames();
    TestNeighborDealTokens();
    if (failures) {
        std::printf("sc4_advicedetokenizer: %d FAILED\n", failures);
        return 1;
    }
    std::printf("sc4_advicedetokenizer: all passed\n");
    return 0;
}
