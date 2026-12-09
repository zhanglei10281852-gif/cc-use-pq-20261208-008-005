#include "thermal/run.hpp"
#include "thermal/numeric.hpp"
#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>
#include <utility>

namespace thermal {
namespace {

Case checked(Case c) {
    validate(c);
    return c;
}

bool close(double first, double second) {
    const double scale = std::max({std::abs(first), std::abs(second), 1e-8});
    return std::abs(first - second) <= 8. * std::numeric_limits<double>::epsilon() * scale;
}

bool same_boundary(Boundary a, Boundary b) {
    return a.kind == b.kind && a.value == b.value && a.film_coefficient == b.film_coefficient;
}

bool same_schedule(const Phase& a, const Phase& b) {
    for (std::size_t i = 0; i < a.boundaries.size(); ++i)
        if (!same_boundary(a.boundaries[i], b.boundaries[i])) return false;
    if (a.loads.size() != b.loads.size()) return false;
    std::vector<const Load*> left, right;
    for (const auto& load : a.loads) left.push_back(&load);
    for (const auto& load : b.loads) right.push_back(&load);
    const auto order = [](const Load* x, const Load* y) { return x->name < y->name; };
    std::sort(left.begin(), left.end(), order);
    std::sort(right.begin(), right.end(), order);
    for (std::size_t i = 0; i < left.size(); ++i) {
        const auto& x = *left[i];
        const auto& y = *right[i];
        if (x.name != y.name || x.watts != y.watts ||
            x.region.x0 != y.region.x0 || x.region.y0 != y.region.y0 ||
            x.region.x1 != y.region.x1 || x.region.y1 != y.region.y1)
            return false;
    }
    return true;
}

bool same_settings(const Case& a, const Case& b) {
    if (a.nx != b.nx || a.ny != b.ny || a.width != b.width || a.height != b.height ||
        a.thickness != b.thickness || a.initial != b.initial)
        return false;
    if (a.substrate.conductivity != b.substrate.conductivity ||
        a.substrate.volumetric_capacity != b.substrate.volumetric_capacity)
        return false;
    const auto& x = a.numerics;
    const auto& y = b.numerics;
    if (x.step != y.step || x.output != y.output || x.end != y.end ||
        x.relative_tolerance != y.relative_tolerance || x.iterations != y.iterations)
        return false;
    if (a.tiles.size() != b.tiles.size() || a.probes.size() != b.probes.size()) return false;
    for (std::size_t i = 0; i < a.tiles.size(); ++i) {
        const auto& t = a.tiles[i];
        const auto& u = b.tiles[i];
        if (t.region.x0 != u.region.x0 || t.region.y0 != u.region.y0 ||
            t.region.x1 != u.region.x1 || t.region.y1 != u.region.y1 ||
            t.material.conductivity != u.material.conductivity ||
            t.material.volumetric_capacity != u.material.volumetric_capacity)
            return false;
    }
    for (std::size_t i = 0; i < a.probes.size(); ++i) {
        const auto& p = a.probes[i];
        const auto& q = b.probes[i];
        if (p.name != q.name || p.ceiling != q.ceiling ||
            p.region.x0 != q.region.x0 || p.region.y0 != q.region.y0 ||
            p.region.x1 != q.region.x1 || p.region.y1 != q.region.y1)
            return false;
    }
    return true;
}
} // namespace

bool same_prefix(const Case& current, const Case& updated, double at, double tolerance) {
    if (!(std::isfinite(at) && at >= 0.)) throw std::invalid_argument("invalid prefix time");
    const auto near = [&](double a, double b) {
        const double scale = std::max({1., std::abs(a), std::abs(b)});
        return std::abs(a - b) <= tolerance * scale;
    };
    // A phase beginning exactly at `at` has not yet produced heat: the last
    // accepted interval lies wholly to the left of the edge. Only strictly
    // earlier phases are part of the integrated prefix, and adjacent rows
    // carrying the same schedule collapse to one (exports may split a
    // constant stage into consecutive lines).
    std::vector<const Phase*> original, fresh;
    std::vector<double> original_edges, fresh_edges;
    for (const auto& phase : current.phases)
        if (phase.start < at) original.push_back(&phase);
    for (const auto& phase : updated.phases)
        if (phase.start < at) fresh.push_back(&phase);
    const auto collapse = [&](std::vector<const Phase*>& list, std::vector<double>& edges) {
        std::vector<const Phase*> merged;
        for (const auto* phase : list) {
            if (!merged.empty() && same_schedule(*merged.back(), *phase))
                continue;
            merged.push_back(phase);
            edges.push_back(phase->start);
        }
        list.swap(merged);
    };
    collapse(original, original_edges);
    collapse(fresh, fresh_edges);
    if (original_edges != fresh_edges) return false;
    for (std::size_t p = 0; p < original.size(); ++p) {
        const Phase* mine = original[p];
        const Phase* theirs = fresh[p];
        for (std::size_t e = 0; e < mine->boundaries.size(); ++e) {
            const auto& x = mine->boundaries[e];
            const auto& y = theirs->boundaries[e];
            if (x.kind != y.kind || !near(x.value, y.value) ||
                !near(x.film_coefficient, y.film_coefficient))
                return false;
        }
        std::vector<const Load*> left, right;
        for (const auto& load : mine->loads) left.push_back(&load);
        for (const auto& load : theirs->loads) right.push_back(&load);
        const auto order = [](const Load* x, const Load* y) { return x->name < y->name; };
        std::sort(left.begin(), left.end(), order);
        std::sort(right.begin(), right.end(), order);
        if (left.size() != right.size()) return false;
        for (std::size_t i = 0; i < left.size(); ++i) {
            const auto& x = *left[i];
            const auto& y = *right[i];
            if (x.name != y.name || !near(x.watts, y.watts) ||
                !near(x.region.x0, y.region.x0) || !near(x.region.y0, y.region.y0) ||
                !near(x.region.x1, y.region.x1) || !near(x.region.y1, y.region.y1))
                return false;
        }
    }
    return true;
}

Run::Run(Case input)
    : Run(std::move(input), {}) {}

Run::Run(Case input, std::vector<Amendment> amendments)
    : input_(checked(std::move(input))), amendments_(std::move(amendments)),
      mesh_(input_), monitor_(mesh_, input_.probes),
      integrator_(mesh_, input_.numerics), phase_cache_(input_.phases.size()), initial_energy_(0.) {
    state_.field.assign(mesh_.size(), input_.initial);
    state_.probes = monitor_.initial(state_.field);
    initial_energy_ = mesh_.energy(state_.field);
    std::size_t ordinal = 0;
    double at = -1.;
    for (std::size_t i = 0; i < amendments_.size(); ++i) {
        const auto& change = amendments_[i];
        if (change.ordinal > max_steps || !(std::isfinite(change.at) && change.at >= 0.) ||
            change.at != report_time(change.ordinal) || change.ordinal <= ordinal ||
            change.at <= at || (i > 0 && change.from_key != amendments_[i - 1].to_key))
            throw std::runtime_error("amendment history is out of order");
        ordinal = change.ordinal;
        at = change.at;
    }
}

std::string Run::key() const {
    return case_key(input_, amendments_);
}

std::size_t Run::phase_index(double time) const {
    if (!std::isfinite(time) || time < 0. || time > input_.numerics.end)
        throw std::invalid_argument("time outside project clock");
    const auto& phases = input_.phases;
    auto next = std::upper_bound(phases.begin(), phases.end(), time,
        [](double instant, const Phase& phase) { return instant < phase.start; });
    return static_cast<std::size_t>(next - phases.begin() - 1);
}

double Run::report_time(std::size_t ordinal) const {
    if (ordinal > max_steps) throw std::invalid_argument("report ordinal outside budget");
    const double nominal = double(ordinal) * input_.numerics.output;
    const double final_time = input_.numerics.end;
    return nominal < final_time && !close(nominal, final_time) ? nominal : final_time;
}

void Run::select_phase(std::size_t number) {
    if (phase_cache_ == number) return;
    forcing_ = mesh_.forcing(input_.phases[number]);
    phase_cache_ = number;
}

Frame Run::frame() const {
    const double energy = mesh_.energy(state_.field);
    Sum received;
    received.add(state_.balance.load);
    for (double edge : state_.balance.edges)
        received.add(edge);
    return {state_.time, state_.ordinal, phase_index(state_.time), extrema(state_.field),
            energy, (energy - initial_energy_) - received.get()};
}

Frame Run::next() {
    if (done()) throw std::logic_error("cannot advance a completed run");
    const double goal = report_time(state_.ordinal + 1);
    while (state_.time < goal) {
        if (state_.balance.steps == max_steps)
            throw std::runtime_error("run exceeded step budget");
        const auto phase = phase_index(state_.time);
        const double phase_end = phase + 1 < input_.phases.size()
                               ? input_.phases[phase + 1].start : input_.numerics.end;
        const double next_time = std::min({goal, phase_end, state_.time + input_.numerics.step});
        select_phase(phase);
        try {
            const auto heat = integrator_.step(forcing_, state_.time, next_time, state_.field);
            monitor_.accept(heat, state_.field, state_.balance, state_.probes);
        } catch (const std::exception& failure) {
            throw std::runtime_error("phase " + std::to_string(phase) +
                                     " at time " + std::to_string(state_.time) + ": " + failure.what());
        }
        state_.time = next_time;
    }
    ++state_.ordinal;
    return frame();
}

double Run::accepted_prefix_end() const {
    return report_time(state_.ordinal);
}

void Run::check_tail(const Case& updated) const {
    const double at = accepted_prefix_end();
    if (!same_settings(input_, updated))
        throw std::runtime_error("continuation may not change plate, mesh, materials, probes or clock");
    // Adjacent duplicate rows carrying the same schedule are one physical
    // stage, whichever way a schedule export splits or merges them.
    std::vector<const Phase*> original, fresh;
    std::vector<double> original_edges, fresh_edges;
    for (const auto& phase : input_.phases)
        if (phase.start < at) original.push_back(&phase);
    for (const auto& phase : updated.phases)
        if (phase.start < at) fresh.push_back(&phase);
    const auto collapse = [](std::vector<const Phase*>& list, std::vector<double>& edges) {
        std::vector<const Phase*> merged;
        for (const auto* phase : list) {
            if (!merged.empty() && same_schedule(*merged.back(), *phase)) continue;
            merged.push_back(phase);
            edges.push_back(phase->start);
        }
        list.swap(merged);
    };
    collapse(original, original_edges);
    collapse(fresh, fresh_edges);
    if (original_edges != fresh_edges)
        throw std::runtime_error("continuation may not add or remove phase edges in the accepted prefix");
    for (std::size_t p = 0; p < original.size(); ++p)
        if (!same_schedule(*original[p], *fresh[p]))
            throw std::runtime_error("continuation may not alter accepted loads, positions or cooling");
}

void Run::extend(const Case& updated, double at, std::size_t ordinal) {
    Case next = updated;
    validate(next);
    if (!(std::isfinite(at) && at >= 0. && at <= input_.numerics.end))
        throw std::runtime_error("continuation time outside project clock");
    const double settled = accepted_prefix_end();
    if (close(at, settled)) at = settled;
    else if (at < settled)
        throw std::runtime_error("continuation would rewrite an accepted time step");
    else
        throw std::runtime_error("continuation must resume from the checkpoint report time");
    check_tail(next);
    if (ordinal != state_.ordinal)
        throw std::runtime_error("continuation report ordinal differs from checkpoint");
    const std::string before = key();
    const std::string after = case_key(next, amendments_);
    if (before == after) throw std::runtime_error("continuation does not change the future plan");
    input_ = std::move(next);
    amendments_.push_back({before, after, at, ordinal});
    phase_cache_ = input_.phases.size();
}

void Run::resume(State state) {
    check_checkpoint(state);
    state_ = std::move(state);
}

void Run::check_checkpoint(const State& state) const {
    if (!std::isfinite(state.time) || state.time < 0. ||
        state.time != report_time(state.ordinal) || (state.ordinal != 0 && report_time(state.ordinal - 1) == state.time))
        throw std::runtime_error("checkpoint is not at its declared report boundary");
    if (state.field.size() != mesh_.size())
        throw std::runtime_error("checkpoint grid size differs");
    if (state.balance.steps < state.ordinal)
        throw std::runtime_error("checkpoint stored fewer steps than reports");
    all_finite(state.field, "checkpoint temperature is not finite");
    monitor_.validate_history(state.field, state.time, state.balance, state.probes);
    const auto& audit = state.balance;
    const double final_energy = mesh_.energy(state.field);
    Sum exchanges;
    exchanges.add(audit.load);
    double scale = std::max({1., std::abs(initial_energy_), std::abs(final_energy), std::abs(audit.stored)});
    for (double edge : audit.edges) {
        exchanges.add(edge);
        scale = std::max(scale, std::abs(edge));
    }
    const double drift = 512. * std::numeric_limits<double>::epsilon() * scale
                       * (1. + std::sqrt(double(audit.steps)));
    if (!std::isfinite(final_energy) ||
        std::abs((final_energy - initial_energy_) - audit.stored) > drift ||
        std::abs((audit.stored - exchanges.get()) - audit.signed_error) > drift)
        throw std::runtime_error("checkpoint thermal inventory disagrees with ledger");
}

} // namespace thermal
