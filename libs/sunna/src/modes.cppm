export module sunna:modes;
import std;
import hoshino;
import :api;
import :wire;
import :prediction;

export namespace sunna {
// Keep the network record canonical even with an odd number of small inputs.
// Reserved bytes are explicit and must be zero on receipt.
template<class Inputs,unsigned Pad=(8-sizeof(Inputs)%8)%8>
struct [[=wire{}]] turn_confirmation {
    std::uint64_t turn;
    Inputs commands;
    std::array<std::byte,Pad> reserved{};
    std::uint64_t digest;
    constexpr turn_confirmation()=default;
    constexpr turn_confirmation(std::uint64_t t,const Inputs& in,std::uint64_t hash) noexcept
        :turn(t),commands(in),digest(hash) {}
    constexpr bool valid() const noexcept { return reserved==std::array<std::byte,Pad>{}; }
};
template<class Inputs> struct [[=wire{}]] turn_confirmation<Inputs,0> {
    std::uint64_t turn;
    Inputs commands;
    std::uint64_t digest;
    constexpr bool valid() const noexcept { return true; }
};

template<class G,unsigned Players,unsigned History,unsigned Delay=0>
class lockstep_session {
    static_assert(Players && History>Delay);
public:
    using inputs=std::array<typename G::input,Players>;
    using state=typename G::state;
    static void advance(state& s,const inputs& commands,std::uint64_t turn) noexcept {
        G::advance(s,commands,turn);
    }
    using confirmation=turn_confirmation<inputs>;
private:
    struct row { inputs commands{}; std::array<bool,Players> ready{}; };
    std::array<row,History> ring_{};
    state current_;
    std::uint64_t turn_{};
    bool halted_{};
public:
    explicit lockstep_session(state initial) noexcept : current_(initial) {}
    const state& current() const noexcept { return current_; }
    auto turn() const noexcept { return turn_; }
    bool halted() const noexcept { return halted_; }
    // Delay is in transport clock turns. Missing commands stall without
    // synthesizing defaults. Exact retries are idempotent.
    result<bool> submit(unsigned seat,std::uint64_t turn,const G::input& command) noexcept {
        if(halted_ || seat>=Players || turn<=turn_ || turn-turn_>History)
            return std::unexpected(error::invalid_argument);
        auto& r=ring_[turn%History];
        if(r.ready[seat]) {
            if(r.commands[seat]!=command) return std::unexpected(error::malformed);
            return false;
        }
        r.commands[seat]=command;
        r.ready[seat]=true;
        return true;
    }
    [[=hoshino::hot]] result<confirmation> confirm(std::uint64_t clock) noexcept {
        if(halted_) return std::unexpected(error::protocol_mismatch);
        if(clock<=turn_ || clock-turn_<=Delay) return std::unexpected(error::backpressure);
        auto& r=ring_[(turn_+1)%History];
        for(bool ready:r.ready) if(!ready) return std::unexpected(error::backpressure);
        G::advance(current_,r.commands,++turn_);
        confirmation c{turn_,r.commands,G::digest(current_)};
        r={};
        return c;
    }
    [[=hoshino::hot]] result<void> follow(const confirmation& c) noexcept {
        if(!c.valid()) return std::unexpected(error::malformed);
        if(halted_ || c.turn<=turn_ || c.turn-turn_!=1) return std::unexpected(error::invalid_argument);
        auto next=current_;
        G::advance(next,c.commands,c.turn);
        if(G::digest(next)!=c.digest) {
            halted_=true;
            return std::unexpected(error::protocol_mismatch);
        }
        current_=next;
        turn_=c.turn;
        ring_[turn_%History]={};
        return {};
    }
    result<void> recover(std::uint64_t turn,const state& s,std::uint64_t digest) noexcept {
        if(turn<turn_ || G::digest(s)!=digest) return std::unexpected(error::protocol_mismatch);
        current_=s;
        turn_=turn;
        ring_={};
        halted_=false;
        return {};
    }
};

// Every seat, including a listen host's local seat, uses the same Window.
// The authority alone confirms consecutive turns. Keep confirmed state plus
// one bounded speculative suffix. Replay only when a command differs.
template<class Session,unsigned Window> class predicted_turns {
    static_assert(Window>0);
    using inputs=typename Session::inputs;
    using state=typename Session::state;
    Session confirmed_;
    state predicted_;
    reconciler<inputs,Window> pending_{};
public:
    explicit predicted_turns(state initial) noexcept : confirmed_(initial),predicted_(initial) {
        pending_.reset(confirmed_.turn());
    }
    const state& current() const noexcept { return predicted_; }
    auto confirmed() const noexcept { return confirmed_.turn(); }
    [[=hoshino::hot]] result<void> predict(const inputs& commands) noexcept {
        if(confirmed_.halted()) return std::unexpected(error::protocol_mismatch);
        return pending_.template predict<Session>(predicted_,commands);
    }
    [[=hoshino::hot]] result<unsigned> reconcile(const Session::confirmation& c) noexcept {
        confirmed_.follow(c)??;
        const bool predicted=pending_.depth()!=0;
        const bool matched=predicted && pending_[c.turn]==c.commands;
        if(matched) {
            pending_.confirm(c.turn);
            return 0;
        }
        return pending_.template correct<Session>(c.turn,predicted_,confirmed_.current()) + unsigned(predicted);
    }
    result<void> recover(std::uint64_t turn,const state& s,std::uint64_t digest) noexcept {
        confirmed_.recover(turn,s,digest)??;
        predicted_=s;
        pending_.reset(confirmed_.turn());
        return {};
    }
};

// Snapshot this with the simulation. Presentation never advances this clock.
struct gameplay_rate {
    std::uint32_t paused{}, phase{};
    constexpr result<bool> step(unsigned numerator,unsigned denominator) noexcept {
        if(!denominator || numerator>denominator || phase>=denominator)
            return std::unexpected(error::invalid_argument);
        if(paused) { --paused; return false; }
        if(phase>=denominator-numerator) { phase-=denominator-numerator; return true; }
        phase+=numerator;
        return false;
    }
};

}
