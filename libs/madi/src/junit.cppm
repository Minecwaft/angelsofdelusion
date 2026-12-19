// The parent collects all cases and writes one report at finish().
export module madi:junit;
import std;
import :api;
import :report;

export namespace madi {
class junit_reporter {
  public:
    static constexpr std::string_view name = "junit";
    static constexpr bool every_case = true; // passing cases reach case_ended, with their time

    bool start(const run_info &) noexcept;
    void case_started(const case_info &) noexcept;
    void assertion_failed(const case_info &, const failure &) noexcept;
    void case_crashed(const case_info &, std::string_view what) noexcept;
    void case_ended(const case_info &, const case_result &) noexcept;
    bool finish(const summary &) noexcept;

  private:
    struct entry {
        const char *suite;
        std::string xml; // one <testcase> element
        bool failed, errored;
        std::uint64_t elapsed_ns;
    };
    stderr_reporter text_; // used in a child process
    std::vector<entry> cases_;
    std::string pending_; // <failure> and <error> elements of the running case
    std::string_view path_;
    bool child_ = false, verbose_ = false, pending_failure_ = false, pending_error_ = false;
};
}
