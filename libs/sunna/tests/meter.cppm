export module sunna_fixture.meter;
import std;
import sunna;

export namespace sunna_tests {
struct traffic {
    std::uint64_t attempts{}, accepted{}, received{}, bytes{}, delivered{};
    std::uint64_t headers{}, seals{}, data{}, control{}, acks{}, probes{}, handshake{};
    unsigned largest{};
    std::span<unsigned> per_tick{};
    void sent(std::span<const std::byte> head,std::span<const std::byte> body,unsigned tick) noexcept {
        using namespace sunna::proto;
        auto n=unsigned(head.size()+body.size());
        ++accepted; bytes+=n; largest=std::max(largest,n);
        if(tick<per_tick.size()) per_tick[tick]+=n;
        if(head.size()!=sizeof(datagram_header)) {handshake+=n;return;}
        datagram_header h{};
        std::memcpy(&h,head.data(),sizeof h);
        auto seal=(h.flags & flag_encrypted)?seal_overhead:0;
        if(body.size()<seal) {handshake+=n;return;}
        headers+=sizeof h;
        seals+=seal;
        if(h.kind==packet_kind::data) data+=body.size()-seal;
        else {
            control+=body.size()-seal;
            acks+=h.kind==packet_kind::ack;
            probes+=h.kind==packet_kind::ping || h.kind==packet_kind::pong;
        }
    }
    bool balanced() const noexcept {
        return attempts>=accepted && bytes==headers+seals+data+control+handshake;
    }
};

template<unsigned Nodes> struct meter {
    traffic route[Nodes][Nodes]{};
    unsigned tick{};
    struct endpoint {
        sunna::bus_endpoint io;
        meter &counts;
        sunna::address local_address() const noexcept {return io.local_address();}
        sunna::result<void> flush() noexcept {return io.flush();}
        sunna::result<void> send(const sunna::address &to,std::span<const std::byte> head,
                                 std::span<const std::byte> body) noexcept {
            if(to.port>=Nodes || to.family!=sunna::address_family::bus)
                return std::unexpected(sunna::error::invalid_argument);
            auto &c=counts.route[io.node()][to.port];
            ++c.attempts;
            auto r=io.send(to,head,body);
            if(r) c.sent(head,body,counts.tick);
            return r;
        }
        template<class F> std::size_t receive(F &&sink,std::size_t max) noexcept {
            return io.receive([&](const sunna::datagram_view &d) noexcept {
                auto &c=counts.route[d.from.port][io.node()];
                ++c.received; c.delivered+=d.bytes.size();
                sink(d);
            },max);
        }
    };
    endpoint bind(sunna::bus_endpoint io) noexcept pre(io.node()<Nodes) {return {io,*this};}
};
static_assert(sunna::datagram_endpoint<meter<2>::endpoint>);
}
