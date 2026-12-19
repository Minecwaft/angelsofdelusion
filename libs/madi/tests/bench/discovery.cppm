export module madi_bench_tests.discovery;
import std;
import hoshino;
import madi;
import madi.bench;
namespace discovery_probe {
namespace cases {
template<class T> concept unrelated_concept=sizeof(T)>1;
template<class T> struct fixture { T value; };
template<class T> inline constexpr auto variable=sizeof(T);
[[=madi::Suite{"probe","first"}]] void check() {}
namespace nested {
[[=madi::bench::Benchmark{"probe","second"}]] void measure() {}
template<class T> [[=madi::bench::Benchmark{"probe","third"},=madi::bench::types{^^double}]]
void typed() {}
template<class T> auto unrelated() {return T::must_never_instantiate();}
}
namespace duplicate=nested;
namespace generated {
[[=madi::Suite{"probe","excluded"}]] void excluded() {}
}
}

template<class Visit> consteval void walk(std::meta::info scope,std::meta::info tag,
    std::meta::info owner,std::string_view generated,Visit &visit) {
    using namespace std::meta;
    for(auto m:members_of(scope,access_context::unprivileged())) {
        if(is_namespace_alias(m)) continue;
        // A namespace can contain concepts and templates that do not
        // support this annotation query. Filter before asking for notes.
        if(!is_namespace(m) && !is_function(m) && !is_function_template(m) &&
           !is_variable(m) && !is_type(m) && !is_type_alias(m)) continue;
        if(!annotations_of_with_type(m,tag).empty()) visit(m,annotations_of(m));
        if(is_namespace(m) && !hoshino::reflection::skip_namespace(m,owner,generated))
            walk(m,tag,owner,generated,visit);
    }
}

consteval auto labels(std::meta::info tag,std::meta::info owner) {
    std::vector<std::string_view> names;
    auto add=[&](std::meta::info m,auto notes) {
        if(notes.empty()) throw "missing marker";
        names.push_back(std::define_static_string(std::meta::identifier_of(m)));
    };
    walk(^^cases,tag,owner,"generated",add);
    return std::define_static_array(names);
}
constexpr auto suites=labels(^^madi::Suite,^^madi);
constexpr auto benchmarks=labels(^^madi::bench::Benchmark,^^madi::bench);
static_assert(suites.size()==1 && suites.front()=="check");
static_assert(benchmarks.size()==2 && benchmarks[0]=="measure" && benchmarks[1]=="typed");
}
export namespace madi_bench_tests::discovery {
[[=madi::Suite{"discovery","typed walk selects each marker once and skips generated scopes"}]]
void markers() {
    madi::EXPECT!(discovery_probe::suites.size()==1 && discovery_probe::benchmarks.size()==2);
}
}
