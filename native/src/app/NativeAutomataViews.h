// The automata managers' view of the recovered automata (app/NativeAutomataViews.cpp). The managers (sc4/AutomataManager.*,
// TrafficAutomataManager.*) talk to automata through IAutomataAutomaton / ITrafficAutomataAutomaton; the automata themselves
// (sc4/Automaton.*, TrafficAutomaton.*, Vehicle.*) were ported with their own seams. In the original both are the same object
// (cSC4Automaton's primary vtable); here a view attached to each automaton forwards every slot to the automaton's method at the
// same vtable offset.
#pragma once
#include <cstdint>

class cIGZUnknown;

namespace sc4 {
class IAutomataAutomaton;
class ITrafficAutomataAutomaton;
class IAutomataOccupant;
class IAutomataBuildingOccupant;
class IAutomataGroupTemplate;
class IAutomatonGroupTemplate;
class cSC4Automaton;
class cSC4AutomatonExtension;
class cSC4OccupantGroupTemplate;
class cISC4Occupant;
}  // namespace sc4

namespace native {

// The view of an automaton object (a cSC4Automaton answering 0xa9b40f05), made on first use and owned by the automaton; null
// for an object that is not an automaton. The view's AddRef / Release are the automaton's.
sc4::IAutomataAutomaton* AutomatonView(cIGZUnknown* object);
sc4::IAutomataAutomaton* AutomatonView(sc4::cSC4Automaton* automaton);
// The automaton behind a view (null for anything else).
sc4::cSC4Automaton* AutomatonOf(sc4::IAutomataAutomaton* view);
sc4::cSC4Automaton* FollowedAutomaton();   // the one the view follows, or null
// A vehicle's ShowHeadlights(on, instant) (vslot 0x2dc); nothing for an automaton that is not a vehicle.
void NativeShowVehicleHeadlights(sc4::IAutomataAutomaton* view, bool on, bool instant);
// The traffic view (null unless the automaton is a cSC4TrafficAutomaton).
sc4::ITrafficAutomataAutomaton* TrafficAutomatonView(sc4::IAutomataAutomaton* view);
// The managers' views of a city occupant / of a building (QI 0x87dda3a9 on the object); stateless, kept per address.
sc4::IAutomataOccupant* CityOccupantView(sc4::cISC4Occupant* occupant);
sc4::cISC4Occupant* CityOccupantOf(sc4::IAutomataOccupant* view);
sc4::IAutomataBuildingOccupant* CityBuildingView(cIGZUnknown* object);
// The manager's view of a script group template (one per template, kept for the process).
sc4::IAutomataGroupTemplate* GroupTemplateView(sc4::cSC4OccupantGroupTemplate* group);
// The automaton's view of the same template (null for a view GroupTemplateView did not make).
sc4::IAutomatonGroupTemplate* AutomatonGroupTemplateView(const sc4::IAutomataGroupTemplate* managerView);
// The script group template behind the automaton's view of it (null for a view AutomatonGroupTemplateView did not make).
sc4::cSC4OccupantGroupTemplate* OccupantGroupTemplateOf(const sc4::IAutomatonGroupTemplate* automatonView);
// A second view of an automaton another layer attaches (owned by the automaton's view, deleted with the automaton).
sc4::cSC4AutomatonExtension* AutomatonCompanion(sc4::cSC4Automaton* automaton);
void SetAutomatonCompanion(sc4::cSC4Automaton* automaton, sc4::cSC4AutomatonExtension* companion);

}  // namespace native
