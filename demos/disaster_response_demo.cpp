//
//  disaster_response_demo.cpp
//  TSMoveables
//
//  Copyright 2010-2026 Saxon Herschel Nicholls
//
//  Thread Safe Moveables - a mass-casualty response as a tree twelve levels deep that never blocks
//  (concurrent/concurrent_tree.hpp, tree_query.hpp, tree_view.hpp).
//
//  A stadium stand has collapsed with 40,000 people present, and a rail tunnel nearby is flooding. Helicopters,
//  ambulances, a field hospital, heavy rescue trucks, a swarm of drones, search robots, boats and a command vehicle
//  work under one incident command system. Every device on every resource reports from its own thread; every level
//  of command reads one current picture; an order given at any level reaches everything below it and nothing else.
//
//      region > incident > section > branch > division > task force > unit > resource > system > link > bay > device
//
//  and a device is one of twelve kinds: thermal camera, life-detection radar, acoustic array, lidar mapper, gas
//  detector, structure sensor, satellite uplink, radio repeater, triage reader, patient monitor, rescue hoist,
//  supply cache. They are twelve kinds of node under one parent, each with its own columns, not a variant.
//
//   1. The response, drawn as a console would: one path opened through all twelve levels
//   2. What the compiler knows about the shape, and refuses
//   3. The picture at every level of command: one read each, nothing computed
//   4. A report goes up: a drone's camera finds people, and eleven levels above know
//   5. An order goes down: radio silence in one division for a gas leak; a withdrawal from one branch
//   6. An interlock no order can lift: a hoist works only when its own crew has authorised it
//   7. Questions nobody wrote a rule for: who is low on fuel, which patients are critical and where, what is dark
//   8. A scenario on a clone: the command vehicle's satellite link fails. What does the region stop seeing?
//   9. The storm: devices reporting on six threads, orders changing, a reader; then every level is recounted
//
//  Exits non-zero if any number is wrong. Everything here is invented for the demonstration.
//
//  Build and run:   make demo-disaster-response
//

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <string>
#include <thread>
#include <vector>

#include <snicholls/core/containers/inplace_string.hpp>
#include <snicholls/core/overloaded.hpp>

#include "concurrent/concurrent_tree.hpp"
#include "concurrent/tree_query.hpp"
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

// Text that is copied byte for byte: a row with it is still published in place, and a report allocates nothing
using label = inplace_string<31>;
label named(const std::string& text) { return label::make(text).unwrap_or(label{}); }
std::string str(const label& l) { return std::string(l.view()); }
// "1 device", "2 devices"
std::string count(long long n, const char* one) { return std::to_string(n) + " " + one + (n == 1 ? "" : "s"); }

// ---- what every level of command sees ------------------------------------------------------------------------------

#define PICTURE(X)                                                                                                     \
    X(devices)      /* fitted                                                    */                                    \
    X(reporting)    /* fitted and on a link that is up                           */                                    \
    X(detections)   /* signs of life: heat, breathing, tapping                   */                                    \
    X(hazards)      /* gas over its limit, a structure moving past its limit      */                                    \
    X(immediate)    /* casualties tagged immediate                               */                                    \
    X(delayed)      /* tagged delayed                                            */                                    \
    X(minor)        /* tagged minor                                              */                                    \
    X(patients)     /* on a monitor                                              */                                    \
    X(critical)     /* on a monitor, and its alarm is sounding                    */                                    \
    X(hoists_ready) /* hoists that may lift now                                  */                                    \
    X(supplies)     /* units in caches                                           */                                    \
    X(transmitting) /* devices radiating                                         */

struct tally {
#define X(n) std::int64_t n = 0;
    PICTURE(X)
#undef X
    bool operator==(const tally&) const = default;
};

// What a level has been told, by itself or from above. Each travels down to everything below.
struct orders {
    bool silence = false;      // no transmitting: a gas leak, a suspected device
    bool withdraw = false;     // pull back: nothing is to lift or enter
    bool cut = false;          // the link above is down: nothing below it is heard
    bool operator==(const orders&) const = default;
    friend orders operator|(orders a, orders b) { return {a.silence || b.silence, a.withdraw || b.withdraw, a.cut || b.cut}; }
};

#define LEVEL_COLUMNS                                                                                                  \
    label name{};                                                                                                      \
    orders ordered{};   /* given here                        */                                                        \
    orders received{};  /* from the level above              */                                                        \
    orders in_force{};  /* either: what everything below gets */                                                       \
    std::int64_t devices = 0, reporting = 0, detections = 0, hazards = 0, immediate = 0, delayed = 0, minor = 0, patients = 0,   \
                 critical = 0, hoists_ready = 0, supplies = 0, transmitting = 0

struct region { LEVEL_COLUMNS; bool operator==(const region&) const = default; };
struct incident { LEVEL_COLUMNS; bool operator==(const incident&) const = default; };
struct section { LEVEL_COLUMNS; bool operator==(const section&) const = default; };
struct branch { LEVEL_COLUMNS; bool operator==(const branch&) const = default; };
struct division { LEVEL_COLUMNS; bool operator==(const division&) const = default; };
struct task_force { LEVEL_COLUMNS; bool operator==(const task_force&) const = default; };
struct unit { LEVEL_COLUMNS; bool operator==(const unit&) const = default; };
struct resource {
    LEVEL_COLUMNS;
    label type{};
    double latitude = 0, longitude = 0, fuel = 100;      // fuel or battery, percent
    bool low_fuel = false;                               // derived
    bool operator==(const resource&) const = default;
};
struct mission_system { LEVEL_COLUMNS; bool operator==(const mission_system&) const = default; };
struct link { LEVEL_COLUMNS; double latency_ms = 0; bool operator==(const link&) const = default; };
struct bay { LEVEL_COLUMNS; bool operator==(const bay&) const = default; };

// ---- the twelve kinds of device --------------------------------------------------------------------------------------

#define DEVICE_COLUMNS                                                                                                 \
    label model{};                                                                                                     \
    bool fitted = false;                                                                                               \
    orders received{}; /* from its bay */                                                                             \
    tally c{}          /* derived: what it adds to the picture */

struct thermal_camera { DEVICE_COLUMNS; std::int32_t heat_signatures = 0; bool operator==(const thermal_camera&) const = default; };
struct life_radar { DEVICE_COLUMNS; std::int32_t breathing = 0; double depth_m = 0; bool operator==(const life_radar&) const = default; };
struct acoustic_array { DEVICE_COLUMNS; std::int32_t tapping = 0; bool operator==(const acoustic_array&) const = default; };
struct lidar_mapper { DEVICE_COLUMNS; double mapped_m2 = 0; bool operator==(const lidar_mapper&) const = default; };
struct gas_detector { DEVICE_COLUMNS; double ppm = 0, limit_ppm = 0; bool operator==(const gas_detector&) const = default; };
struct structure_sensor { DEVICE_COLUMNS; double moved_mm = 0, limit_mm = 0; bool operator==(const structure_sensor&) const = default; };
struct sat_uplink { DEVICE_COLUMNS; bool on = false; bool operator==(const sat_uplink&) const = default; };
struct radio_repeater { DEVICE_COLUMNS; bool on = false; bool operator==(const radio_repeater&) const = default; };
struct triage_reader { DEVICE_COLUMNS; std::int32_t immediate = 0, delayed = 0, minor = 0; bool operator==(const triage_reader&) const = default; };
struct patient_monitor {
    DEVICE_COLUMNS;
    bool in_use = false;
    std::int32_t heart_rate = 0, oxygen = 0;
    bool operator==(const patient_monitor&) const = default;
};
struct rescue_hoist {
    DEVICE_COLUMNS;
    bool serviceable = false;
    bool crew_authorised = false;                        // set at the hoist, by its crew, and by nothing else
    std::int32_t lifts = 0;
    bool operator==(const rescue_hoist&) const = default;
};
struct supply_cache { DEVICE_COLUMNS; std::int32_t units = 0; bool operator==(const supply_cache&) const = default; };

template <typename T>
concept level = requires(T& t) { t.in_force; t.devices; };
template <typename T>
concept device = requires(T& t) { t.c; t.fitted; };

// What a device adds to the picture, from what it measures and what it has been told. A device whose link is cut
// is counted and not heard; a transmitter under radio silence does not transmit, and a radar that may not
// transmit detects nothing.
tally heard(const auto& d, tally t)
{
    if (!d.fitted)
        return {};
    t.devices = 1;
    if (d.received.cut)
        return {.devices = 1};
    t.reporting = 1;
    return t;
}
tally tally_of(const thermal_camera& d) { return heard(d, {.detections = d.heat_signatures}); }
tally tally_of(const life_radar& d)
{
    const bool on = !d.received.silence;
    return heard(d, {.detections = on ? d.breathing : 0, .transmitting = on ? 1 : 0});
}
tally tally_of(const acoustic_array& d) { return heard(d, {.detections = d.tapping}); }
tally tally_of(const lidar_mapper& d) { return heard(d, {}); }
tally tally_of(const gas_detector& d) { return heard(d, {.hazards = d.limit_ppm > 0 && d.ppm > d.limit_ppm ? 1 : 0}); }
tally tally_of(const structure_sensor& d) { return heard(d, {.hazards = d.limit_mm > 0 && d.moved_mm > d.limit_mm ? 1 : 0}); }
tally tally_of(const sat_uplink& d) { return heard(d, {.transmitting = d.on && !d.received.silence ? 1 : 0}); }
tally tally_of(const radio_repeater& d) { return heard(d, {.transmitting = d.on && !d.received.silence ? 1 : 0}); }
tally tally_of(const triage_reader& d) { return heard(d, {.immediate = d.immediate, .delayed = d.delayed, .minor = d.minor}); }
tally tally_of(const patient_monitor& d)
{
    const bool alarm = d.in_use && (d.oxygen < 90 || d.heart_rate > 130 || d.heart_rate < 45);
    return heard(d, {.patients = d.in_use ? 1 : 0, .critical = alarm ? 1 : 0});
}
tally tally_of(const rescue_hoist& d)
{
    return heard(d, {.hoists_ready = d.serviceable && d.crew_authorised && !d.received.withdraw ? 1 : 0});
}
tally tally_of(const supply_cache& d) { return heard(d, {.supplies = d.units}); }

template <level L>
tally picture(const L& l)
{
    tally t;
#define X(n) t.n = l.n;
    PICTURE(X)
#undef X
    return t;
}

// ---- events: a change with a name -------------------------------------------------------------------------------------
struct radio_silence { bool on; };
struct withdrawal { bool on; };
struct link_failed { bool down; };
struct crew_authorises { bool lift; };

struct rules {
    // down: what is in force above is received below, level by level, and at last by the devices
    template <level P, level C>
    void down(const P& above, C& below) const { below.received = above.in_force; }
    template <level P, device D>
    void down(const P& above, D& d) const { d.received = above.in_force; }

    template <level L>
    void derive(L& l) const { l.in_force = l.ordered | l.received; }
    void derive(resource& a) const
    {
        a.in_force = a.ordered | a.received;
        a.low_fuel = a.fuel < 20;
    }
    template <device D>
    void derive(D& d) const { d.c = tally_of(d); }

    // up: a parent is moved by the difference
    template <level P>
    static void move(P& above, const tally& was, const tally& is)
    {
#define X(n) above.n += is.n - was.n;
        PICTURE(X)
#undef X
    }
    template <level P, device D>
    void up(P& above, const D& was, const D& is) const { move(above, was.c, is.c); }
    template <level P, level C>
    void up(P& above, const C& was, const C& is) const { move(above, picture(was), picture(is)); }

    // the columns up adds to: a thread that finds a level held adds to these and goes on
    template <level L>
    auto sums(const L&) const
    {
#define X(n) std::tuple{&L::n},
        return std::tuple_cat(PICTURE(X) std::tuple<>{});
#undef X
    }

    template <level L>
    void on(L& l, const radio_silence& e) const { l.ordered.silence = e.on; }
    template <level L>
    void on(L& l, const withdrawal& e) const { l.ordered.withdraw = e.on; }
    void on(link& l, const link_failed& e) const { l.ordered.cut = e.down; }
    void on(rescue_hoist& h, const crew_authorises& e) const { h.crew_authorised = e.lift; }      // and for nothing else
};

using response = concurrent_tree<
    tree_of<region,
            node<incident,
                 node<section,
                      node<branch,
                           node<division,
                                node<task_force,
                                     node<unit,
                                          node<resource,
                                               node<mission_system,
                                                    node<link,
                                                         node<bay, thermal_camera, life_radar, acoustic_array, lidar_mapper,
                                                              gas_detector, structure_sensor, sat_uplink, radio_repeater,
                                                              triage_reader, patient_monitor, rescue_hoist, supply_cache>>>>>>>>>>>,
    rules>;

// ---- 2: what the compiler knows, and refuses ----------------------------------------------------------------------------
static_assert(response::kind_count == 23 && response::height == 11 && response::leaf_kind_count == 12);
static_assert(response::depth<rescue_hoist> == 11 && response::child_kind_count<bay> == 12);
static_assert(response::descends_from<patient_monitor, branch> && !response::descends_from<branch, patient_monitor>);
template <typename Kind, typename Parent>
concept fits_under = requires(response& t, node_id<Parent> p) { t.template add<Kind>(p, 1, Kind{}); };
static_assert(fits_under<rescue_hoist, bay> && !fits_under<rescue_hoist, resource> && !fits_under<resource, division>);
template <typename Kind, typename Event>
concept takes = requires(response& t, node_id<Kind> id, const Event& e) { t.process_event(id, e); };
static_assert(takes<division, radio_silence> && takes<region, withdrawal> && takes<rescue_hoist, crew_authorises>);
static_assert(!takes<division, crew_authorises> && !takes<region, crew_authorises> && !takes<resource, crew_authorises>);
static_assert(response::table_t<region>::rows_in_place && response::table_t<patient_monitor>::rows_in_place);

const char* title(const region&) { return "region"; }
const char* title(const incident&) { return "incident"; }
const char* title(const section&) { return "section"; }
const char* title(const branch&) { return "branch"; }
const char* title(const division&) { return "division"; }
const char* title(const task_force&) { return "task force"; }
const char* title(const unit&) { return "unit"; }
const char* title(const mission_system&) { return "system"; }
const char* title(const link&) { return "link"; }
const char* title(const bay&) { return "bay"; }
const char* title(const thermal_camera&) { return "thermal camera"; }
const char* title(const life_radar&) { return "life radar"; }
const char* title(const acoustic_array&) { return "acoustic array"; }
const char* title(const lidar_mapper&) { return "lidar mapper"; }
const char* title(const gas_detector&) { return "gas detector"; }
const char* title(const structure_sensor&) { return "structure sensor"; }
const char* title(const sat_uplink&) { return "satellite uplink"; }
const char* title(const radio_repeater&) { return "radio repeater"; }
const char* title(const triage_reader&) { return "triage reader"; }
const char* title(const patient_monitor&) { return "patient monitor"; }
const char* title(const rescue_hoist&) { return "rescue hoist"; }
const char* title(const supply_cache&) { return "supply cache"; }

// ---- the response ----------------------------------------------------------------------------------------------------
struct scene {
    response tree{response::options{.capacity = 4096}};
    std::uint64_t key = 1;
    node_id<region> state;
    node_id<incident> stadium, tunnel;
    node_id<branch> rescue, medical, air;
    node_id<division> north_stand, concourse;
    node_id<link> command_uplink;
    node_id<resource> command_vehicle;
    std::vector<node_id<resource>> assets;
    std::vector<node_id<thermal_camera>> cameras;
    std::vector<node_id<life_radar>> radars;
    std::vector<node_id<acoustic_array>> ears;
    std::vector<node_id<gas_detector>> sniffers;
    std::vector<node_id<structure_sensor>> strain;
    std::vector<node_id<triage_reader>> triage;
    std::vector<node_id<patient_monitor>> monitors;
    std::vector<node_id<rescue_hoist>> hoists;
    std::vector<node_id<supply_cache>> caches;
    node_id<thermal_camera> first_drone_camera;
    node_id<rescue_hoist> first_helicopter_hoist;

    template <typename Kind, typename Parent>
    node_id<Kind> add(node_id<Parent> under, const char* name)
    {
        Kind row;
        row.name = named(name);
        return *tree.template add<Kind>(under, key++, row);
    }
    template <typename Device>
    node_id<Device> fit(node_id<bay> in, const char* model, Device d)
    {
        d.model = named(model);
        d.fitted = true;
        return *tree.template add<Device>(in, key++, d);
    }
    // an resource with one system, one link and one bay; more are added by the caller
    node_id<bay> mount(node_id<resource> on, const char* system_name, const char* link_name, double latency, const char* bay_name,
                       node_id<link>* link_out = nullptr)
    {
        const auto sys = add<mission_system>(on, system_name);
        link l;
        l.name = named(link_name);
        l.latency_ms = latency;
        const auto ln = *tree.add<link>(sys, key++, l);
        if (link_out != nullptr)
            *link_out = ln;
        return add<bay>(ln, bay_name);
    }
    node_id<resource> asset_in(node_id<unit> in, const std::string& name, const char* type, double lat, double lon, double fuel)
    {
        resource a;
        a.name = named(name);
        a.type = named(type);
        a.latitude = lat;
        a.longitude = lon;
        a.fuel = fuel;
        assets.push_back(*tree.add<resource>(in, key++, a));
        return assets.back();
    }
};

void build(scene& s)
{
    auto& t = s.tree;
    region r;
    r.name = named("State Emergency Operations");
    s.state = *t.add<region>(s.key++, r);

    // ---- the stadium ----
    s.stadium = s.add<incident>(s.state, "Stadium stand collapse");
    const auto operations = s.add<section>(s.stadium, "Operations");
    const auto logistics = s.add<section>(s.stadium, "Logistics");
    s.rescue = s.add<branch>(operations, "Rescue");
    s.medical = s.add<branch>(operations, "Medical");
    s.air = s.add<branch>(operations, "Air operations");

    s.north_stand = s.add<division>(s.rescue, "North stand");
    s.concourse = s.add<division>(s.rescue, "Concourse");
    const auto usar = s.add<task_force>(s.north_stand, "Urban search and rescue 1");

    // sixteen drones over the stand
    const auto overwatch = s.add<unit>(usar, "Drone overwatch");
    for (int i = 0; i != 16; ++i) {
        const auto drone = s.asset_in(overwatch, "KESTREL-" + std::to_string(i + 1), "survey drone", -33.847 + 0.0002 * i, 151.063, 95.0 - 4.5 * i);
        const auto gimbal = s.mount(drone, "Autonomy", "Mesh radio", 12.5, "Gimbal");
        s.cameras.push_back(s.fit(gimbal, "Boson 640", thermal_camera{}));
        s.fit(gimbal, "OS1-64", lidar_mapper{});
        s.fit(s.mount(drone, "Relay", "Mesh radio", 12.5, "Tail"), "Mesh node", radio_repeater{.on = true});
        if (i == 0)
            s.first_drone_camera = s.cameras.back();
    }
    // twelve search robots in the rubble
    const auto robots = s.add<unit>(usar, "Search robots");
    for (int i = 0; i != 12; ++i) {
        const auto robot = s.asset_in(robots, "HOUND-" + std::to_string(i + 1), "quadruped robot", -33.8471, 151.0632 + 0.0001 * i, 88.0 - 6.0 * i);
        const auto spine = s.mount(robot, "Autonomy", "Ultra-wideband mesh", 3.5, "Spine mount");
        s.fit(spine, "Tunnel lidar", lidar_mapper{});
        s.ears.push_back(s.fit(spine, "Contact microphones", acoustic_array{}));
        s.sniffers.push_back(s.fit(spine, "Four-gas", gas_detector{.ppm = 2, .limit_ppm = 50}));
        s.radars.push_back(s.fit(spine, "Breathing radar", life_radar{}));
    }
    // two heavy rescue trucks shoring the structure
    const auto heavy = s.add<unit>(usar, "Heavy rescue");
    for (int i = 0; i != 2; ++i) {
        const auto truck = s.asset_in(heavy, "RESCUE-" + std::to_string(7 + i), "heavy rescue truck", -33.8469, 151.0628, 70);
        const auto rig = s.mount(truck, "Structural monitoring", "Cellular", 40, "Sensor rig");
        s.strain.push_back(s.fit(rig, "Laser tilt", structure_sensor{.moved_mm = 1, .limit_mm = 12}));
        s.strain.push_back(s.fit(rig, "Crack gauge", structure_sensor{.moved_mm = 0.5, .limit_mm = 5}));
        s.radars.push_back(s.fit(rig, "Wall radar", life_radar{}));
    }
    // the concourse: a walking-wounded sweep
    const auto sweep = s.add<task_force>(s.concourse, "Concourse sweep");
    const auto marshals = s.add<unit>(sweep, "Triage marshals");
    for (int i = 0; i != 2; ++i) {
        const auto cart = s.asset_in(marshals, "TRIAGE-" + std::to_string(i + 1), "triage cart", -33.8475, 151.0640, 100);
        s.triage.push_back(s.fit(s.mount(cart, "Casualty tracking", "Cellular", 40, "Reader"), "Tag reader", triage_reader{}));
    }

    // medical: eight ambulances and a field hospital
    const auto triage_field = s.add<division>(s.medical, "Triage field");
    const auto strike = s.add<task_force>(triage_field, "Ambulance strike team");
    const auto ambulances = s.add<unit>(strike, "Ambulances");
    for (int i = 0; i != 8; ++i) {
        const auto ambulance = s.asset_in(ambulances, "MEDIC-" + std::to_string(41 + i), "ambulance", -33.848, 151.065, 85.0 - 9.0 * i);
        const auto patient_bay = s.mount(ambulance, "Patient care", "Cellular", 40, "Patient bay");
        s.monitors.push_back(s.fit(patient_bay, "Vitals monitor", patient_monitor{}));
        s.monitors.push_back(s.fit(patient_bay, "Vitals monitor", patient_monitor{}));
    }
    const auto hospital_unit = s.add<unit>(strike, "Field hospital");
    const auto hospital = s.asset_in(hospital_unit, "FIELD-HOSPITAL", "field hospital", -33.8485, 151.066, 100);
    const auto ward = s.mount(hospital, "Ward", "Fibre", 2, "Resuscitation");
    for (int i = 0; i != 8; ++i)
        s.monitors.push_back(s.fit(ward, "Vitals monitor", patient_monitor{}));
    s.triage.push_back(s.fit(s.mount(hospital, "Casualty tracking", "Fibre", 2, "Reception"), "Tag reader", triage_reader{}));
    s.caches.push_back(s.fit(s.mount(hospital, "Pharmacy", "Fibre", 2, "Store"), "Blood and fluids", supply_cache{.units = 400}));

    // air: three rescue helicopters
    const auto helibase = s.add<division>(s.air, "Helibase");
    const auto air_rescue = s.add<task_force>(helibase, "Air rescue");
    const auto helicopters = s.add<unit>(air_rescue, "Rescue helicopters");
    for (int i = 0; i != 3; ++i) {
        const auto helicopter = s.asset_in(helicopters, "RESCUE-20" + std::to_string(i + 1), "rescue helicopter", -33.85, 151.07, 64.0 - 24.0 * i);
        const auto door = s.mount(helicopter, "Rescue", "Air band", 8, "Cabin door");
        s.hoists.push_back(s.fit(door, "Rescue hoist", rescue_hoist{.serviceable = true}));
        s.cameras.push_back(s.fit(door, "Nose turret", thermal_camera{}));
        s.monitors.push_back(s.fit(s.mount(helicopter, "Patient care", "Air band", 8, "Litter"), "Vitals monitor", patient_monitor{}));
        if (i == 0)
            s.first_helicopter_hoist = s.hoists.back();
    }

    // logistics: supplies and the command post
    const auto supply = s.add<branch>(logistics, "Supply");
    const auto staging = s.add<division>(supply, "Staging area");
    const auto supply_tf = s.add<task_force>(staging, "Supply");
    const auto trucks = s.add<unit>(supply_tf, "Supply trucks");
    for (int i = 0; i != 2; ++i) {
        const auto truck = s.asset_in(trucks, "SUPPLY-" + std::to_string(i + 1), "supply truck", -33.852, 151.06, 55);
        const auto load = s.mount(truck, "Load", "Cellular", 40, "Pallets");
        s.caches.push_back(s.fit(load, "Water", supply_cache{.units = 1200}));
        s.caches.push_back(s.fit(load, "Stretchers", supply_cache{.units = 60}));
    }
    const auto comms = s.add<branch>(logistics, "Communications");
    const auto post = s.add<division>(comms, "Command post");
    const auto comms_tf = s.add<task_force>(post, "Communications");
    const auto command = s.add<unit>(comms_tf, "Mobile command");
    s.command_vehicle = s.asset_in(command, "COMMAND-1", "command vehicle", -33.851, 151.061, 90);
    const auto mast = s.mount(s.command_vehicle, "Communications", "Ka-band satellite", 600, "Mast", &s.command_uplink);
    s.fit(mast, "Satellite terminal", sat_uplink{.on = true});
    s.fit(mast, "Repeater A", radio_repeater{.on = true});
    s.fit(mast, "Repeater B", radio_repeater{.on = true});

    // ---- the tunnel: a second incident under the same region ----
    s.tunnel = s.add<incident>(s.state, "Rail tunnel flooding");
    const auto t_ops = s.add<section>(s.tunnel, "Operations");
    const auto t_rescue = s.add<branch>(t_ops, "Rescue");
    const auto portal = s.add<division>(t_rescue, "East portal");
    const auto water = s.add<task_force>(portal, "Swift water rescue");
    const auto boats = s.add<unit>(water, "Rescue boats");
    for (int i = 0; i != 3; ++i) {
        const auto boat = s.asset_in(boats, "BOAT-" + std::to_string(i + 1), "rescue boat", -33.86, 151.08, 75);
        const auto bow = s.mount(boat, "Search", "Marine radio", 15, "Bow");
        s.cameras.push_back(s.fit(bow, "Handheld thermal", thermal_camera{}));
        s.monitors.push_back(s.fit(bow, "Vitals monitor", patient_monitor{}));
    }
    const auto t_robots = s.add<unit>(water, "Tunnel robots");
    for (int i = 0; i != 4; ++i) {
        const auto robot = s.asset_in(t_robots, "MOLE-" + std::to_string(i + 1), "tracked robot", -33.8601, 151.0801, 80);
        const auto deck = s.mount(robot, "Autonomy", "Tether", 1, "Deck");
        s.sniffers.push_back(s.fit(deck, "Four-gas", gas_detector{.ppm = 5, .limit_ppm = 50}));
        s.ears.push_back(s.fit(deck, "Hydrophone", acoustic_array{}));
    }
}

// Every level against the level below it, and every bay against a recount of its devices from what they measure
void verify(const response& t, const char* when)
{
    bool ok = true;
    response::for_each_kind([&]<typename Kind>(std::type_identity<Kind>) {
        if constexpr (level<Kind>) {
            t.template for_each<Kind>([&](node_id<Kind> id, std::uint64_t, const Kind& row) {
                tally below;
                response::for_each_kind([&]<typename Child>(std::type_identity<Child>) {
                    if constexpr (response::is_child_kind<Child, Kind>) {
                        t.template for_each_child<Child>(id, [&](node_id<Child> c) {
                            const Child child = t.read(c);
                            tally add;
                            if constexpr (level<Child>) {
                                add = picture(child);
                                ok = ok && child.received == row.in_force;       // an order in force above was received
                            } else {
                                add = tally_of(child);
                                ok = ok && child.c == add && child.received == row.in_force;
                            }
#define X(n) below.n += add.n;
                            PICTURE(X)
#undef X
                        });
                    }
                });
                ok = ok && picture(row) == below && row.in_force == (row.ordered | row.received);
            });
        }
    });
    expect(ok, when);
}

void print(const char* what, const tally& p)
{
    std::printf("   %-34s %3lld devices, %3lld reporting | life signs %3lld | hazards %lld | casualties %lld/%lld/%lld | patients %lld (%lld critical) | "
                "hoists %lld | radiating %lld\n",
                what, (long long)p.devices, (long long)p.reporting, (long long)p.detections, (long long)p.hazards, (long long)p.immediate,
                (long long)p.delayed, (long long)p.minor, (long long)p.patients, (long long)p.critical, (long long)p.hoists_ready, (long long)p.transmitting);
}

} // namespace

int main()
{
    scene s;
    build(s);
    auto& t = s.tree;

    std::printf("1. The response: %zu nodes of %zu kinds, %zu levels deep, %zu resources. One path opened to the bottom:\n\n", t.size(),
                response::kind_count, response::height + 1, s.assets.size());
    {
        tree_view view(t);
        view.refresh();
        for (std::size_t depth = 0; depth != response::height; ++depth) {          // a click on the first shut line at each depth
            for (const tree_line& line : view.lines())
                if (line.depth == depth && line.has_children && !line.open) {
                    view.toggle(line);
                    break;
                }
            view.refresh();
        }
        for (const tree_line& line : view.lines(0, 40)) {
            std::printf("   %*s%s ", int(line.depth * 2), "", !line.has_children ? " " : line.open ? "v" : ">");
            view.visit(line, overloaded{
                                 [](const resource& a) { std::printf("%s  [%s, fuel %.0f%%]\n", str(a.name).c_str(), str(a.type).c_str(), a.fuel); },
                                 [](const level auto& l) { std::printf("%s  (%s: %s)\n", str(l.name).c_str(), title(l), count(l.devices, "device").c_str()); },
                                 [](const device auto& d) { std::printf("%s: %s\n", title(d), str(d.model).c_str()); },
                             });
        }
        std::printf("   ... %zu lines on screen of %zu nodes\n", view.lines().size(), t.size());
        expect(view.lines().back().depth <= 11 && view.lines().size() > 20, "the view reaches the twelfth level");
    }
    verify(t, "the response as built");

    std::printf("\n2. The shape, known when this was compiled\n\n");
    std::printf("   %zu kinds, %zu of them devices; a hoist is %zu levels below the region; a bay takes %zu kinds of device\n", response::kind_count,
                response::leaf_kind_count, response::depth<rescue_hoist>, response::child_kind_count<bay>);
    std::printf("   refused by the compiler: a hoist fitted to a resource with no bay; a resource placed straight under a division;\n");
    std::printf("   a hoist authorised by a division, a region or anything but the hoist itself\n");

    // the first hour: reports arrive
    for (std::size_t i = 0; i != s.cameras.size(); ++i)
        t.update(s.cameras[i], [i](thermal_camera& c) { c.heat_signatures = int(i % 4); });
    for (std::size_t i = 0; i != s.radars.size(); ++i)
        t.update(s.radars[i], [i](life_radar& r) { r.breathing = int(i % 3), r.depth_m = 1.5 + double(i); });
    for (std::size_t i = 0; i != s.ears.size(); ++i)
        t.update(s.ears[i], [i](acoustic_array& a) { a.tapping = i % 5 == 0 ? 1 : 0; });
    t.update(s.triage[0], [](triage_reader& r) { r.immediate = 14, r.delayed = 61, r.minor = 240; });
    t.update(s.triage[1], [](triage_reader& r) { r.immediate = 9, r.delayed = 38, r.minor = 310; });
    t.update(s.triage[2], [](triage_reader& r) { r.immediate = 22, r.delayed = 17, r.minor = 5; });
    for (std::size_t i = 0; i != s.monitors.size(); ++i)
        if (i % 3 != 2)
            t.update(s.monitors[i], [i](patient_monitor& m) { m.in_use = true, m.heart_rate = 80 + int(i % 5) * 14, m.oxygen = 97 - int(i % 4) * 3; });

    std::printf("\n3. The picture at every level of command: one read each\n\n");
    {
        print("State Emergency Operations", picture(t.read(s.state)));
        print("  Stadium stand collapse", picture(t.read(s.stadium)));
        print("    Rescue branch", picture(t.read(s.rescue)));
        print("      North stand division", picture(t.read(s.north_stand)));
        print("    Medical branch", picture(t.read(s.medical)));
        print("    Air operations branch", picture(t.read(s.air)));
        print("  Rail tunnel flooding", picture(t.read(s.tunnel)));
        const tally state = picture(t.read(s.state)), a = picture(t.read(s.stadium)), b = picture(t.read(s.tunnel));
        expect(state.devices == a.devices + b.devices && state.detections == a.detections + b.detections && state.immediate == 45 &&
                   state.patients == a.patients + b.patients && state.devices == state.reporting,
               "the region is its two incidents");
        std::int64_t sink = 0;
        const auto t0 = std::chrono::steady_clock::now();
        for (int i = 0; i != 1000000; ++i)
            sink += t.read(s.rescue).detections;
        const double ns = std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - t0).count() / 1e6;
        std::printf("\n   a read of a branch's whole picture takes %.0f nanoseconds, whatever is changing beneath it\n", ns);
        expect(sink != 0, "a read");
    }
    verify(t, "after the first reports");

    std::printf("\n4. A report goes up: KESTREL-1's camera finds three more people under the north stand\n\n");
    {
        const std::int64_t before = t.read(s.state).detections;
        t.update(s.first_drone_camera, [](thermal_camera& c) { c.heat_signatures += 3; });
        const auto [cam, by, ln, sys, drone, un, tf, div, br, sec, inc, reg] = t.trace(s.first_drone_camera);
        (void)cam;
        std::printf("   life signs, from the camera's bay to the region:  %lld  %lld  %lld  %lld  %lld  %lld  %lld  %lld  %lld  %lld  %lld\n",
                    (long long)by.detections, (long long)ln.detections, (long long)sys.detections, (long long)drone.detections, (long long)un.detections,
                    (long long)tf.detections, (long long)div.detections, (long long)br.detections, (long long)sec.detections, (long long)inc.detections,
                    (long long)reg.detections);
        expect(reg.detections == before + 3 && by.detections == 3 && div.detections <= br.detections && t.read(s.tunnel).detections == picture(t.read(s.tunnel)).detections,
               "a report reached the region");
        expect(picture(t.read(s.medical)).detections == 0, "and went nowhere it does not belong");
    }

    std::printf("\n5. Orders go down\n\n");
    {
        // a robot reads gas over its limit in the north stand
        t.update(s.sniffers[3], [](gas_detector& g) { g.ppm = 180; });
        const tally stand_before = picture(t.read(s.north_stand)), state_before = picture(t.read(s.state));
        const tally medical_before = picture(t.read(s.medical));
        std::printf("   HOUND-4 reads gas at 180 ppm: hazards in the north stand %lld. The division orders radio silence.\n", (long long)stand_before.hazards);
        t.process_event(s.north_stand, radio_silence{true});
        const tally stand = picture(t.read(s.north_stand)), state = picture(t.read(s.state));
        std::printf("   north stand: radiating %lld -> %lld; life signs %lld -> %lld (its breathing radars are transmitters, and are off)\n",
                    (long long)stand_before.transmitting, (long long)stand.transmitting, (long long)stand_before.detections, (long long)stand.detections);
        std::printf("   the region: radiating %lld -> %lld; the command post's uplink and the rest are untouched\n", (long long)state_before.transmitting,
                    (long long)state.transmitting);
        expect(stand_before.hazards == 1 && stand.transmitting == 0 && stand_before.transmitting == 16 + 12 + 2, "silence reached every transmitter in the division");
        expect(state.transmitting == state_before.transmitting - 30 && picture(t.read(s.medical)) == medical_before, "and nothing outside it");
        expect(stand.detections < stand_before.detections && stand.reporting == stand.devices, "the radars' detections left the picture; the devices still report");
        t.process_event(s.north_stand, radio_silence{false});
        t.update(s.sniffers[3], [](gas_detector& g) { g.ppm = 4; });
        expect(picture(t.read(s.north_stand)) == [&] { tally x = stand_before; x.hazards = 0; return x; }(), "lifted, the division is as it was");
    }
    verify(t, "after radio silence was ordered and lifted");

    std::printf("\n6. An interlock no order can lift: the hoists\n\n");
    {
        std::printf("   three serviceable hoists; ready to lift: %lld (no crew has authorised)\n", (long long)t.read(s.state).hoists_ready);
        expect(t.read(s.state).hoists_ready == 0, "no hoist is ready until its crew says so");
        t.process_event(s.first_helicopter_hoist, crew_authorises{true});
        t.process_event(s.hoists[1], crew_authorises{true});
        std::printf("   two crews authorise at their hoists: ready %lld\n", (long long)t.read(s.state).hoists_ready);
        expect(t.read(s.state).hoists_ready == 2 && t.read(s.air).hoists_ready == 2, "two crews authorised");
        t.process_event(s.air, withdrawal{true});
        std::printf("   air operations orders a withdrawal: ready %lld. The order is lifted: ready %lld\n", (long long)t.read(s.state).hoists_ready,
                    [&] { t.process_event(s.air, withdrawal{false}); return (long long)t.read(s.state).hoists_ready; }());
        expect(t.read(s.state).hoists_ready == 2 && t.read(s.hoists[2]).c.hoists_ready == 0, "a withdrawal stops a lift; lifting it restores only what crews authorised");
        std::printf("   an order from above can stop a hoist and cannot start one: there is no such event for a level, and it does not compile\n");
    }

    std::printf("\n7. Questions nobody wrote a rule for\n\n");
    {
        const auto low = select<resource>(t, [](const resource& a) { return a.low_fuel; });
        std::printf("   low on fuel or battery (under 20%%): %s:", count((long long)low.size(), "resource").c_str());
        for (const auto& a : low)
            std::printf(" %s (%.0f%%)", str(a.row.name).c_str(), a.row.fuel);
        std::printf("\n");
        // critical patients, and which resource each is aboard: a typed hop from the monitor to its resource
        const auto critical = select<patient_monitor>(t, [](const patient_monitor& m) { return m.c.critical != 0; });
        std::printf("   %s:", count((long long)critical.size(), "critical patient").c_str());
        for (std::size_t i = 0; i != critical.size() && i != 4; ++i)
            std::printf(" %s (heart %d, oxygen %d%%)", str(t.read(ancestor<resource>(t, critical[i].id)).name).c_str(), critical[i].row.heart_rate, critical[i].row.oxygen);
        std::printf("%s\n", critical.size() > 4 ? " ..." : "");
        // under one branch only: the walk looks at nothing outside it
        const std::int64_t aboard = fold<patient_monitor>(t, s.air, std::int64_t{0}, [](std::int64_t n, const patient_monitor& m) { return n + (m.in_use ? 1 : 0); });
        std::printf("   patients aboard aircraft: %lld (a fold over one branch; the picture says %lld)\n", (long long)aboard, (long long)t.read(s.air).patients);
        expect(std::int64_t(critical.size()) == t.read(s.state).critical && aboard == t.read(s.air).patients && !low.empty(), "the queries agree with the picture");
    }

    std::printf("\n8. A scenario on a clone: the command vehicle's satellite link fails\n\n");
    {
        response what_if = t.clone();
        what_if.process_event(s.command_uplink, link_failed{true});
        const tally now = picture(t.read(s.state)), then = picture(what_if.read(s.state));
        std::printf("   in the clone: reporting %lld of %lld, radiating %lld. In the live response: reporting %lld of %lld, radiating %lld\n", (long long)then.reporting,
                    (long long)then.devices, (long long)then.transmitting, (long long)now.reporting, (long long)now.devices, (long long)now.transmitting);
        const auto dark = select<resource>(what_if, [](const resource& a) { return a.reporting < a.devices; });
        std::printf("   gone dark in the clone: %s (%s)\n", count((long long)dark.size(), "resource").c_str(), dark.empty() ? "" : str(dark[0].row.name).c_str());
        expect(then.reporting == now.reporting - 3 && then.transmitting == now.transmitting - 3 && now.reporting == now.devices && dark.size() == 1,
               "the clone lost the uplink's three devices and the live response lost nothing");
        verify(what_if, "the clone, after its link failed");
    }

    std::printf("\n9. The storm: six reporting threads, a commanding thread and a reader, one second\n\n");
    {
        std::atomic<bool> stop{false};
        std::atomic<std::uint64_t> reports{0}, commands{0}, reads{0};
        std::vector<std::thread> threads;
        const auto feed = [&](auto& ids, auto change) {
            threads.emplace_back([&, change] {
                std::uint64_t n = 0;
                for (; !stop.load(std::memory_order_relaxed); ++n)
                    t.update(ids[n % ids.size()], [n, change](auto& row) { change(row, n); });
                reports += n;
            });
        };
        feed(s.cameras, [](thermal_camera& c, std::uint64_t n) { c.heat_signatures = int(n % 7); });
        feed(s.radars, [](life_radar& r, std::uint64_t n) { r.breathing = int(n % 4); });
        feed(s.ears, [](acoustic_array& a, std::uint64_t n) { a.tapping = int(n % 3); });
        feed(s.sniffers, [](gas_detector& g, std::uint64_t n) { g.ppm = double(n % 90); });
        // most patients stable, about one reading in nine an alarm
        feed(s.monitors, [](patient_monitor& m, std::uint64_t n) {
            m.in_use = n % 5 != 0, m.heart_rate = 62 + int(n % 37), m.oxygen = n % 9 == 0 ? 86 : 94 + int(n % 6);
        });
        feed(s.triage, [](triage_reader& r, std::uint64_t n) { r.immediate = int(n % 30), r.delayed = int(n % 70), r.minor = int(n % 300); });
        threads.emplace_back([&] {
            std::uint64_t n = 0;
            for (; !stop.load(std::memory_order_relaxed); ++n) {
                t.process_event(s.north_stand, radio_silence{n % 2 == 0});
                t.process_event(s.air, withdrawal{n % 3 == 0});
                t.process_event(s.hoists[n % s.hoists.size()], crew_authorises{n % 4 != 0});
                t.process_event(s.command_uplink, link_failed{n % 5 == 0});
                std::this_thread::sleep_for(std::chrono::microseconds(150));
            }
            commands += n * 4;
        });
        threads.emplace_back([&] {
            std::uint64_t n = 0;
            bool whole = true;
            while (!stop.load(std::memory_order_relaxed)) {
                t.for_each_node(overloaded{
                    [&](const rescue_hoist& h) { whole = whole && (h.c.hoists_ready != 0) == (h.serviceable && h.crew_authorised && !h.received.withdraw && !h.received.cut); ++n; },
                    [&](const life_radar& r) { whole = whole && (r.c.transmitting != 0) == (!r.received.silence && !r.received.cut); ++n; },
                    [&](const division& d) { whole = whole && d.in_force == (d.ordered | d.received); ++n; }});
            }
            reads += n;
            expect(whole, "a reader saw a row that disagreed with itself");
        });
        std::this_thread::sleep_for(std::chrono::seconds(1));
        stop.store(true);
        for (auto& th : threads)
            th.join();
        std::printf("   %.2f million reports, each carried up twelve levels; %llu orders; %.1f million rows read meanwhile\n", double(reports.load()) / 1e6,
                    (unsigned long long)commands.load(), double(reads.load()) / 1e6);
        verify(t, "every level after the storm");
        std::printf("   then every level was recounted from the level below it, every device from what it measures, and every order traced down\n");
        print("State Emergency Operations", picture(t.read(s.state)));
    }

    std::printf("\n%s\n", failures == 0 ? "All checks passed." : "SOME CHECKS FAILED.");
    return failures == 0 ? 0 : 1;
}
