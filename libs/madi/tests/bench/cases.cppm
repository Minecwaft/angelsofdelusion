export module sample_cases;
import madi.bench;
export namespace example {
// Discovering the annotated cases must not instantiate this function on float or double.
template<class T> void unrelated(T& value) noexcept(T::engine_nothrow) { value.member_only_on_the_engine_type(); }
template<class T> requires std::is_class_v<T> void unrelated_constrained() {}
template<class T> auto unrelated_deduced() { return T::engine_specific_member(); }
template<class T> decltype(auto) unrelated_decltype() { return T::engine_specific_member(); }
template<class T> const auto& unrelated_reference() { return T::engine_specific_member(); }
template<class T> requires (sizeof(T) > 4096)
void unrelated_large() noexcept(sizeof(T) == 8192) { T::engine_specific_member(); }
[[=madi::bench::Benchmark{"math", "dependent"}]] void dependent() noexcept {
    static std::uint64_t state = 7;
    state ^= state << 13;
    state ^= state >> 7;
    state ^= state << 17;
    madi::bench::do_not_optimize!(state);
}
template<class T> [[=madi::bench::Benchmark{"math", "typed"}, =madi::bench::types{^^float, ^^double}]] auto typed() noexcept(sizeof(T) == sizeof(float)) -> void {
    static T value{};
    value += T{1};
    madi::bench::do_not_optimize!(value);
}

// --counters on a relative pair counts only the subject: an allocating baseline must not
// show up as allocations on a subject that makes none (runner.ps1).
[[=madi::bench::Benchmark{"alloc", "heap"}, =madi::bench::tag{"alloc"}]] void heap() noexcept {
    auto *p = new (std::nothrow) std::uint64_t{1};
    madi::bench::do_not_optimize!(p);
    delete p;
}
[[=madi::bench::Benchmark{"alloc", "none"}, =madi::bench::relative{"alloc/heap"}, =madi::bench::tag{"alloc"}]]
void none() noexcept {
    std::uint64_t v = 1;
    madi::bench::do_not_optimize!(v);
}

struct buffer {
    std::array<std::uint32_t, 256> data{};
    std::uint32_t resets = 0;
    void reset() noexcept { data.fill(++resets); }
};
[[=madi::bench::Benchmark{"memory", "sum"}, =madi::bench::throughput{.items = 256, .bytes = 1024},
  =madi::bench::tag{"memory"}]]
void sum(buffer &b) noexcept {
    std::uint32_t total = 0;
    for (auto v : b.data)
        total += v;
    madi::bench::do_not_optimize!(total);
}
[[=madi::bench::Benchmark{"memory", "sum twice"}, =madi::bench::relative{"memory/sum"}, =madi::bench::tag{"memory"}]]
void sum_twice(buffer &b) noexcept {
    std::uint32_t total = 0;
    for (int pass = 0; pass < 2; ++pass) {
        for (auto v : b.data)
            total += v;
        madi::bench::do_not_optimize!(total);
    }
}
[[=madi::bench::Benchmark{"math", "shift"}, =madi::bench::cases{std::array{std::tuple{1u, 3}, std::tuple{2u, 5}}},
  =madi::bench::forbid{madi::bench::allocate, madi::bench::io}]]
void shift(unsigned seed, int amount) noexcept {
    std::uint64_t x = seed;
    x ^= x << amount;
    madi::bench::do_not_optimize!(x);
}
}
