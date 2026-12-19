export module miyako:content;
import std;
import :runtime;
import hoshino;

export namespace miyako::content {
template<class T> using result = runtime_result<T>;
using error = runtime_error;
enum class kind:unsigned {
    selector,sequence,memory_selector,memory_sequence,condition,action,
    invert,repeat,cooldown,timeout,subtree,succeed,fail,parallel
};
enum class outcome:unsigned { failure,success,running };
struct node {
    unsigned id;
    kind op;
    unsigned first,count,arg;
};
struct cursor {
    unsigned revision{},state{},elapsed{},event{};
    std::array<unsigned,8> locals{};
};
static_assert(sizeof(node)==20 && sizeof(cursor)<=64 && alignof(cursor)<=64);
struct continuation { unsigned child{},iterations{},time{},started{}; };
template<unsigned N> struct execution {
    cursor current{};
    std::array<continuation,N> memory{};
};
template<unsigned N> struct decisions {
    outcome status{};
    std::inplace_vector<unsigned,N> actions; // N bounds the emits: one per fuel unit or transition step
};
template<unsigned N,unsigned Fuel=128> class tree {
    static_assert(N && Fuel && N<=4096);
    std::array<node,N> nodes_{};
    unsigned size_{},revision_{},conditions_{},actions_{};
    using run=execution<N>;
    using output=decisions<Fuel>;
    static constexpr auto invalid=std::unexpected(error::invalid_argument);
    void cancel(run& r,unsigned i) const noexcept {
        auto& n=nodes_[i];
        if(n.op!=kind::cooldown) r.memory[i]={};
        for(unsigned j=0;j<n.count;++j) cancel(r,n.first+j);
    }
    result<outcome> visit(unsigned i,run& r,std::span<const bool> flags,std::span<const outcome> results,
                          unsigned now,unsigned& fuel,output& out) const noexcept {
        if(!fuel) return std::unexpected(error::capacity_exhausted);
        --fuel;
        using enum kind;
        using enum outcome;
        const auto& n=nodes_[i];
        auto& m=r.memory[i];
        if(m.child>=n.count && m.child) return invalid;
        auto composite=[&](bool select,bool remember) noexcept -> result<outcome> {
            for(unsigned j=remember?m.child:0;j<n.count;++j) {
                auto value=visit(n.first+j,r,flags,results,now,fuel,out)??;
                if(value==(select?failure:success)) continue;
                if(m.started && m.child!=j) cancel(r,n.first+m.child);
                m=value==running?continuation{j,0,0,1}:continuation{};
                return value;
            }
            m={};
            return select?failure:success;
        };
        // Leaves and composites finish here; decorators (one child) fall through to the code below.
        std::optional<result<outcome>> done=match(n.op) -> std::optional<result<outcome>> {
            case condition => result<outcome>{flags[n.arg]?success:failure};
            case action => results[n.arg]>running ? result<outcome>{invalid}
                : (out.actions.push_back(n.arg), result<outcome>{results[n.arg]});
            case succeed => result<outcome>{success};
            case fail => result<outcome>{failure};
            case selector => composite(true,false);
            case sequence => composite(false,false);
            case memory_selector => composite(true,true);
            case memory_sequence => composite(false,true);
            case parallel => result<outcome>{invalid};
            case invert or repeat or cooldown or timeout or subtree => std::nullopt;
        };
        if(done) return *done;
        if(n.op==cooldown && m.started && now-m.time<n.arg) return failure;
        if(n.op==timeout) {
            if(!m.started) {m.started=1;m.time=now;}
            if(now-m.time>=n.arg) {cancel(r,i);return failure;}
        }
        auto value=visit(n.first,r,flags,results,now,fuel,out)??;
        if(value==running) return running;
        if(n.op==invert) return value==success?failure:success;
        if(n.op==repeat && value==success && ++m.iterations<n.arg) return running;
        m={};
        if(n.op==cooldown && value==success) {m.time=now;m.started=1;}
        return value;
    }
public:
    unsigned revision() const noexcept {return revision_;}
    static result<tree> compile(std::span<const node> source,unsigned revision,unsigned flags,unsigned actions,
                                  unsigned* diagnostic=nullptr) noexcept {
        if(!revision || source.empty() || source.size()>N) return invalid;
        tree p;
        std::array<unsigned,N> depth{};
        depth[0]=1;
        for(unsigned i=0;i<source.size();++i) {
            if(diagnostic) *diagnostic=i;
            auto n=source[i];
            using enum kind;
            if(!depth[i] || depth[i]>32 || !n.id || n.op>=parallel) return invalid;
            for(unsigned j=0;j<i;++j) if(source[j].id==n.id) return invalid;
            if(n.op<=memory_sequence) {if(!n.count) return invalid;}
            else if(n.op>=invert && n.op<=subtree) {
                if(n.count!=1 || ((n.op==repeat || n.op==cooldown || n.op==timeout) && !n.arg)) return invalid;
            } else if(n.count || (n.op==condition && n.arg>=flags) || (n.op==action && n.arg>=actions)) return invalid;
            if(n.count && (n.first<=i || n.first>=source.size() || n.count>source.size()-n.first)) return invalid;
            for(unsigned j=0;j<n.count;++j) {
                auto& d=depth[n.first+j];
                if(d) return invalid;
                d=depth[i]+1;
            }
            p.nodes_[i]=n;
        }
        p.size_=source.size();p.revision_=revision;p.conditions_=flags;p.actions_=actions;
        return p;
    }
    result<output> step(run& state,std::span<const bool> flags,std::span<const outcome> actions,unsigned tick) const noexcept {
        if(!revision_ || (state.current.revision && state.current.revision!=revision_) ||
           flags.size()<conditions_ || actions.size()<actions_) return invalid;
        auto next=state;
        next.current.revision=revision_;
        unsigned fuel=Fuel;
        output out{};
        out.status=visit(0,next,flags,actions,tick,fuel,out)??;
        state=next;
        return out;
    }
    result<run> migrate(const tree& old,const run& previous,bool restart) const noexcept {
        run next{};
        next.current.revision=revision_;
        if(restart || !previous.current.revision) return next;
        if(previous.current.revision!=old.revision_) return invalid;
        next.current.locals=previous.current.locals;
        for(unsigned j=0;j<old.size_;++j) {
            auto& a=old.nodes_[j];
            auto m=previous.memory[j];
            if(!m.started && !m.iterations) continue;
            unsigned i=0;
            while(i<size_ && nodes_[i].id!=a.id) ++i;
            if(i==size_ || nodes_[i].op!=a.op || a.arg!=nodes_[i].arg || m.child>=a.count) return invalid;
            auto& b=nodes_[i];
            unsigned k=0;
            while(k<b.count && nodes_[b.first+k].id!=old.nodes_[a.first+m.child].id) ++k;
            if(k==b.count) return invalid;
            m.child=k;next.memory[i]=m;
        }
        return next;
    }
};

template<class Enum> constexpr std::optional<unsigned> symbol(std::string_view name) noexcept {
    return unsigned(hoshino::reflection::enum_from_name<Enum>(name)??);
}
// Current tool ABI: envelope<"MAI1", 1> around a header and the used node prefix.
struct asset {
    using frame=hoshino::envelope<0x3149414d,1>;
    struct header { unsigned id,revision,flags,actions,count; };
    static_assert(sizeof(header)==20);
    static constexpr std::size_t bytes(unsigned count) noexcept {
        return frame::size_for(sizeof(header)+std::size_t(count)*sizeof(node));
    }
    template<unsigned N>
    static result<std::size_t> encode(unsigned id,unsigned revision,unsigned flags,unsigned actions,
                           std::span<const node> nodes,std::span<std::byte> out) noexcept {
        if(!id || nodes.size()>N || out.size()<bytes(nodes.size())) return std::unexpected(error::invalid_argument);
        auto checked=tree<N>::compile(nodes,revision,flags,actions)??;
        const auto image=out.first(bytes(nodes.size()));
        hoshino::byte_writer<> w(frame::payload_of(image));
        (void)w.put(header{id,checked.revision(),flags,actions,unsigned(nodes.size())});
        (void)w.put_bytes(std::as_bytes(nodes));
        frame::seal(image);
        return image.size();
    }
    template<unsigned N> static result<tree<N>> decode(unsigned id,std::span<const std::byte> input) noexcept {
        const auto invalid=std::unexpected(error::invalid_argument);
        const auto opened=frame::open(input);
        if(!id || !opened) return invalid;
        hoshino::byte_reader<> r(opened->payload);
        const auto h=r.take<header>();
        if(!h || h->id!=id || !h->count || h->count>N || r.remaining()!=h->count*sizeof(node)) return invalid;
        std::array<node,N> nodes{};
        std::memcpy(nodes.data(),r.rest().data(),r.remaining());
        return tree<N>::compile(std::span(nodes).first(h->count),h->revision,h->flags,h->actions);
    }
};

template<unsigned N,unsigned Versions,unsigned Fuel=128> class registry {
    static_assert(Versions>=2);
    using program=tree<N,Fuel>;
    struct version {program data;std::uint64_t tick{};};
    std::array<version,Versions> history_{};
    unsigned head_{},count_{};
public:
    const program* find(unsigned revision) const noexcept {
        for(auto& v:history_) if(revision && v.data.revision()==revision) return &v.data;
        return nullptr;
    }
    result<void> publish(const program& candidate,std::uint64_t tick,std::uint64_t oldest_tick,
                        std::span<execution<N>> actors,std::span<execution<N>> scratch,bool restart=false) noexcept {
        auto& old=history_[head_];
        if(scratch.size()<actors.size() || oldest_tick>tick || candidate.revision()<=old.data.revision() ||
           (count_ && tick<=old.tick)) return std::unexpected(error::invalid_argument);
        if(!actors.empty() && std::less<>{}(actors.data(),scratch.data()+actors.size()) &&
           std::less<>{}(scratch.data(),actors.data()+actors.size())) return std::unexpected(error::invalid_argument);
        unsigned slot=(head_+1)%Versions;
        if(count_==Versions && history_[(slot+1)%Versions].tick>oldest_tick)
            return std::unexpected(error::capacity_exhausted);
        for(unsigned i=0;i<actors.size();++i) scratch[i]=candidate.migrate(old.data,actors[i],restart)??;
        history_[slot]={candidate,tick};
        head_=slot;
        if(count_<Versions) ++count_;
        std::copy_n(scratch.begin(),actors.size(),actors.begin());
        return {};
    }
};
}

export namespace miyako::content {
inline constexpr unsigned none=~0u;
// history: re-entering this composite resumes the child it last left (shallow history);
// otherwise it always enters `initial`.
struct state {
    unsigned id,parent=none,initial=none,enter=none,update=none,exit=none;
    bool history=false;
};
struct transition {
    unsigned from,to,priority,event=none,guard=none,after{};
};
template<unsigned States,unsigned Edges> class hierarchy {
    static_assert(States && States<=256);
    std::array<state,States> states_{};
    std::array<transition,Edges> edges_{};
    unsigned revision_{},flags_{};
    static constexpr auto invalid=std::unexpected(error::invalid_argument);
public:
    struct instance {
        cursor current{};
        std::array<unsigned,States> history{};
    };
    static result<hierarchy> compile(std::array<state,States> states,std::array<transition,Edges> edges,
                                     unsigned revision,unsigned flags,unsigned actions) noexcept {
        if(!revision || states[0].parent!=none) return invalid;
        for(unsigned i=0;i<States;++i) {
            auto s=states[i];
            if(!s.id || (i && s.parent>=i) ||
               (s.initial!=none && (s.initial>=States || states[s.initial].parent!=i))) return invalid;
            for(auto a:{s.enter,s.update,s.exit}) if(a!=none && a>=actions) return invalid;
            for(unsigned j=0;j<i;++j) if(states[j].id==s.id) return invalid;
        }
        for(auto e:edges) if(e.from>=States || e.to>=States || (e.guard!=none && e.guard>=flags)) return invalid;
        hierarchy h;
        h.states_=states;h.edges_=edges;h.revision_=revision;h.flags_=flags;
        return h;
    }
    // Only preserve a suspended state if its entire active ancestry
    // survives. History entries are child indices in their owning revision.
    result<instance> migrate(const hierarchy& previous,const instance& source,bool restart=false) const noexcept {
        if(!revision_) return invalid;
        if(restart || !source.current.revision) return instance{};
        if(source.current.revision!=previous.revision_ || source.current.state>=States) return invalid;
        auto mapped=[&](unsigned old) noexcept {
            if(old<States) for(unsigned i=0;i<States;++i)
                if(states_[i].id==previous.states_[old].id) return i;
            return none;
        };
        instance next{};
        next.current=source.current;
        next.current.revision=revision_;
        next.current.state=mapped(source.current.state);
        for(unsigned i=source.current.state;i!=none;i=previous.states_[i].parent) {
            auto j=mapped(i);
            if(j==none || states_[j].parent!=mapped(previous.states_[i].parent)) return invalid;
        }
        for(unsigned i=0;i<States;++i) if(source.history[i]) {
            auto parent=mapped(i),child=mapped(source.history[i]-1);
            if(parent==none || child==none || states_[child].parent!=parent) return invalid;
            next.history[parent]=child+1;
        }
        return next;
    }
    using output=decisions<2*States+1>;
    result<output> step(instance& saved,std::span<const bool> flags,unsigned event=none) const noexcept {
        if(!revision_ || flags.size()<flags_ || saved.current.state>=States ||
           (saved.current.revision && saved.current.revision!=revision_)) return invalid;
        auto next=saved;
        auto& c=next.current;
        output out{};
        auto emit=[&](unsigned id){if(id!=none) out.actions.push_back(id);};
        unsigned target=0;
        if(c.revision) {
            const transition* chosen=nullptr;
            for(unsigned i=c.state;i!=none && !chosen;i=states_[i].parent)
                for(auto& e:edges_) if(e.from==i && e.after<=c.elapsed && (e.guard==none || flags[e.guard]) &&
                    (e.event==none || e.event==event) && (!chosen || chosen->priority<e.priority)) chosen=&e;
            if(!chosen) {
                emit(states_[c.state].update);
                if(c.elapsed!=none) ++c.elapsed;
                c.event=event;saved=next;
                return out;
            }
            target=chosen->to;
            c.event=chosen->event==none?event:none;
        } else {c.state=none;c.revision=revision_;c.event=event;}
        std::array<unsigned,States> path{};
        unsigned n=0;
        for(auto i=target;i!=none;i=states_[i].parent) path[n++]=i;
        unsigned common=none;
        for(auto i=c.state;i!=none;i=states_[i].parent) {
            if(i!=target && std::find(path.begin(),path.begin()+n,i)!=path.begin()+n) {common=i;break;}
            emit(states_[i].exit);
            auto parent=states_[i].parent;
            if(parent!=none && states_[parent].history) next.history[parent]=i+1;
        }
        if(common!=none) {
            while(n && path[n-1]!=common) --n;
            --n;
        }
        while(n) emit(states_[path[--n]].enter);
        c.state=target;c.elapsed=0;
        for(;;) {
            auto child=states_[c.state].history && next.history[c.state]?next.history[c.state]-1:states_[c.state].initial;
            if(child==none) break;
            if(child>=States || states_[child].parent!=c.state) return invalid;
            c.state=child;emit(states_[child].enter);
        }
        saved=next;
        return out;
    }
};
}
