//
//  telemetry_tree_demo.cpp
//  TSMoveables
//
//  Copyright 2010-2026 Saxon Herschel Nicholls
//
//  Thread Safe Moveables - a launch vehicle's avionics as a tree six levels deep that never blocks
//  (concurrent/concurrent_tree.hpp).
//
//      vehicle -> stage -> subsystem -> board -> bus -> pressure transducer | thermocouple | pyro valve
//
//  A bus has three kinds of device. They are three kinds of node under one parent, not a variant: each has its
//  own table, its own columns and its own rules, and a visitor takes each its own way.
//
//   1. The tree, printed by one walk: no loop inside a loop, each line indented by its kind's depth, which the
//      compiler knows
//   2. The shape, as the compiler sees it
//   3. A reading goes up: one transducer over its limit is an alarm on its bus, board, subsystem, stage, vehicle
//   4. A command goes down: the vehicle inhibits, and every pyro valve five levels below is safe
//   5. Walks: the hottest thermocouple, what hangs from one stage, a path as one row
//   6. A scenario on a clone: what would be armed if the inhibit were lifted, without touching the vehicle
//   7. A view, as a screen would draw it: some nodes open, a kind hidden, the lines that leaves
//   8. The storm: sensor threads, a commanding thread and a reader; then every count is checked against a walk
//
//  Rows here hold text (a std::string), so they are published as copies and not byte for byte: the tree takes
//  either. Exits non-zero if any count is wrong.
//
//  Build and run:   make demo-telemetry-tree
//

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <string>
#include <thread>
#include <vector>

#include <snicholls/core/overloaded.hpp>

#include "concurrent/concurrent_tree.hpp"
#include "concurrent/tree_view.hpp"

using namespace snicholls;

namespace {

int failures = 0;
void expect(bool ok, const char* what)
{
    if (!ok) {
        std::printf("  FAILED: %s\n", what);
        ++failures;
    }
}

// What every level above a device keeps: how many devices hang from it, how many are in alarm, how many valves
// are armed; and what it passes down: whether pyrotechnics are inhibited
struct status {
    std::int32_t devices = 0, alarms = 0, armed = 0;
    bool inhibit = false;
    bool operator==(const status&) const = default;
};

struct vehicle {
    std::string name, flight;
    status s{};
    bool operator==(const vehicle&) const = default;
};
struct stage {
    int number = 0;
    std::string designation;
    status s{};
    bool operator==(const stage&) const = default;
};
struct subsystem {
    std::string name;
    double rail_volts = 0;
    status s{};
    bool operator==(const subsystem&) const = default;
};
struct board {
    std::string id, mcu;
    status s{};
    bool operator==(const board&) const = default;
};
struct bus {
    std::string protocol;
    std::uint32_t baud = 0;
    status s{};
    bool operator==(const bus&) const = default;
};

struct pressure_transducer {
    std::string location;
    double psi = 0, limit_psi = 0;
    bool alarm = false;
    bool operator==(const pressure_transducer&) const = default;
};
struct thermocouple {
    std::string zone;
    double kelvin = 0, limit_kelvin = 0;
    bool alarm = false;
    bool operator==(const thermocouple&) const = default;
};
struct pyro_valve {
    std::string circuit;
    bool commanded = false;                              // what was asked for
    bool inhibit = false;                                // from the vehicle, through every level
    bool armed = false;                                  // commanded and not inhibited
    bool operator==(const pyro_valve&) const = default;
};

template <typename T>
concept level = requires(T& t) { { t.s } -> std::same_as<status&>; };
template <typename T>
concept sensor = requires(T& t) { { t.alarm } -> std::same_as<bool&>; };

struct rules {
    // down: the inhibit, from each level to the next, and at last to the valves
    template <level P, level C>
    void down(const P& above, C& below) const { below.s.inhibit = above.s.inhibit; }
    void down(const bus& b, pyro_valve& v) const { v.inhibit = b.s.inhibit; }

    void derive(pressure_transducer& p) const { p.alarm = p.limit_psi > 0 && p.psi > p.limit_psi; }
    void derive(thermocouple& t) const { t.alarm = t.limit_kelvin > 0 && t.kelvin > t.limit_kelvin; }
    void derive(pyro_valve& v) const { v.armed = v.commanded && !v.inhibit; }

    // up: a device counts once on its bus; a level adds its counts to the level above
    template <sensor D>
    void up(bus& b, const D& was, const D& is) const
    {
        b.s.devices += present(is) - present(was);
        b.s.alarms += int(is.alarm) - int(was.alarm);
    }
    void up(bus& b, const pyro_valve& was, const pyro_valve& is) const
    {
        b.s.devices += present(is) - present(was);
        b.s.armed += int(is.armed) - int(was.armed);
    }
    template <level P, level C>
    void up(P& above, const C& was, const C& is) const
    {
        above.s.devices += is.s.devices - was.s.devices;
        above.s.alarms += is.s.alarms - was.s.alarms;
        above.s.armed += is.s.armed - was.s.armed;
    }
    template <level L>
    void clear(L& l) const { l.s.devices = l.s.alarms = l.s.armed = 0; }

    static int present(const pressure_transducer& p) { return !p.location.empty(); }
    static int present(const thermocouple& t) { return !t.zone.empty(); }
    static int present(const pyro_valve& v) { return !v.circuit.empty(); }
};

using avionics = concurrent_tree<
    tree_of<vehicle, node<stage, node<subsystem, node<board, node<bus, pressure_transducer, thermocouple, pyro_valve>>>>>,
    rules>;

// ---- 2: what the compiler knows --------------------------------------------------------------------------------
static_assert(avionics::kind_count == 8 && avionics::height == 5 && avionics::leaf_kind_count == 3);
static_assert(avionics::depth<pyro_valve> == 5 && avionics::child_kind_count<bus> == 3);
static_assert(avionics::descends_from<thermocouple, stage> && !avionics::descends_from<stage, board>);
static_assert(std::is_same_v<avionics::path_t<thermocouple>, meta::type_list<vehicle, stage, subsystem, board, bus, thermocouple>>);
template <typename Kind, typename Parent>
concept fits_under = requires(avionics& t, node_id<Parent> p) { t.template add<Kind>(p, 1, Kind{}); };
static_assert(fits_under<thermocouple, bus> && !fits_under<thermocouple, board> && !fits_under<board, stage>);

struct fleet {
    avionics tree;
    node_id<vehicle> rocket;
    std::vector<node_id<stage>> stages;
    std::vector<node_id<pressure_transducer>> pressures;
    std::vector<node_id<thermocouple>> temperatures;
    std::vector<node_id<pyro_valve>> valves;
};

void build(fleet& f)
{
    auto& t = f.tree;
    std::uint64_t key = 1;
    f.rocket = *t.add<vehicle>(key++, {.name = "Southern Cross Heavy", .flight = "SC-H-01"});
    const char* const stage_names[] = {"Core Booster", "Upper Stage"};
    const char* const subsystem_names[] = {"Propulsion Control", "Stage Separation", "Guidance"};
    for (int s = 0; s != 2; ++s) {
        const auto st = *t.add<stage>(f.rocket, key++, {.number = s + 1, .designation = stage_names[s]});
        f.stages.push_back(st);
        for (int u = 0; u != 3; ++u) {
            const auto sub = *t.add<subsystem>(st, key++, {.name = subsystem_names[u], .rail_volts = 28.0});
            for (int b = 0; b != 2; ++b) {
                const auto brd = *t.add<board>(sub, key++, {.id = std::string(b == 0 ? "ECU-A" : "ECU-B") + std::to_string(s + 1) + std::to_string(u + 1), .mcu = "TMS570LC43x"});
                const auto can = *t.add<bus>(brd, key++, {.protocol = "CAN-FD", .baud = 5000000});
                const auto serial = *t.add<bus>(brd, key++, {.protocol = "RS-422", .baud = 115200});
                for (int d = 0; d != 4; ++d) {
                    f.pressures.push_back(*t.add<pressure_transducer>(can, key++, {.location = "Injector " + std::to_string(d), .psi = 1400, .limit_psi = 1500}));
                    f.temperatures.push_back(*t.add<thermocouple>(can, key++, {.zone = "Bearing " + std::to_string(d), .kelvin = 110, .limit_kelvin = 400}));
                }
                f.valves.push_back(*t.add<pyro_valve>(serial, key++, {.circuit = u == 1 ? "Separation Bolt" : "Igniter", .commanded = u != 2}));
            }
        }
    }
}

// Every count from a walk of the devices, against what the tree keeps at the root and at every level
void verify(const avionics& t, node_id<vehicle> rocket, const char* when)
{
    int devices = 0, alarms = 0, armed = 0;
    t.for_each_leaf(overloaded{
        [&](const pressure_transducer& p) { ++devices; alarms += p.alarm; },
        [&](const thermocouple& c) { ++devices; alarms += c.alarm; },
        [&](const pyro_valve& v) { ++devices; armed += v.armed; },
    });
    const status top = t.read(rocket).s;
    bool ok = top.devices == devices && top.alarms == alarms && top.armed == armed;
    // each level is the sum of the level below it
    int by_stage = 0, by_bus = 0;
    t.for_each_node(overloaded{[&](const stage& s) { by_stage += s.s.alarms + s.s.armed; },
                               [&](const bus& b) { by_bus += b.s.alarms + b.s.armed; }});
    ok = ok && by_stage == alarms + armed && by_bus == alarms + armed;
    expect(ok, when);
}

template <typename Kind>
void indent()
{
    std::printf("%*s[L%zu] ", int(avionics::depth<Kind> * 4), "", avionics::depth<Kind> + 1);
}

} // namespace

int main()
{
    fleet f;
    build(f);
    auto& t = f.tree;

    std::printf("1. The tree: %zu nodes of %zu kinds, %zu levels deep. One walk; the first board of each stage in full\n\n",
                t.size(), avionics::kind_count, avionics::height + 1);
    {
        int boards_shown = 0, in_stage = 0;
        bool show = true;
        t.walk(overloaded{
            [&](const vehicle& v) { indent<vehicle>(); std::printf("%s (%s): %d devices\n", v.name.c_str(), v.flight.c_str(), v.s.devices); },
            [&](const stage& s) { in_stage = 0; indent<stage>(); std::printf("Stage %d: %s: %d devices\n", s.number, s.designation.c_str(), s.s.devices); },
            [&](const subsystem& s) { show = in_stage++ == 0; if (show) { indent<subsystem>(); std::printf("%s (%.0f V)\n", s.name.c_str(), s.rail_volts); } },
            [&](const board& b) { show = show && boards_shown++ % 2 == 0; if (show) { indent<board>(); std::printf("%s [%s]\n", b.id.c_str(), b.mcu.c_str()); } },
            [&](const bus& b) { if (show) { indent<bus>(); std::printf("%s @ %u bps: %d devices\n", b.protocol.c_str(), b.baud, b.s.devices); } },
            [&](const pressure_transducer& p) { if (show) { indent<pressure_transducer>(); std::printf("%s = %.1f psi\n", p.location.c_str(), p.psi); } },
            [&](const thermocouple& c) { if (show) { indent<thermocouple>(); std::printf("%s = %.1f K\n", c.zone.c_str(), c.kelvin); } },
            [&](const pyro_valve& v) { if (show) { indent<pyro_valve>(); std::printf("%s %s\n", v.circuit.c_str(), v.armed ? "[ARMED]" : "[SAFE]"); } },
        });
    }
    expect(t.size() == 1 + 2 + 6 + 12 + 24 + 48 + 48 + 12 && t.read(f.rocket).s.devices == 108, "the tree as built");
    verify(t, f.rocket, "the counts as built");

    std::printf("\n2. The shape, known when this was compiled\n\n");
    std::printf("   %zu kinds, %zu of them leaves; a pyro valve is %zu levels below the vehicle; a bus has %zu kinds of device\n",
                avionics::kind_count, avionics::leaf_kind_count, avionics::depth<pyro_valve>, avionics::child_kind_count<bus>);
    std::printf("   a thermocouple cannot be added under a board, nor a board under a stage: neither compiles\n");

    std::printf("\n3. A reading goes up: one transducer at 1,520 psi, over its limit of 1,500\n\n");
    {
        const auto hot = f.pressures[30];
        t.update(hot, [](pressure_transducer& p) { p.psi = 1520; });
        std::printf("   alarms on the way up:");
        t.for_each_ancestor(hot, overloaded{
            [](const bus& b) { std::printf("  bus %d", b.s.alarms); }, [](const board& b) { std::printf("  board %d", b.s.alarms); },
            [](const subsystem& s) { std::printf("  subsystem %d", s.s.alarms); }, [](const stage& s) { std::printf("  stage %d", s.s.alarms); },
            [](const vehicle& v) { std::printf("  vehicle %d\n", v.s.alarms); }});
        expect(t.read(f.rocket).s.alarms == 1 && t.read(f.stages[0]).s.alarms + t.read(f.stages[1]).s.alarms == 1, "an alarm reached the root");
        t.update(hot, [](pressure_transducer& p) { p.psi = 1400; });
        expect(t.read(f.rocket).s.alarms == 0, "and cleared");
    }

    std::printf("\n4. A command goes down: the vehicle inhibits pyrotechnics\n\n");
    {
        const int armed_before = t.read(f.rocket).s.armed;
        t.update(f.rocket, [](vehicle& v) { v.s.inhibit = true; });
        const int armed_after = t.read(f.rocket).s.armed;
        std::printf("   armed valves: %d before, %d after; set once at the root, it reached every valve five levels down\n", armed_before, armed_after);
        bool all_safe = true;
        t.for_each_node([&](const pyro_valve& v) { all_safe = all_safe && v.inhibit && !v.armed; });
        expect(armed_before == 8 && armed_after == 0 && all_safe, "the inhibit reached every valve");
    }

    std::printf("\n5. Walks\n\n");
    {
        t.update(f.temperatures[17], [](thermocouple& c) { c.kelvin = 131.5; });
        double hottest = 0;
        std::string where;
        t.for_each_node([&](const thermocouple& c) { if (c.kelvin > hottest) { hottest = c.kelvin; where = c.zone; } });
        std::printf("   the hottest thermocouple: %s at %.1f K\n", where.c_str(), hottest);
        std::printf("   under stage 2: %zu nodes, %zu of them devices\n", t.count_descendants(f.stages[1]), std::size_t(t.read(f.stages[1]).s.devices));
        const auto& [v, st, sub, brd, b, dev] = t.path(f.temperatures[17]);
        std::printf("   a path as one row: %s / Stage %d / %s / %s / %s / %s\n", v.name.c_str(), st.number, sub.name.c_str(), brd.id.c_str(), b.protocol.c_str(), dev.zone.c_str());
        expect(hottest == 131.5 && t.count_descendants(f.stages[1]) == 75, "walks");
    }

    std::printf("\n6. A scenario on a clone: lift the inhibit there, and only there\n\n");
    {
        avionics what_if = t.clone();
        what_if.update(f.rocket, [](vehicle& v) { v.s.inhibit = false; });
        std::printf("   in the clone: %d valves armed; in the vehicle: %d\n", what_if.read(f.rocket).s.armed, t.read(f.rocket).s.armed);
        expect(what_if.read(f.rocket).s.armed == 8 && t.read(f.rocket).s.armed == 0 && what_if.size() == t.size(), "a clone is its own tree");
        verify(what_if, f.rocket, "the clone's counts");
    }

    std::printf("\n7. A view, as a screen would draw it: the stages open, one board open, thermocouples hidden\n\n");
    {
        tree_view view(t);
        view.open_to(2);                                  // the vehicle and its stages
        view.hide<thermocouple>();
        view.refresh();
        // open the first subsystem, its first board and that board's buses, as clicks on their lines would
        for (int click = 0; click != 3; ++click) {
            for (const tree_line& line : view.lines())
                if (line.depth == 2 + click && line.has_children && !line.open) {
                    view.toggle(line);
                    break;
                }
            view.refresh();
        }
        for (const tree_line& line : view.lines()) {
            if (line.kind == tree_view<avionics>::index<bus> && !line.open)
                view.toggle(line);
        }
        view.refresh();
        for (const tree_line& line : view.lines(0, 24)) {
            std::printf("   %*s%s ", int(line.depth * 2), "", !line.has_children ? " " : line.open ? "v" : ">");
            view.visit(line, overloaded{
                [](const vehicle& v) { std::printf("%s: %d alarms, %d armed\n", v.name.c_str(), v.s.alarms, v.s.armed); },
                [](const stage& s) { std::printf("Stage %d %s: %d devices\n", s.number, s.designation.c_str(), s.s.devices); },
                [](const subsystem& s) { std::printf("%s\n", s.name.c_str()); },
                [](const board& b) { std::printf("%s\n", b.id.c_str()); },
                [](const bus& b) { std::printf("%s\n", b.protocol.c_str()); },
                [](const pressure_transducer& p) { std::printf("%s %.0f psi\n", p.location.c_str(), p.psi); },
                [](const pyro_valve& v) { std::printf("%s %s\n", v.circuit.c_str(), v.armed ? "ARMED" : "safe"); },
            });
        }
        std::printf("   ... %zu lines on screen of %zu nodes; the tree did nothing for this view\n", view.lines().size(), t.size());
        bool no_thermocouple = true;
        for (const tree_line& line : view.lines())
            no_thermocouple = no_thermocouple && line.kind != tree_view<avionics>::index<thermocouple>;
        expect(no_thermocouple && view.lines().size() > 12 && view.lines().size() < 40, "the view");
    }

    std::printf("\n8. The storm: three sensor threads, a commanding thread and a reader, one second\n\n");
    {
        std::atomic<bool> stop{false};
        std::atomic<std::uint64_t> readings{0}, commands{0}, reads{0};
        std::vector<std::thread> pool;
        for (int w = 0; w != 3; ++w)
            pool.emplace_back([&, w] {
                std::uint64_t n = 0;
                for (std::size_t i = std::size_t(w); !stop.load(std::memory_order_relaxed); i += 3, ++n) {
                    t.update(f.pressures[i % f.pressures.size()], [n](pressure_transducer& p) { p.psi = 1380 + double(n % 150); });
                    t.update(f.temperatures[i % f.temperatures.size()], [n](thermocouple& c) { c.kelvin = 100 + double(n % 320); });
                }
                readings += n * 2;
            });
        pool.emplace_back([&] {
            std::uint64_t n = 0;
            for (; !stop.load(std::memory_order_relaxed); ++n) {
                t.update(f.rocket, [n](vehicle& v) { v.s.inhibit = n % 2 == 0; });
                t.update(f.valves[n % f.valves.size()], [n](pyro_valve& v) { v.commanded = n % 3 != 0; });
                std::this_thread::sleep_for(std::chrono::microseconds(100));
            }
            commands += n;
        });
        pool.emplace_back([&] {
            std::uint64_t n = 0;
            bool whole = true;
            while (!stop.load(std::memory_order_relaxed))
                t.for_each_node(overloaded{
                    [&](const pyro_valve& v) { whole = whole && v.armed == (v.commanded && !v.inhibit); ++n; },
                    [&](const pressure_transducer& p) { whole = whole && p.alarm == (p.psi > p.limit_psi); ++n; }});
            reads += n;
            expect(whole, "a reader saw a row that disagreed with itself");
        });
        std::this_thread::sleep_for(std::chrono::seconds(1));
        stop.store(true);
        for (auto& th : pool)
            th.join();
        const status top = t.read(f.rocket).s;
        std::printf("   %.2f million readings, %llu commands, %.1f million rows read\n", double(readings.load()) / 1e6,
                    static_cast<unsigned long long>(commands.load()), double(reads.load()) / 1e6);
        std::printf("   at the end: %d devices, %d in alarm, %d valves armed; every level checked against a walk of the devices\n", top.devices, top.alarms, top.armed);
        verify(t, f.rocket, "after the storm");
        expect(top.devices == 108, "no device was counted twice or lost");
    }

    std::printf("\n%s\n", failures == 0 ? "All checks passed." : "SOME CHECKS FAILED.");
    return failures == 0 ? 0 : 1;
}
