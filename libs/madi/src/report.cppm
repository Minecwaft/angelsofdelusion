export module madi:report;
import std;
import hoshino;
import :api;

export namespace madi {
struct [[=hoshino::interface_ref{"reporter_ref"}]] reporter_protocol {
    bool start(const run_info &) noexcept;
    void case_started(const case_info &) noexcept;
    void assertion_failed(const case_info &, const failure &) noexcept;
    void case_crashed(const case_info &, std::string_view what) noexcept;
    void case_ended(const case_info &, const case_result &) noexcept;
    bool finish(const summary &) noexcept;
};

class stderr_reporter {
  public:
    static constexpr std::string_view name = "stderr";
    bool start(const run_info &) noexcept;
    void case_started(const case_info &) noexcept;
    void assertion_failed(const case_info &, const failure &) noexcept;
    void case_crashed(const case_info &, std::string_view what) noexcept;
    void case_ended(const case_info &, const case_result &) noexcept;
    bool finish(const summary &) noexcept;

  private:
    // One record line, written as consecutive pieces plus '\n', with no temporary string.
    void record(std::initializer_list<std::string_view> parts) noexcept;
    bool flush() noexcept;
    bool verbose_ = false, child_ = false, bad_ = false;
};
}

export namespace madi {
using hoshino::status_text;
}
