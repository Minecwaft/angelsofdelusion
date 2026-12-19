export module miyako:runtime;
import std;
import hoshino;

export namespace miyako {
enum class runtime_error { invalid_argument, capacity_exhausted };
template<class T> using runtime_result = hoshino::result<T, runtime_error>;

// Interpreted content for low-count actors. Calls nest substates, guard
// branches encode selectors, and action/wait suspend until a later tick.
// Only the cursor goes in the world. Publish immutable code at a checkpoint.
enum class script_op : std::uint16_t { guard, jump, call, resume, action, wait, wait_condition, wait_event, yield, stop };
struct [[=hoshino::packed{8, 4}]] instruction {
    script_op op;
    std::uint16_t argument{};
    std::uint32_t target{};
};
struct [[=hoshino::packed{64, 4}]] script_cursor {
    unsigned revision{},pc{},delay{},depth{};
    std::array<unsigned,12> stack{};
};
static_assert(sizeof(instruction)==8 && sizeof(script_cursor)==64 && alignof(script_cursor)<=64);
template<unsigned Capacity,unsigned Fuel=128> class script {
    static_assert(Capacity && Fuel);
    std::array<instruction,Capacity> code_{};
    unsigned size_{},revision_{},conditions_{};
public:
    runtime_result<void> publish(std::span<const instruction> source,unsigned revision,
                                unsigned conditions,unsigned actions) noexcept {
        using enum script_op;
        auto invalid=std::unexpected(runtime_error::invalid_argument);
        if(source.empty() || source.size()>Capacity || revision<=revision_ || source.back().op!=stop) return invalid;
        for(auto op:source) {
            if(op.op>stop || ((op.op==jump || op.op==call || op.op==guard) && op.target>=source.size()) ||
               ((op.op==guard || op.op==wait_condition) && op.argument>=conditions) || (op.op==action && op.argument>=actions) ||
               (op.op==wait && !op.argument)) return invalid;
        }
        std::copy(source.begin(),source.end(),code_.begin());
        size_=source.size();
        revision_=revision;
        conditions_=conditions;
        return {};
    }
    void cancel(script_cursor& state) const noexcept { state=script_cursor{revision_,size_?size_-1:0}; }
    bool complete(const script_cursor& state) const noexcept {
        return revision_ && state.revision==revision_ && state.pc<size_ && code_[state.pc].op==script_op::stop && !state.delay;
    }
    [[=hoshino::hot]] runtime_result<std::optional<unsigned>> step(script_cursor& state,
                                                std::span<const bool> conditions,unsigned event=~0u) const noexcept {
        using enum script_op;
        auto invalid=std::unexpected(runtime_error::invalid_argument);
        if(!revision_ || conditions.size()<conditions_) return invalid;
        auto next=state.revision==revision_ ? state : script_cursor{revision_};
        if(next.depth>next.stack.size() || next.pc>=size_) return invalid;
        if(next.delay) {
            --next.delay;
            state=next;
            return std::optional<unsigned>{};
        }
        for(unsigned i=0;i<Fuel;++i) {
            if(next.pc>=size_) return invalid;
            auto op=code_[next.pc++];
            // Exhaustive: a new script_op fails to compile until it is handled. Arms that do not
            // return run the next instruction.
            match (op.op) {
                case guard => { if(!conditions[op.argument]) next.pc=op.target; }
                case jump => { next.pc=op.target; }
                case call => {
                    if(next.depth==next.stack.size()) return std::unexpected(runtime_error::capacity_exhausted);
                    next.stack[next.depth++]=next.pc;
                    next.pc=op.target;
                }
                case resume => {
                    if(!next.depth) return invalid;
                    next.pc=std::exchange(next.stack[--next.depth],0u);
                }
                case action => {
                    state=next;
                    return std::optional<unsigned>{op.argument};
                }
                case wait_condition => {
                    if(!conditions[op.argument]) {--next.pc;state=next;return std::optional<unsigned>{};}
                }
                case wait_event => {
                    if(event==op.argument) event=~0u;
                    else {--next.pc;state=next;return std::optional<unsigned>{};}
                }
                case yield => {state=next;return std::optional<unsigned>{};}
                case wait => {
                    next.delay=op.argument-1;
                    state=next;
                    return std::optional<unsigned>{};
                }
                case stop => {
                    --next.pc;
                    state=next;
                    return std::optional<unsigned>{};
                }
            };
        }
        return std::unexpected(runtime_error::capacity_exhausted);
    }
};
}
