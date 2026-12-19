module madi;
import std;
import hoshino;
import :state;

namespace madi {
namespace {
// XML 1.0 text and attribute escaping. Control characters other than tab, newline and
// carriage return are not allowed in XML 1.0 and become '?'.
void escape(std::string &out, std::string_view text, bool attribute) {
    for (char ch : text) {
        match (ch) {
            case '&' => out += "&amp;";
            case '<' => out += "&lt;";
            case '>' => out += "&gt;";
            case '"' => out += attribute ? "&quot;" : "\"";
            case '\n' => out += attribute ? "&#10;" : "\n";
            case '\r' => out += attribute ? "&#13;" : "\r";
            case '\t' => out += attribute ? "&#9;" : "\t";
            case _ => out += static_cast<unsigned char>(ch) < 0x20 ? '?' : ch;
        };
    }
}
// Seconds with microsecond digits, without floating point: "0.001234".
void seconds(std::string &out, std::uint64_t ns) {
    const auto us = ns / 1000;
    std::format_to(std::back_inserter(out), "{}.{:06}", us / 1'000'000, us % 1'000'000);
}
void element(std::string &out, std::string_view tag, std::string_view type, std::string_view message,
             std::string_view body = {}) {
    out += '<';
    out += tag;
    out += " type=\"";
    escape(out, type, true);
    out += "\" message=\"";
    escape(out, message, true);
    if (body.empty()) {
        out += "\"/>";
        return;
    }
    out += "\">";
    escape(out, body, false);
    out += "</";
    out += tag;
    out += '>';
}
}

bool junit_reporter::start(const run_info &info) noexcept {
    child_ = info.child;
    verbose_ = info.verbose;
    if (child_)
        return text_.start(info);
    if (info.supervising)
        return false;
    path_ = info.output.empty() ? std::string_view("madi-junit.xml") : info.output;
    cases_.reserve(info.total);
    return true;
}

void junit_reporter::case_started(const case_info &c) noexcept {
    // A child gets every case boundary (every_case); its record lines keep stderr's rules.
    if (child_ && verbose_)
        text_.case_started(c);
}

void junit_reporter::assertion_failed(const case_info &c, const failure &f) noexcept {
    if (child_)
        return text_.assertion_failed(c, f);
    std::string body = std::format("{}:{}: {}", f.file, f.line, f.expression);
    if (!f.left.empty() || !f.right.empty())
        std::format_to(std::back_inserter(body), "\nleft={}\nright={}", f.left, f.right);
    if (!f.pattern.empty())
        std::format_to(std::back_inserter(body), "\npattern={}\nvalue={}", f.pattern, f.value);
    element(pending_, "failure", f.contract ? "contract" : "assertion", f.expression, body);
    pending_failure_ = true;
}

void junit_reporter::case_crashed(const case_info &c, std::string_view what) noexcept {
    if (child_)
        return text_.case_crashed(c, what);
    element(pending_, "error", "exception", what);
    pending_error_ = true;
}

void junit_reporter::case_ended(const case_info &c, const case_result &r) noexcept {
    if (child_)
        return text_.case_ended(c, r);
    char status[16], expected[16];
    // Exhaustive: a new outcome must say how JUnit reports it.
    match (r.result) {
        case outcome::faulted => {
            element(pending_, "error", "fault", std::string("native fault ") += status_text(status, r.status));
            pending_error_ = true;
        }
        case outcome::timed_out => {
            element(pending_, "error", "timeout",
                    c.timeout_ms ? std::format("exceeded {} ms", c.timeout_ms) : std::string("exceeded --timeout"));
            pending_error_ = true;
        }
        case outcome::wrong_death => {
            element(pending_, "failure", "death",
                    std::format("expected {}:{}, actual {}", c.expect == death::fault ? "fault" : "exit",
                                status_text(expected, c.expect_code), status_text(status, r.status)));
            pending_failure_ = true;
        }
        case outcome::failed or outcome::crashed => {
            if (!pending_failure_ && !pending_error_) {
                // The case ran alone in a child process, which wrote its failures to stderr.
                element(pending_, "failure", "assertion", "failed in a child process; see its stderr record lines");
                pending_failure_ = true;
            }
        }
        case outcome::passed => {}
    };
    entry e{c.suite, {}, pending_failure_ && !pending_error_, pending_error_, r.elapsed_ns};
    e.xml += "<testcase classname=\"";
    escape(e.xml, c.suite, true);
    e.xml += "\" name=\"";
    escape(e.xml, c.name, true);
    e.xml += "\" time=\"";
    seconds(e.xml, r.elapsed_ns);
    if (pending_.empty()) {
        e.xml += "\"/>";
    } else {
        e.xml += "\">";
        e.xml += pending_;
        e.xml += "</testcase>";
    }
    cases_.push_back(std::move(e));
    pending_.clear();
    pending_failure_ = pending_error_ = false;
}

bool junit_reporter::finish(const summary &s) noexcept {
    if (child_)
        return text_.finish(s);
    // One <testsuite> per madi suite, in the order suites first appear (sorted unless shuffled).
    std::vector<const char *> suites;
    for (const auto &e : cases_)
        if (std::ranges::none_of(suites, [&](const char *x) { return std::string_view(x) == e.suite; }))
            suites.push_back(e.suite);
    std::uint64_t failures = 0, errors = 0, total_ns = 0;
    for (const auto &e : cases_)
        failures += e.failed, errors += e.errored, total_ns += e.elapsed_ns;
    std::string doc = "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n";
    std::format_to(std::back_inserter(doc), "<testsuites name=\"madi\" tests=\"{}\" failures=\"{}\" errors=\"{}\" time=\"",
                   cases_.size(), failures, errors);
    seconds(doc, total_ns);
    doc += "\">\n";
    for (const char *suite : suites) {
        std::uint64_t n = 0, f = 0, x = 0, ns = 0;
        for (const auto &e : cases_)
            if (std::string_view(e.suite) == suite)
                ++n, f += e.failed, x += e.errored, ns += e.elapsed_ns;
        doc += "<testsuite name=\"";
        escape(doc, suite, true);
        std::format_to(std::back_inserter(doc), "\" tests=\"{}\" failures=\"{}\" errors=\"{}\" skipped=\"0\" time=\"", n, f, x);
        seconds(doc, ns);
        doc += "\">\n";
        for (const auto &e : cases_)
            if (std::string_view(e.suite) == suite) {
                doc += "  ";
                doc += e.xml;
                doc += '\n';
            }
        doc += "</testsuite>\n";
    }
    doc += "</testsuites>\n";
    if (auto written = hoshino::win32::write_file(madi::detail::widen(path_), doc); !written) {
        std::string line = std::format("madi: cannot write {}: {}\n", path_, written.error().message());
        (void)hoshino::win32::write(hoshino::win32::stream::error, line);
        return false;
    }
    return true;
}
}
