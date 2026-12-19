export module rio:hrtf;
import std;

namespace rio::detail {
// SADIE II D1, Apache 2.0. Only the pinned MinPHR03 mono grid is supported.
// 13 elevation rings, single poles and 180 clockwise measurements per interior ring.
constexpr unsigned char sadie[]{
#embed "sadie.mhr"
};
static_assert(sizeof(sadie)==31+1982*193 && sadie[7]=='3' && sadie[8]==128 && sadie[9]==187 &&
              sadie[12]==0 && sadie[13]==64 && sadie[14]==1 && sadie[17]==13);
// Keep each minimum-phase impulse independent from its fractional delay so
// interpolation never averages misaligned arrivals.
struct measurement { float ir[64], delay; };
struct profile {
    measurement grid[1982];
};
// ear::build writes taps [floor(delay), floor(delay)+64]; every delay must keep that inside the
// 112-tap filter.
inline constexpr unsigned taps=112, max_delay=taps-65;
// The grid is decoded during constant evaluation and emitted as read-only data: no startup work.
struct profile_draft {
    std::vector<measurement> grid;
    consteval profile constexpr_runtime() && {
        profile p{};
        std::ranges::copy(grid, p.grid);
        return p;
    }
};
consteval profile_draft decode_sadie() {
    profile_draft d;
    d.grid.resize(1982);
    auto data=sadie+31;
    for(unsigned i=0;i<1982;++i) {
        for(float &tap:d.grid[i].ir) {
            int value=data[0]+256*data[1]+65536*int(std::int8_t(data[2]));
            tap=value/8388608.f;
            data+=3;
        }
        const unsigned quarter=sadie[31+1982*192+i];
        if(quarter>max_delay*4)
            throw "sadie.mhr: a delay exceeds the 112-tap filter";
        d.grid[i].delay=quarter*.25f;
    }
    return d;
}
constexpr auto headphones=decode_sadie();
static_assert(std::same_as<decltype(headphones), const profile>);
}
