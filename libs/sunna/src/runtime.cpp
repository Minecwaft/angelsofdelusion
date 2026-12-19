module sunna;
import std;
import hoshino;
import :win32;

namespace sunna {
// Collapses any system code into one sunna error; callers do not need the code.
template <error E> constexpr auto fixed = [](const std::error_code &) noexcept { return E; };

result<address> resolve_ipv4(const wchar_t *name,std::uint16_t port) noexcept {
    return win32::resolve(name,port) ?? fixed<error::address_unavailable>;
}
address lan_ipv4(address destination,std::uint16_t bound_port) noexcept {
    return win32::route_source(destination,bound_port);
}
result<address> local_ipv6(std::uint16_t port) noexcept {
    return win32::local_ipv6(port) ?? fixed<error::address_unavailable>;
}

result<void> fill_random(std::span<std::byte> out) noexcept {
    win32::random_bytes(out) ?? fixed<error::random_unavailable>;
    return {};
}

namespace {
template <class T> result<T> crypto(win32::result<T> r) noexcept {
    return std::move(r).transform_error(fixed<error::crypto_failed>);
}
}

void ecdh_key::release::operator()(void *handle) const noexcept { win32::key_release{}(handle); }

result<ecdh_key> ecdh_key::generate() noexcept {
    auto k = crypto(win32::generate_p256())??;
    ecdh_key out;
    out.key_.reset(k.release());
    crypto(win32::export_public(out.key_.get(), out.public_))??;
    return out;
}

result<ecdh_key> ecdh_key::load(const private_key &saved) noexcept {
    auto k = crypto(win32::import_private(saved))??;
    ecdh_key out;
    out.key_.reset(k.release());
    crypto(win32::export_public(out.key_.get(), out.public_))??;
    return out;
}

result<private_key> ecdh_key::save() const noexcept {
    if (!key_)
        return std::unexpected(error::invalid_argument);
    private_key out{};
    crypto(win32::export_private(key_.get(), out))??;
    return out;
}

result<shared_secret> ecdh_key::agree(const public_key &remote) const noexcept {
    if (!key_)
        return std::unexpected(error::invalid_argument);
    auto theirs = crypto(win32::import_public(remote))??;
    return crypto(win32::agree_p256(key_.get(), theirs.get()));
}

result<void> reference::aes128_gcm_seal(const block128 &key, const aes128_gcm::nonce &iv, std::span<const std::byte> aad,
                                        std::span<const std::byte> plain, std::span<std::byte> out,
                                        aes128_gcm::tag &t) noexcept {
    if (out.size() != plain.size())
        return std::unexpected(error::invalid_argument);
    return crypto(win32::aes_gcm_seal(key, iv, aad, plain, out, t));
}
}

namespace sunna::detail {
struct rio_state {
    win32::rio_socket socket;
};
void rio_release::operator()(rio_state *s) const noexcept { delete s; }

std::span<const datagram_view> rio_take(rio_state &s, std::size_t max) noexcept { return s.socket.take(max); }
// A failed repost is counted in rio_stats::repost_errors; that slot is lost to the ring.
void rio_give_back(rio_state &s) noexcept { (void)s.socket.repost(); }
}

namespace sunna {
result<rio_endpoint> rio_endpoint::open(const rio_config &config) noexcept {
    validate(config)??;
    rio_endpoint e;
    e.state_.reset(new (std::nothrow) detail::rio_state{});
    if (!e.state_)
        return std::unexpected(error::allocation_failed);
    e.state_->socket.open(config) ?? [](const std::error_code &code) noexcept {
        if (code == std::errc::not_enough_memory) return error::allocation_failed;
        return win32::is_address_error(code) ? error::address_unavailable : error::socket_failed;
    };
    e.local_ = e.state_->socket.local();
    return e;
}

result<void> rio_endpoint::send(const address &to, std::span<const std::byte> head, std::span<const std::byte> body) noexcept {
    if (head.size() + body.size() > proto::path_mtu)
        return std::unexpected(error::datagram_too_large);
    if (!(state_->socket.post(to, head, body) ?? fixed<error::system_failed>))
        return std::unexpected(error::backpressure);
    return {};
}

result<void> rio_endpoint::flush() noexcept {
    state_->socket.commit() ?? fixed<error::system_failed>;
    return {};
}

rio_stats rio_endpoint::stats() const noexcept { return state_->socket.stats(); }
}
