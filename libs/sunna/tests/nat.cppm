export module sunna_tests.rendezvous;
import std;
import sunna;
import madi.bench;
import madi;

namespace sunna_tests::rendezvous {
using namespace sunna::nat;
using sunna::address;
using sunna::usec;
using namespace std::chrono_literals;
constexpr auto server=address::ipv4(192,0,2,1,50001);
constexpr auto pub=address::ipv4(203,0,113,9,0x1234);
constexpr auto local=address::ipv4(192,168,1,2,0x5678);
constexpr auto other=address::ipv4(192,168,1,3,0x1234);
constexpr nonce token{std::byte{0x81},std::byte{2},std::byte{3},std::byte{4},std::byte{5},
                      std::byte{6},std::byte{7},std::byte{0xfe}};
constexpr auto assignment(bool owner,address lan) {
    return punch{.owner=std::uint8_t(owner),.external=route::encode(pub),
                 .local_port=route::encode(lan).number,.local_ip=route::encode(lan).host,.token=token};
}
struct socket {
    struct packet {
        address to{};
        std::array<std::byte,32> bytes{};
        unsigned size{};
        sunna::datagram_view view(address from) const noexcept {
            return {from,std::span{bytes}.first(size)};
        }
    };
    std::array<packet,256> packets{};
    unsigned count{};
    sunna::result<void> send(address to,std::span<const std::byte> data,std::span<const std::byte>) noexcept {
        if(count==packets.size()) return std::unexpected(sunna::error::backpressure);
        auto &p=packets[count++];p.to=to;p.size=unsigned(data.size());
        std::ranges::copy(data,p.bytes.begin());
        return {};
    }
    void deliver(puncher &p,address from,const auto &value,usec at) noexcept {
        p.on_packet(*this,{from,std::as_bytes(std::span{&value,1})},at);
    }
};
}
export namespace sunna_tests::rendezvous {
[[=madi::Suite{"rendezvous","wire vectors and IPv4 syntax"}]]
void vectors() {
    auto check=[](const auto &value,std::string_view hex) {
        auto data=std::as_bytes(std::span{&value,1});
        madi::REQUIRE!(hex.size()==data.size()*2);
        constexpr std::string_view digits="0123456789abcdef";
        unsigned i=0;
        for(auto b:data) {
            madi::REQUIRE!(digits[unsigned(b)>>4]==hex[i] && digits[unsigned(b)&15]==hex[i+1]);
            i+=2;
        }
    };
    sunna::block128 hash{};hash[0]=std::byte{0xab};hash[15]=std::byte{0xcd};
    check(registration{.lan=route::encode(local),.hash=hash},"524e445601005678c0a80102ab0000000000000000000000000000cd");
    check(registered{.external=route::encode(pub)},"524e445602001234cb007109");
    check(join{.lan=route::encode(local),.target=route::encode(pub).host,.hash=hash},
          "524e445603005678c0a80102cb007109ab0000000000000000000000000000cd");
    check(assignment(true,local),"524e445604011234cb00710956780000c0a8010281020304050607fe");
    check(header{magic,kind::missing},"524e445605");
    check(probe{.token=token},"524e44560600000081020304050607fe");
    check(probe{.h={magic,kind::ack},.token=token},"524e44560700000081020304050607fe");
    auto parsed=parse_ipv4("203.0.113.9");
    madi::REQUIRE!(parsed.has_value());
    madi::EXPECT!(parsed->ip==pub.ip);
    for(auto bad:{"", "1.2.3","1.2.3.256","1.2.03.4","0.0.0.0","1.2.3.4.","1.2.3.4:9","::1"})
        madi::EXPECT!(!parse_ipv4(bad));
}
[[=madi::Suite{"rendezvous","registration join retry and expiry"}]]
void timers() {
    socket s{};
    puncher p{};
    p.start_host(s,server,local,{},{});
    p.tick(s,499ms);madi::EXPECT!(s.count==1);
    p.tick(s,500ms);madi::EXPECT!(s.count==2);
    auto reply=registered{.external=route::encode(pub)};
    s.deliver(p,other,reply,501ms);
    madi::EXPECT!(p.state()==phase::registering);
    s.deliver(p,server,reply,510ms);
    madi::EXPECT!(p.state()==phase::waiting && p.public_endpoint()==pub);
    p.tick(s,15509ms);madi::EXPECT!(s.count==2);
    p.tick(s,15510ms);madi::EXPECT!(s.count==3);
    p.start_host(s,server,local,{},{});
    p.tick(s,5s);madi::EXPECT!(p.reason()==failure::timeout);
    p.start_join(s,server,local,{}, {},{});
    madi::EXPECT!(p.reason()==failure::invalid_host);
    p.start_join(s,server,local,{},pub,{});
    for(int i=1;i<=10;++i) p.tick(s,300ms*i);
    madi::EXPECT!(p.reason()==failure::timeout && p.attempts()==10);
    p.start_join(s,server,local,{},pub,{});
    s.deliver(p,other,header{magic,kind::missing},1ms);
    madi::EXPECT!(p.state()==phase::joining);
    s.deliver(p,server,header{magic,kind::missing},2ms);
    madi::EXPECT!(p.reason()==failure::missing);
    p.reset();madi::EXPECT!(p.state()==phase::idle && !p.peer_endpoint().port && !p.public_endpoint().port);
}
[[=madi::Suite{"rendezvous","duplicate assignment spoof rejection and collision with Sunna tag"}]]
void filtering() {
    socket s{};
    puncher p{};
    p.start_join(s,server,local,{},pub,{});
    auto assignment0=assignment(false,other);
    auto data=std::as_bytes(std::span{&assignment0,1});
    for(unsigned n=0;n<data.size();++n) p.on_packet(s,{server,data.first(n)},1ms);
    s.deliver(p,other,assignment0,1ms);
    s.deliver(p,server,assignment(true,other),1ms);
    madi::EXPECT!(p.state()==phase::joining);
    s.deliver(p,server,assignment0,2ms);
    s.deliver(p,server,assignment0,3ms);
    s.deliver(p,other,probe{.h={magic,kind::ack}},4ms);
    p.tick(s,51ms);
    madi::EXPECT!(p.state()==phase::punching && s.count==3);
    p.tick(s,52ms);madi::EXPECT!(s.count==5);
    s.deliver(p,server,assignment0,3499ms);
    p.tick(s,3502ms);madi::EXPECT!(p.reason()==failure::unreachable);
    sunna::proto::datagram_header gameplay{.conn_tag=0x56444e52};
    auto packet=std::as_bytes(std::span{&gameplay,1});
    madi::EXPECT!(!p.on_packet(s,{other,packet},4s));
}
[[=madi::Suite{"rendezvous","a retried join can deliver different assignments to the two peers"}]]
void retry_assignment() {
    socket s{};
    puncher p{};
    p.start_host(s,server,local,{},{});
    s.deliver(p,server,registered{.external=route::encode(pub)},1ms);
    auto first=assignment(true,other);
    auto next=first;
    next.token[0]^=std::byte{1};
    s.deliver(p,server,first,2ms);
    // Only the host got the first assignment. A duplicate arrives out of order.
    s.deliver(p,server,next,302ms);
    s.deliver(p,server,first,303ms);
    s.deliver(p,server,registered{.external=route::encode(pub)},304ms);
    p.tick(s,305ms);
    madi::REQUIRE!(p.state()==phase::punching);
    probe packet{};
    std::memcpy(&packet,s.packets[s.count-1].bytes.data(),sizeof packet);
    madi::EXPECT!(packet.token==next.token);
    auto wrong=next;
    wrong.external=route::encode(other);
    wrong.token[1]^=std::byte{1};
    s.deliver(p,server,wrong,306ms);
    s.deliver(p,other,probe{.h={magic,kind::ack},.token=wrong.token},307ms);
    madi::EXPECT!(p.state()==phase::punching);
    s.deliver(p,other,probe{.h={magic,kind::ack},.token=next.token},308ms);
    madi::EXPECT!(p.state()==phase::connected && p.peer_endpoint()==other);
}
[[=madi::Suite{"rendezvous","lost host assignment and rebound source survive a lost ACK"}]]
void observed_route() {
    socket s{};
    puncher p{};
    p.start_join(s,server,local,{},pub,{});
    auto initial=assignment(false,other);
    s.deliver(p,server,initial,1ms);
    p.tick(s,751ms);
    madi::REQUIRE!(s.count==6 && s.packets[3].to==server && s.packets[3].size==sizeof(join));
    auto refresh=initial;
    refresh.token[0]^=std::byte{1};
    s.deliver(p,server,refresh,754ms);
    auto rebound=pub;++rebound.port;
    s.deliver(p,rebound,probe{.token=initial.token},756ms);
    probe reply{};
    std::memcpy(&reply,s.packets[s.count-1].bytes.data(),sizeof reply);
    madi::EXPECT!(reply.h.type==kind::ack && reply.token==initial.token);
    p.tick(s,801ms);
    madi::EXPECT!(s.packets[s.count-1].to==rebound);
    s.deliver(p,rebound,probe{.h={magic,kind::ack},.token=refresh.token},805ms);
    madi::EXPECT!(p.state()==phase::connected && p.peer_endpoint()==rebound);
}
[[=madi::Suite{"rendezvous","LAN wins with public blackhole half probes lost and first ACK lost"}]]
void loss() {
    socket a{},b{};
    puncher host{},guest{};
    auto counted=madi::bench::count([&] {
        host.start_host(a,server,local,{},{});
        a.deliver(host,server,registered{.external=route::encode(pub)},1ms);
        guest.start_join(b,server,other,{},pub,2ms);
        a.deliver(host,server,assignment(true,other),3ms);
        b.deliver(guest,server,assignment(false,local),3ms);
        host.tick(a,53ms);guest.tick(b,53ms);
        host.on_packet(a,b.packets[4].view(other),54ms);
        guest.on_packet(b,a.packets[4].view(local),54ms);
        // Drop a's first ACK. Only the host knows the path works.
        host.on_packet(a,b.packets[5].view(other),55ms);
        guest.tick(b,103ms);guest.tick(b,153ms);
        host.on_packet(a,b.packets[9].view(other),154ms);
        guest.on_packet(b,a.packets[6].view(local),155ms);
    });
    madi::REQUIRE!(counted && counted->allocations_tracked && !counted->allocations);
    madi::REQUIRE!(host.state()==phase::connected && guest.state()==phase::connected);
    madi::EXPECT!(a.packets[3].to==pub && a.packets[4].to==other && b.packets[4].to==local);
    madi::EXPECT!(host.peer_endpoint()==other && guest.peer_endpoint()==local);
    a.deliver(host,pub,probe{.token=token},160ms);
    a.deliver(host,other,probe{.token=token},1055ms);
    madi::EXPECT!(a.count==7 && host.peer_endpoint()==other);
    // An ACK received before any probe confirms the observed, rebound address.
    guest.start_join(b,server,other,{},pub,2s);
    b.deliver(guest,server,assignment(false,local),2001ms);
    auto rebound=pub;++rebound.port;
    b.deliver(guest,rebound,probe{.h={magic,kind::ack},.token=token},2002ms);
    madi::EXPECT!(guest.peer_endpoint()==rebound && b.packets[b.count-1].to==rebound);
}
}
