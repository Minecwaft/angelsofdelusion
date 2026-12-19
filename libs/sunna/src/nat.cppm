export module sunna:nat;
import std;
import :api;
import :address;
import :wire;
import :transport;
import :crypto;
import :rio;

export namespace sunna::nat {
using namespace std::chrono_literals;
enum class kind : std::uint8_t { registration=1, registered, join, punch, missing, probe, ack };
using nonce=std::array<std::byte,8>;
using ip=std::array<std::uint8_t,4>;
using port=std::array<std::uint8_t,2>;
inline constexpr ip magic{'R','N','D','V'};
struct [[=sunna::wire{}]] header { ip signature{magic}; kind type{}; };
struct [[=sunna::wire{}]] route {
    port number{};
    ip host{};
    static constexpr route encode(address a) noexcept {
        route r{{std::uint8_t(a.port>>8),std::uint8_t(a.port)}};
        std::copy_n(a.ip.begin(),4,r.host.begin());
        return r;
    }
    constexpr address decode() const noexcept {
        return address::ipv4(host[0],host[1],host[2],host[3],(number[0]<<8)|number[1]);
    }
};
struct [[=sunna::wire{}]] registration {
    header h{magic,kind::registration}; std::uint8_t pad{}; route lan{}; block128 hash{};
};
struct [[=sunna::wire{}]] registered {
    header h{magic,kind::registered}; std::uint8_t pad{}; route external{};
};
struct [[=sunna::wire{}]] join {
    header h{magic,kind::join}; std::uint8_t pad{}; route lan{}; ip target{}; block128 hash{};
};
struct [[=sunna::wire{}]] punch {
    header h{magic,kind::punch}; std::uint8_t owner{}; route external{};
    port local_port{},pad{}; ip local_ip{}; nonce token{};
};
struct [[=sunna::wire{}]] probe {
    header h{magic,kind::probe}; std::array<std::uint8_t,3> pad{}; nonce token{};
};
static_assert(sizeof(header)==5 && sizeof(registration)==28 && sizeof(registered)==12 &&
              sizeof(join)==32 && sizeof(punch)==28 && sizeof(probe)==16);
static_assert(sizeof(route)==6 && sizeof(port)==2 && sizeof(ip)==4);
static_assert(sizeof(proto::datagram_header)>sizeof(join));
static_assert(std::meta::offset_of(^^registration::hash).bytes==12 &&
              std::meta::offset_of(^^join::hash).bytes==16 &&
              std::meta::offset_of(^^punch::token).bytes==20 &&
              std::meta::offset_of(^^probe::token).bytes==8);

inline bool unicast(address a) noexcept {
    return a.family==address_family::ipv4 && a.ip[0] && a.ip[0]<224 && a.ip[0]!=127 &&
           !(a.ip[0]==169 && a.ip[1]==254);
}
inline result<address> parse_ipv4(std::string_view text) noexcept {
    auto a=address::any_v4(0);
    for(int i=0;i<4;++i) {
        auto part=text.substr(0,text.find('.'));
        if(part.empty() || (part.size()>1 && part.front()=='0')) return std::unexpected(error::invalid_argument);
        auto [end,ec]=std::from_chars(part.data(),part.data()+part.size(),a.ip[i]);
        if(ec!=std::errc{} || end!=part.data()+part.size() || (i==3)!=(part.size()==text.size()))
            return std::unexpected(error::invalid_argument);
        if(i!=3) text.remove_prefix(part.size()+1);
    }
    if(!unicast(a)) return std::unexpected(error::invalid_argument);
    return a;
}

enum class phase { idle,registering,waiting,joining,punching,connected,failed };
enum class failure { none,invalid_host,timeout,missing,unreachable,socket };
class puncher {
    address server_{},lan_{},target_{},external_{},peer_{};
    // Public, LAN, then the source actually observed through a peer's NAT.
    std::array<address,3> candidates_{};
    block128 hash_{};
    nonce token_{};
    std::optional<nonce> previous_{};
    bool owner_{},saw_{};
    usec due_{},deadline_{},refresh_{};
    phase state_{};
    failure why_{};
    unsigned attempts_{};
    void fail(failure f) noexcept {state_=phase::failed;why_=f;}
    void send(auto &io,address to,const auto &packet) noexcept {
        auto r=io.send(to,std::as_bytes(std::span{&packet,1}),{});
        if(!r && r.error()!=error::backpressure) fail(failure::socket);
    }
    void request(auto &io) noexcept {
        send(io,server_,join{.lan=route::encode(lan_),.target=route::encode(target_).host,.hash=hash_});
    }
public:
    phase state() const noexcept {return state_;}
    failure reason() const noexcept {return why_;}
    address peer_endpoint() const noexcept {return peer_;}
    address public_endpoint() const noexcept {return external_;}
    unsigned attempts() const noexcept {return attempts_;}
    void reset() noexcept {*this={};}
    void start_host(auto &io,address server,address lan,block128 hash,usec now) noexcept {
        reset();server_=server;lan_=lan;hash_=hash;owner_=true;
        state_=phase::registering;deadline_=now+5s;due_=now;tick(io,now);
    }
    void start_join(auto &io,address server,address lan,block128 hash,address host,usec now) noexcept {
        reset();
        if(!unicast(host)) return fail(failure::invalid_host);
        server_=server;lan_=lan;hash_=hash;target_=host;
        state_=phase::joining;deadline_=now+3s;due_=now;tick(io,now);
    }
    void tick(auto &io,usec now) noexcept {
        if(state_==phase::punching && now>=deadline_) return fail(failure::unreachable);
        if((state_==phase::registering || state_==phase::joining) && now>=deadline_) return fail(failure::timeout);
        if(now<due_) return;
        if(state_==phase::registering || state_==phase::waiting) {
            due_=now+(state_==phase::waiting?15s:500ms);
            ++attempts_;
            send(io,server_,registration{.lan=route::encode(lan_),.hash=hash_});
        } else if(state_==phase::joining) {
            due_=now+300ms;
            ++attempts_;
            request(io);
        } else if(state_==phase::punching) {
            due_=now+50ms;
            ++attempts_;
            // The service's assignment may have reached only the guest. Give
            // the host another chance without extending the attempt deadline.
            if(!owner_ && !saw_ && now>=refresh_) {
                refresh_=now+750ms;
                request(io);
            }
            for(auto a:candidates_) if(a.port) send(io,a,probe{.token=token_});
        }
    }
    // A Sunna tag may equal RNDV. No Sunna packet fits in a control record.
    bool on_packet(auto &io,datagram_view d,usec now) noexcept {
        if(d.bytes.size()>=sizeof(proto::datagram_header)) return false;
        if(d.bytes.size()<sizeof(header)) return false;
        header h{};
        std::memcpy(&h,d.bytes.data(),sizeof h);
        if(h.signature!=magic) return false;
        auto read=[&](auto &p) noexcept {
            if(d.bytes.size()!=sizeof p) return false;
            std::memcpy(&p,d.bytes.data(),sizeof p);return true;
        };
        if(h.type==kind::probe || h.type==kind::ack) {
            probe p{};
            if((state_!=phase::punching && state_!=phase::connected) || now>=deadline_ ||
               !read(p) || (p.token!=token_ && p.token!=previous_) || !unicast(d.from) || !d.from.port) return true;
            auto respond=[&] { send(io,d.from,probe{.h={magic,kind::ack},.token=p.token}); };
            if(state_==phase::connected) {
                if(d.from==peer_ && h.type==kind::probe) respond();
            } else if(h.type==kind::probe) {
                // An address-dependent mapping can use a different port for
                // the game than for the service. Keep probing it if an ACK drops.
                if(d.from!=candidates_[0] && d.from!=candidates_[1]) candidates_[2]=d.from;
                saw_=true;
                respond();
            } else {
                peer_=d.from;state_=phase::connected;deadline_=now+1s;
                if(!saw_) respond();
            }
            return true;
        }
        if(d.from!=server_ || (state_!=phase::waiting && now>=deadline_)) return true;
        registered r{};
        punch p{};
        if(h.type==kind::registered && (state_==phase::registering || state_==phase::waiting) &&
           read(r) && unicast(r.external.decode()) && r.external.decode().port) {
            if(state_==phase::registering) due_=now+15s;
            external_=r.external.decode();state_=phase::waiting;
        } else if(h.type==kind::missing && state_==phase::joining && d.bytes.size()==sizeof(header)) {
            fail(failure::missing);
        } else if(h.type==kind::punch && read(p) &&
                  p.owner==unsigned(owner_) && unicast(p.external.decode()) && p.external.decode().port) {
            if(state_==phase::punching) {
                // Every repeated join mints a fresh nonce. Either reply can
                // be lost or reordered. Never switch peers or reset the clock.
                if(p.external.decode()==candidates_[0] && p.token!=token_ && p.token!=previous_) {
                    previous_=token_;
                    token_=p.token;
                }
                return true;
            }
            if(state_!=phase::waiting && state_!=phase::joining) return true;
            candidates_[0]=p.external.decode();
            auto lan=route{p.local_port,p.local_ip}.decode();
            if(unicast(lan) && lan.port && lan!=candidates_[0]) candidates_[1]=lan;
            token_=p.token;state_=phase::punching;due_=now;deadline_=now+3500ms;refresh_=now+750ms;
            tick(io,now);
        }
        return true;
    }
};
}

export namespace sunna::nat {
struct service {
    std::array<wchar_t, 256> name{};
    std::uint16_t port{};
};
// RIO must keep the same sockets across hole punching and gameplay.
struct dual_stack {
    std::optional<rio_endpoint> v4, v6;
    puncher punch;
    address service_address{}, lan{};
    usec at{};
    // Prefers `preferred` (the direct IPv6 port, so an existing IPv4 mapping is reused) and falls
    // back to a dynamic port when another host holds it.
    inline result<void> open4(const service &config, std::uint16_t preferred = 0) noexcept {
        if (!config.port || config.name.back() || !config.name.front()) return std::unexpected(error::invalid_argument);
        auto socket = rio_endpoint::open({.bind = address::any_v4(preferred)});
        if (preferred && !socket && socket.error() == error::address_unavailable) socket = rio_endpoint::open();
        auto io = std::move(socket)??;
        service_address = resolve_ipv4(config.name.data(), config.port)??;
        lan = lan_ipv4(service_address, io.local_address().port);
        v4.emplace(std::move(io));
        return {};
    }
    inline result<void> open6(address bind) noexcept {
        v6.emplace(rio_endpoint::open({.bind = bind})??);
        return {};
    }
    inline address local_address() const noexcept {
        if (case {auto &io} = v4) return io.local_address();
        if (case {auto &io} = v6) return io.local_address();
        return {};
    }
    inline result<void> send(const address &to, std::span<const std::byte> a, std::span<const std::byte> b) noexcept {
        auto &io = to.family == address_family::ipv4 ? v4 : v6;
        if (!io) return std::unexpected(error::address_unavailable);
        return io->send(to, a, b);
    }
    inline result<void> flush() noexcept {
        if (case {auto &io} = v4) io.flush()??;
        if (case {auto &io} = v6) io.flush()??;
        return {};
    }
    inline void tick(usec now) noexcept {
        at = now;
        if (v4) punch.tick(*v4, now);
    }
    template <datagram_sink F> inline std::size_t receive(F &&sink, std::size_t budget) noexcept {
        std::size_t n{};
        if (v4) n = v4->receive([&](datagram_view d) noexcept {
            if (!punch.on_packet(*v4, d, at)) sink(d);
        }, v6 ? (budget + 1) / 2 : budget);
        if (v6 && n < budget) n += v6->receive(sink, budget - n);
        return n;
    }
};
static_assert(datagram_endpoint<dual_stack>);
}
