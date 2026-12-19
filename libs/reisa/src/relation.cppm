export module reisa:relation;
import std;
import hoshino;
import :core;

export namespace reisa {
struct relation_link {
    entity self;
    entity parent; // null for roots
};

class relation_store {
public:
    static constexpr std::uint32_t none = ~0u;

    relation_store() = default;
    relation_store(relation_store &&) noexcept = default;
    relation_store &operator=(relation_store &&) noexcept = default;

    inline static result<relation_store> open(std::uint32_t capacity, std::uint32_t max_depth) noexcept {
        if (max_depth == 0 || max_depth > max_levels)
            return std::unexpected(error::invalid_argument);
        relation_store s;
        s.max_depth_ = max_depth;
        s.nodes_ = slab<node>::open(capacity, 6)??;
        s.order_ = slab<relation_link>::open(capacity, 7)??;
        return s;
    }

    // Makes `child` a child of `parent`. Both must be live entities (the world checks).
    inline result<void> attach(entity child, entity parent) noexcept {
        const std::uint32_t c = child.index(), p = parent.index();
        if (c == p)
            return std::unexpected(error::invalid_relation);
        cover(std::max(c, p) + 1)??;
        if (member(c) && nodes_[c].parent == parent)
            return std::unexpected(error::already_present);
        // Cycle check: the child must not be an ancestor of the new parent. Only a child with
        // children can be anyone's ancestor.
        if (member(c) && nodes_[c].first_child != none && member(p))
            for (std::uint32_t a = p; a != none; a = parent_index(a))
                if (a == c)
                    return std::unexpected(error::cycle_detected);
        const std::uint32_t parent_depth = member(p) ? nodes_[p].depth : 0;
        const std::uint32_t height = member(c) ? subtree_height(c) : 0;
        if (parent_depth + 1 + height >= max_depth_)
            return std::unexpected(error::capacity_exhausted);
        if (!member(p))
            place(parent, p, 0);
        std::uint32_t old_parent = none;
        if (!member(c))
            place(child, c, parent_depth + 1);
        else {
            old_parent = parent_index(c);
            unlink(c);
            shift_subtree(c, parent_depth + 1);
        }
        node &n = nodes_[c];
        n.parent = parent;
        n.prev = none;
        n.next = nodes_[p].first_child;
        if (n.next != none)
            nodes_[n.next].prev = c;
        nodes_[p].first_child = c;
        order_.data()[n.slot].parent = parent;
        if (old_parent != none)
            prune(old_parent);
        return {};
    }

    // Makes `child` a root (depth 0) with its subtree.
    inline result<void> detach(entity child) noexcept {
        const std::uint32_t c = child.index();
        if (!member(c) || nodes_[c].parent.is_null())
            return std::unexpected(error::component_missing);
        const std::uint32_t old_parent = parent_index(c);
        unlink(c);
        nodes_[c].parent = entity::null();
        if (nodes_[c].first_child == none) {
            // A leaf leaves the relation straight from its bucket (no trip through depth 0).
            remove_from_order(c);
            nodes_[c] = node{};
        } else {
            order_.data()[nodes_[c].slot].parent = entity::null();
            shift_subtree(c, 0);
        }
        prune(old_parent);
        return {};
    }

    // Removes e: its children become roots, e leaves the order.
    inline void erase(entity e) noexcept {
        const std::uint32_t i = e.index();
        if (!member(i))
            return;
        // Detaching the last child prunes e itself when e has no parent.
        while (member(i) && nodes_[i].first_child != none)
            (void)detach(order_entity(nodes_[i].first_child));
        if (!member(i))
            return;
        const std::uint32_t old_parent = parent_index(i);
        if (old_parent != none)
            unlink(i);
        remove_from_order(i);
        nodes_[i] = node{};
        if (old_parent != none)
            prune(old_parent);
    }

    inline bool contains(entity e) const noexcept {
        return member(e.index()) && order_.data()[nodes_[e.index()].slot].self == e;
    }
    inline entity parent(entity e) const noexcept { return contains(e) ? nodes_[e.index()].parent : entity::null(); }
    inline std::uint32_t depth(entity e) const noexcept { return contains(e) ? nodes_[e.index()].depth : none; }
    inline std::uint32_t size() const noexcept { return count_; }
    inline std::uint32_t levels() const noexcept { return levels_; }

    // Members in topological order (parents before children).
    inline std::span<const relation_link> order() const noexcept { return {order_.data(), count_}; }
    inline std::span<const relation_link> level(std::uint32_t d) const noexcept {
        if (d >= levels_)
            return {};
        return {order_.data() + start_[d], end_of(d) - start_[d]};
    }

    template <class Fn> inline void each_child(entity e, Fn &&fn) const {
        if (!contains(e))
            return;
        for (std::uint32_t k = nodes_[e.index()].first_child; k != none; k = nodes_[k].next)
            fn(order_entity(k));
    }
    // Every descendant of e in preorder (not e itself).
    template <class Fn> inline void each_descendant(entity e, Fn &&fn) const {
        if (!contains(e))
            return;
        const std::uint32_t r = e.index();
        walk(r, [&](std::uint32_t k) {
            if (k != r)
                fn(order_entity(k));
        });
    }

    inline void clear() noexcept {
        for (std::uint32_t k = 0; k < count_; ++k)
            nodes_[order_.data()[k].self.index()] = node{};
        count_ = 0;
        levels_ = 0;
    }

    // Snapshot state (:snapshot).
    template <class V> inline void visit_state(this auto &self, V &v) {
        v.state(self.count_);
        v.state(self.levels_);
        if constexpr (V::restoring)
            if (v.failed || self.levels_ > self.max_depth_ || self.levels_ > self.count_ || (!self.levels_ != !self.count_)) return v.fail();
        v.state_array(self.order_, self.count_);
        v.state_span(self.start_.data(), self.levels_);
        if constexpr (!V::restoring)
            for (std::uint32_t k = 0; k < self.count_; ++k)
                v.hash_only(self.nodes_.data() + self.order_.data()[k].self.index(), 1);
        v.local(self.covered_);
        v.local_array(self.nodes_, self.covered_);
        if constexpr (V::restoring) {
            if (v.failed || self.covered_ < self.count_ || !self.order_.ensure(self.covered_)) return v.fail();
            for (std::uint32_t d = 0; d < self.levels_; ++d)
                if ((!d && self.start_[d]) || self.start_[d] >= self.end_of(d) || self.end_of(d) > self.count_) return v.fail();
            std::uint32_t members = 0, roots = 0, children = 0;
            for (std::uint32_t i = 0; i < self.covered_; ++i) {
                const auto &n = self.nodes_[i];
                if (n.slot == none) {
                    if (n.first_child != none || !n.parent.is_null() || n.next != none || n.prev != none) return v.fail();
                    continue;
                }
                ++members;
                if (n.slot >= self.count_ || n.depth >= self.levels_ || n.slot < self.start_[n.depth] ||
                    n.slot >= self.end_of(n.depth)) return v.fail();
                const auto link = self.order_[n.slot];
                if (link.self.index() != i || link.parent != n.parent) return v.fail();
                if (n.parent.is_null()) {
                    if (n.depth || n.prev != none || n.next != none) return v.fail();
                    ++roots;
                } else {
                    const auto p = n.parent.index();
                    if (!self.member(p) || self.nodes_[p].depth + 1 != n.depth) return v.fail();
                }
                auto prev = none;
                for (auto c = n.first_child; c != none; c = self.nodes_[c].next) {
                    if (!self.member(c) || ++children > self.count_ || self.nodes_[c].prev != prev ||
                        self.nodes_[c].parent != link.self) return v.fail();
                    prev = c;
                }
            }
            if (members != self.count_ || roots + children != self.count_) return v.fail();
        }
    }

private:
    static constexpr std::uint32_t max_levels = 256;

    // 32 bytes; two nodes per cache line.
    struct [[gnu::explicit_padding, gnu::size_le(32), gnu::align_eq(8)]] node {
        entity parent = entity::null();
        std::uint32_t first_child = none;
        std::uint32_t next = none;
        std::uint32_t prev = none;
        std::uint32_t slot = none; // position in order_; none = not a member
        std::uint32_t depth = 0;
    };
    static_assert(sizeof(node) == 32);

    inline result<void> cover(std::uint32_t count) noexcept {
        if (count <= covered_) [[likely]]
            return {};
        const std::uint32_t old = covered_;
        nodes_.ensure(count)??;
        order_.ensure(count)??;
        for (std::uint32_t k = old; k < count; ++k)
            nodes_[k] = node{};
        covered_ = count;
        return {};
    }

    inline bool member(std::uint32_t i) const noexcept { return i < covered_ && nodes_.data()[i].slot != none; }
    inline std::uint32_t parent_index(std::uint32_t i) const noexcept {
        const entity p = nodes_[i].parent;
        return p.is_null() ? none : p.index();
    }
    inline entity order_entity(std::uint32_t i) const noexcept { return order_.data()[nodes_[i].slot].self; }

    // Drops member i if it has neither a parent nor children.
    inline void prune(std::uint32_t i) noexcept {
        if (member(i) && nodes_[i].parent.is_null() && nodes_[i].first_child == none) {
            remove_from_order(i);
            nodes_[i] = node{};
        }
    }
    inline std::uint32_t end_of(std::uint32_t d) const noexcept { return d + 1 < levels_ ? start_[d + 1] : count_; }

    // Preorder over the subtree rooted at r, without a stack (parent links lead back up).
    template <class Fn> inline void walk(std::uint32_t r, Fn &&fn) const {
        std::uint32_t k = r;
        for (;;) {
            fn(k);
            if (nodes_[k].first_child != none) {
                k = nodes_[k].first_child;
                continue;
            }
            while (k != r && nodes_[k].next == none)
                k = parent_index(k);
            if (k == r)
                return;
            k = nodes_[k].next;
        }
    }

    inline std::uint32_t subtree_height(std::uint32_t r) const noexcept {
        const std::uint32_t base = nodes_[r].depth;
        std::uint32_t h = 0;
        walk(r, [&](std::uint32_t k) { h = std::max(h, nodes_[k].depth - base); });
        return h;
    }

    // Moves the subtree rooted at r so that r sits at depth d.
    inline void shift_subtree(std::uint32_t r, std::uint32_t d) noexcept {
        const std::uint32_t from = nodes_[r].depth;
        if (from == d)
            return;
        walk(r, [&](std::uint32_t k) {
            const entity e = order_entity(k);
            const std::uint32_t nd = nodes_[k].depth - from + d;
            remove_from_order(k);
            place(e, k, nd);
        });
    }

    inline void unlink(std::uint32_t c) noexcept {
        node &n = nodes_[c];
        if (n.prev != none)
            nodes_[n.prev].next = n.next;
        else if (!n.parent.is_null())
            nodes_[n.parent.index()].first_child = n.next;
        if (n.next != none)
            nodes_[n.next].prev = n.prev;
        n.prev = n.next = none;
    }

    // Inserts e (index i) at the end of bucket d; every higher bucket shifts right by one.
    inline void place(entity e, std::uint32_t i, std::uint32_t d) noexcept {
        while (levels_ <= d)
            start_[levels_++] = count_;
        relation_link *order = order_.data();
        std::uint32_t hole = count_++;
        for (std::uint32_t b = levels_ - 1; b > d; --b) {
            if (start_[b] != hole) {
                order[hole] = order[start_[b]];
                nodes_[order[hole].self.index()].slot = hole;
            }
            hole = start_[b]++;
        }
        order[hole] = {e, nodes_[i].parent};
        nodes_[i].slot = hole;
        nodes_[i].depth = d;
    }

    // Erases the member at index i; every higher bucket shifts left by one.
    inline void remove_from_order(std::uint32_t i) noexcept {
        relation_link *order = order_.data();
        const std::uint32_t d = nodes_[i].depth;
        std::uint32_t hole = nodes_[i].slot;
        for (std::uint32_t b = d; b < levels_; ++b) {
            const std::uint32_t last = end_of(b) - 1; // bucket b is non-empty when b == d
            if (b > d)
                --start_[b]; // bucket b now begins at the hole left below it
            if (last != hole) {
                order[hole] = order[last];
                nodes_[order[hole].self.index()].slot = hole;
            }
            hole = last;
        }
        --count_;
        nodes_[i].slot = none;
        while (levels_ > 0 && start_[levels_ - 1] == count_)
            --levels_;
    }

    slab<node> nodes_;
    slab<relation_link> order_;
    std::array<std::uint32_t, max_levels> start_{};
    std::uint32_t covered_ = 0;
    std::uint32_t count_ = 0;
    std::uint32_t levels_ = 0;
    std::uint32_t max_depth_ = 0;
};
struct pair_edge {
    entity source;
    entity target;
};

class pair_store {
public:
    pair_store() = default;
    pair_store(pair_store &&) noexcept = default;
    pair_store &operator=(pair_store &&) noexcept = default;

    // `capacity`: entity slots (indices below it); `max_edges`: edges at most.
    inline static result<pair_store> open(std::uint32_t capacity, std::uint32_t max_edges) noexcept {
        if (capacity == 0 || max_edges == 0)
            return std::unexpected(error::invalid_argument);
        pair_store s;
        s.max_edges_ = max_edges;
        s.capacity_ = capacity;
        s.edges_ = slab<pair_edge>::open(max_edges, 1)??;
        s.heads_=slab<head>::open(capacity,2)??;
        s.links_=slab<link>::open(max_edges,4)??;
        s.scratch_=slab<std::uint32_t>::open(max_edges,5)??;
        for (slab<entity> *list : {&s.out_, &s.in_}) {
            *list = slab<entity>::open(max_edges, 3)??;
        }
        if (auto map = decltype(s.slots_)::open(max_edges)) s.slots_ = std::move(*map);
        else return std::unexpected(error::reserve_failed);
        return s;
    }

    inline result<void> attach(entity source, entity target) noexcept {
        if (source.index() >= capacity_ || target.index() >= capacity_ || source.index() == target.index())
            return std::unexpected(error::invalid_relation);
        if (!compatible(source) || !compatible(target)) return std::unexpected(error::entity_dead);
        const std::uint64_t k = key(source, target);
        // Below capacity insert can fail only for a duplicate. Avoid a
        // second hash probe on every successful attachment.
        if (count_ == max_edges_)
            return std::unexpected(slots_.find(k) ? error::already_present : error::capacity_exhausted);
        edges_.ensure(count_ + 1)??;
        const auto end = std::max(source.index(), target.index()) + 1;
        prepare(end,count_+1)??;
        if (!slots_.insert(k, count_))
            return std::unexpected(error::already_present);
        edges_[count_++] = {source, target};
        connect(count_-1);
        changed();
        return {};
    }
    // component_missing when the edge does not exist.
    inline result<void> detach(entity source, entity target) noexcept {
        const std::uint32_t *slot = slots_.find(key(source, target));
        if (!slot || edges_[*slot].source != source || edges_[*slot].target != target)
            return std::unexpected(error::component_missing);
        const std::uint32_t at = *slot;
        (void)slots_.erase(key(source, target));
        unlink(at);
        if (const std::uint32_t last = --count_; at != last) {
            unlink(last);
            edges_[at] = edges_[last];
            connect(at);
            *slots_.find_mut(key(edges_[at].source, edges_[at].target)) = at;
        }
        changed();
        return {};
    }
    inline std::optional<unsigned> index_of(entity source,entity target) const noexcept {
        const auto* slot=slots_.find(key(source,target));
        if(!slot || edges_[*slot].source!=source || edges_[*slot].target!=target) return {};
        return *slot;
    }
    inline bool related(entity source, entity target) const noexcept {
        return index_of(source,target).has_value();
    }

    // Every target of `source`, or every source of `target`, in edge order. The span stays valid
    // until the next attach, detach or erase.
    inline std::span<const entity> targets(entity source) noexcept { return range(source, true); }
    inline std::span<const entity> sources(entity target) noexcept { return range(target, false); }

    inline void erase(entity e) noexcept {
        if(e.index()>=extent_) return;
        for(unsigned d:{0u,1u}) {
            while(auto first=heads_[e.index()].first[d]) {
                auto edge=edges_[first-1];
                if (endpoint(edge,d)!=e) break;
                (void)detach(edge.source,edge.target);
            }
        }
    }

    inline std::uint32_t size() const noexcept { return count_; }
    inline std::span<const pair_edge> edges() const noexcept { return {edges_.data(), count_}; }
    inline void clear() noexcept {
        std::fill_n(heads_.data(), extent_, head{});
        count_ = 0;
        extent_ = 0;
        slots_.clear();
        changed();
    }

    // Snapshot state (:snapshot): the edges; the map and index are rebuilt from them.
    template <class V> inline void visit_state(this auto &self, V &v) {
        v.state(self.count_);
        if constexpr (V::restoring)
            if (self.count_ > self.max_edges_ || !self.edges_.ensure(std::max(1u, self.count_))) {
                v.fail();
                return;
            }
        v.state_array(self.edges_, self.count_);
        if constexpr (V::restoring) {
            if (v.failed) return;
            self.slots_.clear();
            std::fill_n(self.heads_.data(), self.extent_, head{});
            self.extent_ = 0;
            for (std::uint32_t i = 0; i < self.count_; ++i) {
                const auto [source, target] = self.edges_[i];
                if (source.index() >= self.capacity_ || target.index() >= self.capacity_ || source.index() == target.index() ||
                    self.slots_.find(key(source, target)) || !self.slots_.insert(key(source, target), i)) return v.fail();
                const auto end = std::max(source.index(), target.index()) + 1;
                if(!self.compatible(source) || !self.compatible(target) || !self.prepare(end,self.count_)) return v.fail();
                self.connect(i);
            }
            self.changed();
        }
    }

private:
    static inline std::uint64_t key(entity source, entity target) noexcept {
        return (std::uint64_t{source.index()} << 32) | target.index();
    }

    // One-based slots leave zero available for empty lists.
    struct [[gnu::size_le(64)]] link { std::uint32_t prev[2],next[2]; };
    struct [[gnu::size_le(64)]] head {
        std::uint32_t first[2],offset[2],length[2];
        std::uint64_t epoch[2];
    };
    static constexpr entity endpoint(pair_edge e,unsigned d) noexcept { return d ? e.target : e.source; }
    // Adjacency heads are indexed by slot. A new generation may reuse the
    // slot only after the old generation's last incoming or outgoing edge.
    inline bool compatible(entity e) const noexcept {
        if(!e.generation()) return false;
        if(e.index()>=extent_) return true;
        const auto& h=heads_[e.index()];
        if(h.first[0]) return edges_[h.first[0]-1].source==e;
        return !h.first[1] || edges_[h.first[1]-1].target==e;
    }
    result<void> prepare(unsigned end,unsigned n) noexcept {
        if(end>extent_) {
            heads_.ensure(end)??;
            std::fill(heads_.data()+extent_,heads_.data()+end,head{});
            extent_=end;
        }
        links_.ensure(n)??;
        scratch_.ensure(n)??;
        out_.ensure(n)??;
        return in_.ensure(n);
    }
    void connect(unsigned i) noexcept {
        for(unsigned d:{0u,1u}) {
            auto& first=heads_[endpoint(edges_[i],d).index()].first[d];
            links_[i].prev[d]=0;
            links_[i].next[d]=first;
            if(first) links_[first-1].prev[d]=i+1;
            first=i+1;
        }
    }
    void unlink(unsigned i) noexcept {
        for(unsigned d:{0u,1u}) {
            auto prev=links_[i].prev[d],next=links_[i].next[d];
            if(prev) links_[prev-1].next[d]=next;
            else heads_[endpoint(edges_[i],d).index()].first[d]=next;
            if(next) links_[next-1].prev[d]=prev;
        }
    }
    void changed() noexcept {
        used_[0]=used_[1]=0;
        if(!++epoch_) {
            for(unsigned i=0;i<extent_;++i) heads_[i].epoch[0]=heads_[i].epoch[1]=0;
            ++epoch_;
        }
    }
    inline std::span<const entity> range(entity e,bool outgoing) noexcept {
        if(e.index()>=extent_) return {};
        unsigned d=!outgoing;
        auto& h=heads_[e.index()];
        auto first=h.first[d];
        if(!first || endpoint(edges_[first-1],d)!=e) return {};
        auto* list=(outgoing?out_:in_).data();
        if(h.epoch[d]!=epoch_) {
            unsigned n=0;
            for(auto k=first;k;k=links_[k-1].next[d]) scratch_[n++]=k-1;
            std::sort(scratch_.data(),scratch_.data()+n);
            h.offset[d]=used_[d];
            h.length[d]=n;
            h.epoch[d]=epoch_;
            for(unsigned k=0;k<n;++k) list[used_[d]++]=endpoint(edges_[scratch_[k]],1-d);
        }
        return {list+h.offset[d],h.length[d]};
    }
    slab<head> heads_;
    slab<link> links_;
    slab<std::uint32_t> scratch_;
    std::uint32_t used_[2]{};
    std::uint64_t epoch_=1;
    slab<pair_edge> edges_;
    hoshino::bounded_map<std::uint64_t, std::uint32_t> slots_;
    slab<entity> out_, in_;                    // targets by source, sources by target
    std::uint32_t count_ = 0;
    std::uint32_t extent_ = 0; // one past the highest entity index on any edge
    std::uint32_t capacity_ = 0;
    std::uint32_t max_edges_ = 0;
};

template<class Value> class pair_payloads {
    static_assert(std::is_trivially_copyable_v<Value>);
    pair_store pairs_;
    startup_array<Value> values_;
public:
    static result<pair_payloads> open(unsigned capacity,unsigned edges) noexcept {
        pair_payloads out;
        out.pairs_=pair_store::open(capacity,edges)??;
        out.values_=make_array<Value>(edges)??;
        return out;
    }
    result<void> attach(entity a,entity b,const Value& value) noexcept {
        pairs_.attach(a,b)??;
        values_[pairs_.size()-1]=value;
        return {};
    }
    result<void> detach(entity a,entity b) noexcept {
        auto slot=pairs_.index_of(a,b);
        if(!slot) return std::unexpected(error::component_missing);
        pairs_.detach(a,b)??;
        if(*slot<pairs_.size()) values_[*slot]=values_[pairs_.size()];
        return {};
    }
    std::optional<Value> get(entity a,entity b) const noexcept {
        if(auto i=pairs_.index_of(a,b)) return values_[*i];
        return {};
    }
    auto targets(entity e) noexcept {return pairs_.targets(e);}
    auto sources(entity e) noexcept {return pairs_.sources(e);}
    void clear() noexcept {pairs_.clear();}
};
}
