#pragma once
#include "thermal/monitor.hpp"
#include <filesystem>

namespace thermal {

struct State {
    double time = 0;
    std::size_t ordinal = 0;
    Field field;
    Balance balance;
    std::vector<ProbeState> probes;
};

struct Frame {
    double time;
    std::size_t ordinal;
    std::size_t stage;
    Extremum extrema;
    double energy;
    double recomputed_balance;
};

class Run {
public:
    explicit Run(Case input);
    Run(Case input, std::vector<Amendment> amendments);
    const State& state() const noexcept { return state_; }
    const Case& config() const noexcept { return input_; }
    const std::vector<Amendment>& amendments() const noexcept { return amendments_; }
    std::string key() const;
    const Mesh& mesh() const noexcept { return mesh_; }
    bool done() const noexcept { return state_.time >= input_.numerics.end; }
    std::size_t phase_index(double time) const;
    double report_time(std::size_t ordinal) const;
    Frame frame() const;
    Frame next();
    void resume(State state);
    // Continuation: keep every accepted step at or before `at`, adopt the rest
    // of `updated`, and append an amendment record describing the change.
    void extend(const Case& updated, double at, std::size_t ordinal);
    double accepted_prefix_end() const;
private:
    void select_phase(std::size_t number);
    void check_tail(const Case& updated) const;
    void check_checkpoint(const State& state) const;
    Case input_;
    std::vector<Amendment> amendments_;
    Mesh mesh_;
    Monitor monitor_;
    Integrator integrator_;
    State state_;
    Forcing forcing_;
    std::size_t phase_cache_;
    double initial_energy_;
};

void write_header(std::ostream& out, const Run& run);
void write_header(std::ostream& out, const Case& input);
void write_frame(std::ostream& out, const Frame& frame, const State& state);
void write_field(std::ostream& out, const Run& run);
void save_checkpoint(const std::filesystem::path& target, const Run& run);
State read_checkpoint(std::istream& in, const Case& input);
State read_checkpoint(std::istream& in, const Case& input, const std::vector<Amendment>& amendments);
bool same_prefix(const Case& current, const Case& updated, double at, double tolerance = 1e-12);

} // namespace thermal
