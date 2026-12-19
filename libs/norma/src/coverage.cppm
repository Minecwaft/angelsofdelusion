export module norma.report:coverage;
import std;
import hoshino;
import norma;
export namespace norma {
// Half-open changes of ownership. Distinct claim IDs keep aliases visible.
class coverage {
    struct edge {
        size pos;
        unsigned id;
        bool enter;
    };
    size length_;
    std::vector<edge> changes_;

  public:
    explicit coverage(size length) : length_(length) {}
    result<void> claim(byte_range r, unsigned id) {
        if (!r.fits(length_))
            return fail(error_code::invalid_extent, operation::volume, r.begin, length_, r.length);
        if (r.length) {
            changes_.push_back({r.begin, id, true});
            changes_.push_back({r.begin + r.length, id, false});
        }
        return {};
    }
    struct totals {
        size owned{}, shared{}, unknown{};
    };
    template <class F> totals visit(F emit) {
        std::ranges::sort(changes_, {}, &edge::pos);
        std::set<unsigned> live;
        size pos{};
        totals t{};
        auto advance = [&](size end) {
            if (end == pos)
                return;
            auto &count = live.empty() ? t.unknown : live.size() == 1 ? t.owned : t.shared;
            count += end - pos;
            emit(byte_range{pos, end - pos}, std::as_const(live));
            pos = end;
        };
        for (auto e : changes_) {
            advance(e.pos);
            if (e.enter)
                live.insert(e.id);
            else
                live.erase(e.id);
        }
        advance(length_);
        return t;
    }
};
}
