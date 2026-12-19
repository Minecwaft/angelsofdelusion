import madi;
import madi_cases;
import madi_reexport;
import madi_large;
import madi_features;
import madi_printer_checks;

[[=madi::Suite{"Local"}]] void runner_case() { madi::EXPECT!(true); }
consteval { madi::build_runner({.reporters = {^^madi::stderr_reporter, ^^madi::junit_reporter}}); }
