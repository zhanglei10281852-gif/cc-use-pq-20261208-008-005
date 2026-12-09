#include "test_util.hpp"
#include "thermal/run.hpp"
#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <sstream>
#include <string>

using namespace thermal;
using testing::check;
using testing::fails;
using testing::near;

namespace {

namespace fs = std::filesystem;

class TestDirectory {
public:
    TestDirectory() {
        const auto now = std::chrono::steady_clock::now().time_since_epoch().count();
        location = fs::temp_directory_path() / ("coldplate-operations-" + std::to_string(now));
        if (!fs::create_directory(location)) throw std::runtime_error("cannot create test directory");
    }
    ~TestDirectory() {
        std::error_code ignored;
        fs::remove_all(location, ignored);
    }
    fs::path location;
};

Case switching_case() {
    auto c = testing::basic(2, 2);
    c.numerics = {.2, .25, 1.03, 1e-12, 400};
    c.initial = 20.;
    c.probes = {{"bulk", {0., 0., 2., 2.}, 20.3}, {"top", {.15, .2, .37, 1.2}, 21.2}};
    c.phases[0].loads = {{"first", {0., 0., 2., 2.}, 8.}};
    c.phases.push_back(Phase{.37, {}, {}});
    c.phases.push_back(Phase{.8, {}, {{"last", {0., 0., 2., 2.}, 4.}}});
    return c;
}

State load(const fs::path& file, const Case& c) {
    std::ifstream input(file, std::ios::binary);
    return read_checkpoint(input, c);
}

std::string contents(const fs::path& file) {
    std::ifstream input(file, std::ios::binary);
    return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}

std::string csv_row(Run& run) {
    std::ostringstream report;
    write_frame(report, run.frame(), run.state());
    return report.str();
}

void check_switching() {
    auto c = switching_case();
    Run run(c);
    near(run.frame().energy, 80., 0., "initial ledger reference");
    near(run.frame().recomputed_balance, 0., 0., "initial audit closure");
    const auto next = run.next();
    check(next.ordinal == 1 && next.stage == 0, "first report");
    near(next.extrema.high, 20.5, 1e-11, "first report temperature");
    near(run.state().probes[0].first_above, .15, 2e-11, "crossing inside step localized");
    near(run.state().probes[0].seconds_above, .1, 2e-11, "first observed hot dwell");

    const auto hold_start = run.next();
    near(hold_start.time, .5, 0., "report lattice stable over phase change");
    near(hold_start.extrema.high, 20.74, 1e-10, "stage split honored despite nonaligned time");
    check(hold_start.stage == 1, "first hold phase visible");
    near(run.state().balance.load, 2.96, 2e-12, "variable duty joules");
    const auto hold = run.next();
    near(hold.extrema.high, hold_start.extrema.high, 1e-10, "power cut keeps energy under insulation");
    near(run.state().balance.load, 2.96, 2e-12, "power cut no stale forcing");
    const auto restart = run.next();
    check(restart.stage == 2, "second branch live after its phase edge");
    near(restart.extrema.low, 20.94, 2e-10, "second load integrated after phase switch");
    auto end = run.next();
    check(run.done() && end.ordinal == 5, "failed to include shortened final report");
    near(end.time, 1.03, 0., "short final report time");
    near(end.extrema.high, 20.97, 1e-10, "restarted thermal load analytic result");
    near(run.state().probes[0].seconds_above, .88, 2e-11, "over-limit seconds across three phases");
    check(run.state().probes[1].first_above < 0., "unreached test ceiling reported a trigger");
    near(run.state().balance.load, 3.88, 2e-11, "total planned heat");
    near(end.recomputed_balance, 0., 1e-10, "field energy closes");
    fails([&] { run.next(); }, "completed run");
    std::cout << "three-phase hot_c=" << end.extrema.high << " joules=" << run.state().balance.load
              << " hot_seconds=" << run.state().probes[0].seconds_above << '\n';
}

void check_checkpoint() {
    TestDirectory scratch;
    const auto target = scratch.location / "thermal.run";
    auto config = switching_case();
    Run continuous(config);
    for (int i = 0; i < 2; ++i) continuous.next();
    save_checkpoint(target, continuous);
    const std::string saved = contents(target);
    check(!saved.empty() && saved.find("coldplate 1") == 0, "failed to publish checkpoint");
    Run restored(config);
    restored.resume(load(target, config));
    check(csv_row(continuous) == csv_row(restored), "roundtrip CRM detail differs");

    std::size_t checked = 0;
    while (!continuous.done()) {
        continuous.next();
        restored.next();
        check(csv_row(continuous) == csv_row(restored), "resumed reports differ from uninterrupted run");
        check(continuous.state().field == restored.state().field, "resumed field differs");
        ++checked;
    }
    check(checked == 3 && restored.done(), "checkpoint missed future report");
    save_checkpoint(target, restored);
    check(load(target, config).ordinal == 5, "checkpoint replace did not take place");

    fs::path stage = target;
    stage += ".stage";
    fs::create_directory(stage);
    const auto before_collision = contents(target);
    fails([&] { save_checkpoint(target, restored); }, "staging path already exists");
    check(contents(target) == before_collision, "conflicting writer altered valid checkpoint");
    fs::remove(stage);

    auto bytes = saved;
    auto audit_pos = bytes.find("audit ") + std::string("audit ").size();
    check(audit_pos < bytes.size() && bytes[audit_pos] >= '0' && bytes[audit_pos] <= '9', "audit not found");
    bytes[audit_pos] = bytes[audit_pos] == '1' ? '2' : '1';
    fails([&] { std::istringstream corrupted(bytes); read_checkpoint(corrupted, config); },
          "checksum mismatch");
    fails([&] { std::istringstream truncated(saved.substr(0, saved.size() - 1)); read_checkpoint(truncated, config); },
          "ended early");
    fails([&] { std::istringstream trail(saved + "garbage"); read_checkpoint(trail, config); },
          "after checkpoint");

    auto altered = config;
    altered.phases.back().loads[0].watts = 3.;
    fails([&] { load(target, altered); }, "case key differs");
    auto malformed = load(target, config);
    malformed.probes[0].last += 1.;
    fails([&] { restored.resume(malformed); }, "probe state disagrees");
    malformed = load(target, config);
    malformed.balance.stored += 1.;
    fails([&] { restored.resume(malformed); }, "inventory disagrees");
    malformed = load(target, config);
    malformed.ordinal -= 1;
    fails([&] { restored.resume(malformed); }, "declared report boundary");
    std::cout << "checkpoint replayed " << checked << " final reports byte-identically with corruption checks\n";
}

void rejected_step_is_retryable() {
    auto c = testing::basic(12, 8);
    c.substrate = {600., 13.};
    c.numerics.iterations = 1;
    auto& p = c.phases[0];
    p.boundaries[2] = {BoundaryKind::temperature, 40., 0.};
    p.boundaries[3] = {BoundaryKind::film, 5., 25.};
    p.loads = {{"p", {.04, .02, .5, .64}, 5.8}};
    Mesh mesh(c);
    const auto forcing = mesh.forcing(p);
    Integrator solver(mesh, c.numerics);
    Field state(mesh.size(), c.initial);
    const Field prior = state;
    fails([&] { solver.step(forcing, 0., .1, state); }, "iteration limit");
    check(state == prior, "nonconvergent trial published state");
    fails([&] { solver.step(forcing, .5, .5, state); }, "invalid integration interval");
    c.numerics.iterations = 1000;
    Integrator good(mesh, c.numerics);
    const auto accepted = good.step(forcing, 0., .1, state);
    check(accepted.iterations > 1 && accepted.relative_residual <= c.numerics.relative_tolerance,
          "retry did not produce a true converged solution");
    check(accepted.edge_joules[2] > 0. && accepted.edge_joules[3] < 0., "mixed boundary heat sign");
    near(accepted.balance_error, 0., 1e-9, "successful retry conserves energy");
}

void report_snap_and_tie() {
    auto config = testing::basic(2, 2);
    config.numerics = {.06, .1, .3, 1e-12, 100};
    config.phases.push_back(Phase{.1, {}, {{"late", {0., 0., 2., 2.}, 4.}}});
    Run run(config);
    const auto start = run.frame();
    check(start.extrema.hottest == 0, "ties must choose first row-major cell");
    const auto boundary = run.next();
    check(boundary.stage == 1, "reported phase must correspond to the right-sided schedule");
    near(boundary.extrema.high, 20., 0., "right-sided forcing leaked into old interval");
    near(run.state().balance.load, 0., 0., "new load claimed early");
    const auto heating = run.next();
    near(heating.extrema.high, 20.1, 2e-13, "post-boundary heating");
    const auto final = run.next();
    near(final.time, config.numerics.end, 0., "decimal report lattice near end");
    check(run.done() && final.ordinal == 3, "duplicate almost-equal terminal report");
    std::ostringstream pixels;
    write_field(pixels, run);
    const auto csv = pixels.str();
    check(std::count(csv.begin(), csv.end(), '\n') == 5, "field export missed a cell");
    check(csv.find("0,0.5,0.5,") != std::string::npos, "wrong cell coordinate");
}

struct Plans {
    Case accepted;
    Case early;      // changes the phase that begins at the checkpoint itself
    Case future;     // changes watts in a later phase
    Case shortened;  // keeps the revised early phase, leaves the future alone
};

Plans continuation_plans() {
    // Report lattice is .25 s; the phase edge at .5 s lands exactly on a
    // report, so a checkpoint at frame 2 sits at a switch.
    Plans p;
    p.accepted = testing::basic(4, 4);
    p.accepted.numerics = {.1, .25, 1.03, 1e-12, 400};
    p.accepted.probes = {{"bulk", {0., 0., 1., 2.}, 20.4}, {"top", {.2, .4, .8, 1.1}, 21.}};
    p.accepted.phases[0].loads = {{"early", {0., .5, 2., 1.5}, 12.},
                                  {"base", {.25, 0., 1.75, 2.}, 5.}};
    p.accepted.phases[0].boundaries[1] = {BoundaryKind::film, 18., 6.};
    p.accepted.phases.push_back(Phase{.5, p.accepted.phases[0].boundaries,
                                      {{"early", {0., .5, 2., 1.5}, 12.},
                                       {"base", {.25, 0., 1.75, 2.}, 5.}}});
    p.accepted.phases.push_back(Phase{.83, {}, {{"late", {.1, .1, 1.9, 1.9}, 7.}}});

    p.early = p.accepted;
    p.early.phases[1].loads[1].watts = 4.5;   // begins at the checkpoint
    p.early.phases[2].loads[0].watts = 7.;    // unchanged later duty
    p.future = p.accepted;
    p.future.phases[2].loads[0].watts = 9.;
    // Swapping the export order of two same-instant loads must be identical.
    p.future.phases[1].loads.push_back({"swap", {.1, .1, 1.2, .9}, 1.});
    p.accepted.phases[1].loads.push_back({"swap", {.1, .1, 1.2, .9}, 1.});
    p.shortened = p.accepted;
    p.shortened.phases[1].loads[1].watts = 4.5;
    p.shortened.phases[2].loads[0].watts = 7.;
    return p;
}

Run prefix(const Case& c, std::size_t frames) {
    Run run(c);
    for (std::size_t i = 0; i < frames; ++i) run.next();
    return run;
}

void continuation_at_switch() {
    auto p = continuation_plans();
    // "future" edits watts in the postponed phase and edits a load that comes
    // after the switch; "shortened" edits the phase beginning at the switch.
    check(!same_prefix(p.accepted, p.future, .5) || case_key(p.accepted) != case_key(p.future),
          "seed plans must differ after the switch");
    auto base = prefix(p.accepted, 2);
    check(base.state().time == .5, "checkpoint should sit on the phase edge");
    check(base.frame().stage == 1, "right-sided phase owns the switch instant");
    const double accepted_load = base.state().balance.load;
    const auto accepted_field = base.state().field;

    // Changing watts in the phase that starts exactly at the checkpoint must
    // not touch already accepted heat.
    auto early_edit = p.future;
    early_edit.phases[1].loads[1].watts = 4.5;
    check(same_prefix(p.accepted, early_edit, .5), "switch-instant prefix mismatch");
    check(same_prefix(p.accepted, p.future, .5), "future-only prefix mismatch");
    Run amended = prefix(p.accepted, 2);
    amended.extend(early_edit, .5, 2);
    check(amended.state().balance.load == accepted_load, "amendment rebuilt accepted heat");
    check(amended.state().field == accepted_field, "amendment rewrote the accepted field");
    check(amended.amendments().size() == 1 && amended.amendments()[0].at == .5,
          "amendment was not recorded at the checkpoint");

    // Future-only edit keeps the prefix and yields the same tail as a fresh
    // run of the combined schedule.
    Run future = prefix(p.accepted, 2);
    future.extend(p.future, .5, 2);
    Run combined(p.future);
    for (std::size_t i = 0; i < 2; ++i) combined.next();
    check(combined.state().field == future.state().field &&
          combined.state().balance.load == future.state().balance.load, "fresh prefix differs");
    while (!future.done()) {
        const auto a = future.next();
        const auto b = combined.next();
        near(a.extrema.high, b.extrema.high, 1e-12, "continued temperature diverges");
        near(a.energy, b.energy, 1e-9, "continued energy diverges");
        near(future.state().balance.load, combined.state().balance.load, 1e-9, "continued load differs");
        for (std::size_t e = 0; e < 4; ++e)
            near(future.state().balance.edges[e], combined.state().balance.edges[e], 1e-9,
                 "continued edge heat differs");
        for (std::size_t i = 0; i < future.state().probes.size(); ++i)
            near(future.state().probes[i].seconds_above, combined.state().probes[i].seconds_above,
                 1e-9, "continued probe history differs");
    }
    check(future.state().balance.steps == combined.state().balance.steps,
          "continuation re-solved accepted steps");

    // The same contract holds when the revised schedule begins at the switch
    // itself: the tail must match a from-zero run of that combined case to the
    // stated temperature and accumulated-heat tolerances.
    Run edited = prefix(p.accepted, 2);
    edited.extend(early_edit, .5, 2);
    Run edited_zero(early_edit);
    for (std::size_t i = 0; i < 2; ++i) edited_zero.next();
    while (!edited.done()) {
        const auto a = edited.next();
        const auto b = edited_zero.next();
        near(a.extrema.high, b.extrema.high, 1e-8, "switch-phase continuation temperature");
        near(edited.state().balance.load, edited_zero.state().balance.load, 1e-6,
             "switch-phase continuation source heat");
        for (std::size_t e = 0; e < 4; ++e)
            near(edited.state().balance.edges[e], edited_zero.state().balance.edges[e], 1e-6,
                 "switch-phase continuation boundary heat");
    }
}

void continuation_rejections() {
    auto p = continuation_plans();
    auto base = prefix(p.accepted, 2);
    const auto base_field = base.state().field;
    const double base_load = base.state().balance.load;
    const auto base_edges = base.state().balance.edges;

    auto rejected = [&](Case edited, double at, const char* why) {
        Run run = prefix(p.accepted, 2);
        try {
            run.extend(edited, at, 2);
        } catch (const std::exception& e) {
            check(std::string(e.what()).find(why) != std::string::npos,
                  std::string("wrong rejection: ") + e.what());
            check(run.state().field == base_field && run.state().balance.load == base_load &&
                  run.state().balance.edges == base_edges, "rejection disturbed accepted state");
            return;
        }
        throw std::runtime_error(std::string("unexpected amendment: ") + why);
    };

    // Watts in the phase immediately before the checkpoint are already
    // integrated, even though the total planned joules still match
    // (13 -> 11 before the switch, 9 -> 11 after it).
    auto planned = [](const Case& c) {
        double total = 0.;
        for (std::size_t i = 0; i < c.phases.size(); ++i) {
            const double end = i + 1 < c.phases.size() ? c.phases[i + 1].start : c.numerics.end;
            double watts = 0.;
            for (const auto& load : c.phases[i].loads) watts += load.watts;
            total += watts * (end - c.phases[i].start);
        }
        return total;
    };
    auto past = p.accepted;
    past.phases[0].loads[0].watts = 11.;   // -1 W over 0.5 s
    past.phases[2].loads[0].watts = 9.5;   // +2.5 W over 0.2 s
    check(std::abs(planned(past) - planned(p.accepted)) < 1e-9,
          "equal-joule edit setup must preserve the planned total");
    rejected(past, .5, "accepted loads");
    auto pasted = p.accepted;
    pasted.phases[0].loads[0].region.x1 = .3;
    rejected(pasted, .5, "accepted loads");
    auto material = p.accepted;
    material.tiles.push_back(Tile{Rect{.1, .1, .9, .9}, Material{5., 9000.}});
    rejected(material, .5, "materials");
    auto cooling = p.accepted;
    cooling.phases[0].boundaries[2] = {BoundaryKind::flux, 2., 0.};
    rejected(cooling, .5, "accepted loads");
    auto rewrite = p.accepted;
    rewrite.phases.insert(rewrite.phases.begin() + 1, Phase{.2, {}, {}});
    rejected(rewrite, .5, "accepted prefix");
    auto clock = p.accepted;
    clock.numerics.output = .5;
    rejected(clock, .5, "clock");
    auto current = p.future;
    current.phases[0].loads[0].watts = 12.5;
    rejected(current, .5, "accepted loads");
    // An earlier checkpoint than the accepted prefix would re-solve steps.
    rejected(p.future, .25, "rewrite an accepted time step");
    rejected(p.accepted, .5, "does not change");
    // Byte-level protection: a refused amendment leaves a saved checkpoint
    // untouched.
    TestDirectory scratch;
    const auto target = scratch.location / "keep.chk";
    Run saved = prefix(p.accepted, 2);
    save_checkpoint(target, saved);
    const std::string before = contents(target);
    Run guarding = prefix(p.accepted, 2);
    fails([&] { guarding.extend(past, .5, 2); }, "accepted loads");
    check(contents(target) == before, "rejected continuation altered checkpoint bytes");
    std::cout << "continuation rejects eight prefix edits without touching accepted state\n";
}

void amendment_roundtrip() {
    auto p = continuation_plans();
    Run amended = prefix(p.accepted, 2);
    amended.extend(p.future, .5, 2);
    TestDirectory scratch;
    const auto target = scratch.location / "amend.chk";
    save_checkpoint(target, amended);
    const auto trail = amended.amendments();
    check(trail.size() == 1, "amendment trail missing from run");
    std::string saved = contents(target);
    check(saved.find("amend ") != std::string::npos, "checkpoint omitted the amendment trail");

    Run restored(p.future, trail);
    std::ifstream in(target, std::ios::binary);
    restored.resume(read_checkpoint(in, p.future, trail));
    std::ostringstream before, after;
    write_header(before, amended);
    write_header(after, restored);
    check(before.str() == after.str(), "restored provenance differs");
    check(before.str().find("amended_at 0.5") != std::string::npos, "CSV header hides the amendment");
    for (int i = 0; i < 3; ++i) {
        const auto a = amended.next();
        const auto b = restored.next();
        near(a.extrema.high, b.extrema.high, 1e-12, "restored continuation drifts");
    }
    Run empty(p.future);
    std::ifstream plain(target, std::ios::binary);
    fails([&] { read_checkpoint(plain, p.future); }, "case key differs");
    auto forged = trail;
    forged[0].at = .25;
    fails([&] { Run bad(p.future, forged); }, "out of order");

    // Sequence differences in exported plans must not invalidate a prefix.
    auto swapped = p.future;
    std::swap(swapped.phases[1].loads[0], swapped.phases[1].loads[1]);
    check(case_key(swapped) == case_key(p.future), "load order changed identity");
    const double settled = prefix(p.accepted, 2).state().balance.load;
    Run direct = prefix(p.accepted, 2);
    direct.extend(swapped, .5, 2);
    check(direct.state().balance.load == settled, "swap changed settled prefix");

    // A constant phase split into two adjacent rows with the same schedule.
    auto split = p.accepted;
    Phase copy = split.phases[0];
    copy.start = .3;
    split.phases.insert(split.phases.begin() + 1, copy);
    check(same_prefix(p.accepted, split, .5), "split constant phase broke the legal prefix");
    Run split_run = prefix(split, 2);
    split_run.extend(p.future, .5, 2);
    check(split_run.state().balance.load == prefix(p.accepted, 2).state().balance.load,
          "split export changed settled heat");
    std::cout << "amendment trail survives checkpoint and CSV provenance\n";
}
} // namespace

int main() {
    return testing::suite([] {
        check_switching();
        check_checkpoint();
        rejected_step_is_retryable();
        report_snap_and_tie();
        continuation_at_switch();
        continuation_rejections();
        amendment_roundtrip();
    });
}
