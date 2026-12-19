export module mojo.checkpoint;
import std;
import mojo.save;
import mojo.step;

export namespace mojo::save {
// LoadOyGameFile restores the entry budget. Keep the session clock and input latch, discarding transient state.
inline void restore(const campaign &progress, sim::World &w, const sim::board &board, const best_times &best) noexcept
    pre(progress.valid()) {
    w.goal.stage = static_cast<unsigned char>(mojo::campaign::index(progress.world, progress.stage));
    sim::enter(w, board, true);
    w.result.records = best.stage(w.goal.stage);
    w.result.bonus = progress.bonus;
    w.mods.bonus = progress.balls | sim::golf_balls(w.golf_award);
    w.selected = progress.selected;
    w.mods.total_ms = progress.total_ms;
    w.mods.world_ms = progress.world_ms;
    w.energy.spent = w.energy.entry_spent = std::min(w.energy.limit, unsigned(progress.energy));
    w.used = w.entry_turbo = progress.turbo;
}
inline campaign checkpoint(const sim::World &w) noexcept {
    campaign progress{};
    progress.world = mojo::campaign::world(w.goal.stage);
    progress.stage = mojo::campaign::number(w.goal.stage);
    progress.unlocked = progress.stage;
    progress.bonus = w.result.bonus;
    progress.balls = w.mods.bonus;
    progress.selected = w.selected;
    progress.total_ms = w.mods.total_ms;
    progress.world_ms = w.mods.world_ms;
    progress.energy = float(w.energy.entry_spent);
    progress.turbo = w.entry_turbo;
    return progress;
}
}
