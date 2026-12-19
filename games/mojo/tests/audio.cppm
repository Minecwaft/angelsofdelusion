export module mojo_tests.audio;
import std;
import madi;
import madi.bench;
import norma;
import mojo.audio;
import mojo.audio_assets;
import mojo.audio_tool;
import rio;
export namespace mojo_tests::audio {
using namespace mojo::sound;
using namespace norma;
std::vector<std::byte> fixture(unsigned flags, unsigned length = 64) {
    unsigned start = flags == 17 ? 2048 : 48, ch = 1 + (flags & 1);
    std::vector<std::byte> b(start + length * ch);
    auto put = [&](unsigned at, unsigned x) { std::memcpy(b.data() + at, &x, 4); };
    put(0, flags);
    put(4, 1877);
    put(16, flags == 17 ? 2 * length : length);
    for (unsigned offset = 0; offset < length; offset += chunk) {
        unsigned n = std::min(length - offset, chunk);
        for (unsigned k = 0; k < ch; ++k)
            for (unsigned j = 0; j < n; j += 16) {
                auto p = start + (flags == 17 ? offset * 2 + k * n : offset + k * length) + j;
                auto left = length - offset - j;
                b[p] = std::byte{0x14};
                b[p + 1] = std::byte(left == 16 ? 7 : flags == 17 ? 2 : left == 32 ? 1 : 0);
                b[p + 2] = std::byte(k ? 0xff : 0x11);
            }
    }
    return b;
}
[[=madi::Suite{"audio", "bounded resident and short final channel pair"}]] void layouts() {
    for (unsigned flags : {0u, 1u, 17u}) {
        auto b = fixture(flags, flags == 17 ? chunk + 64 : 64);
        auto d = descriptor::parse(source(b), 1);
        madi::REQUIRE!(d);
        std::vector<sample> whole(d->frames() * d->channels), parts(whole.size());
        reader r(*d);
        madi::REQUIRE!(r.pull(whole)==d->frames());
        madi::EXPECT!(whole[0]>0&&(flags==0||whole[1]<0));
        auto end_history = r.histories();
        for (unsigned ch = 0; ch < d->channels; ++ch)
            madi::EXPECT!(end_history[ch].last==whole[whole.size()-d->channels+ch]);
        r.rewind();
        for (unsigned pos = 0; pos < parts.size();) {
            auto got = r.pull(std::span(parts).subspan(pos, std::min(34u, unsigned(parts.size() - pos))));
            madi::REQUIRE!(got&&*got);
            pos += *got * d->channels;
        }
        madi::EXPECT!(parts==whole&&r.histories()==end_history);
        madi::REQUIRE!(r.seek(13)&&r.pull(std::span(parts).first(d->channels))==1);
        madi::EXPECT!(parts[0]==whole[13*d->channels]&&!r.seek(d->frames()+1));
        b.back() = std::byte{0};
        b[b.size() - 15] = std::byte{2};
        r.rewind();
        madi::EXPECT!(!r.pull(whole));
        for (unsigned n = 0; n < b.size(); ++n)
            if (descriptor::parse(source(bytes(b).first(n)), 1)) {
                madi::EXPECT!(false);
                break;
            }
    }
}
[[=madi::Suite{"audio", "WAV length chunk independence and header mutations"}]] void wav() {
    auto data = fixture(1);
    auto d = descriptor::parse(source(data), 3501);
    madi::REQUIRE!(d);
    std::vector<std::byte> b;
    auto sink = [&](bytes block) -> result<void> {
        b.insert(b.end(), block.begin(), block.end());
        return {};
    };
    auto info = mojo::audio_tool::convert(*d, sink, false, 3);
    madi::REQUIRE!(info);
    madi::EXPECT!(text_view(bytes(b).first(4))=="RIFF"&&b.size()==44+4*d->output_frames());
    cursor c(b);
    madi::REQUIRE!(c.seek(24));
    madi::EXPECT!(c.read_le<unsigned>()==48000);
    auto other = mojo::audio_tool::convert(*d, sink, false, 17);
    madi::REQUIRE!(other);
    madi::EXPECT!(other->pcm==info->pcm&&other->wav==info->wav);
    for (unsigned offset : {0u, 7u, 16u, 19u}) {
        auto copy = data;
        copy[offset] = std::byte{255};
        madi::EXPECT!(!descriptor::parse(source(copy),1));
    }
}
[[=madi::Suite{"audio", "confirmed events suppress duplicates and preserve tick offsets"}]] void cues() {
    rio::controller ctl;
    rio::mixer mix(ctl);
    auto bank = *ctl.begin_bank();
    std::array<sample, 1> data{16384};
    auto clip = *ctl.attach(bank, {data, {}, nullptr, 1});
    mojo::audio::timeline t;
    t.reset(bank.generation, 3);
    mojo::audio::audio_event e{1, 0, 3501, bank.generation};
    // A predicted event can disappear on rollback. It must neither schedule a
    // voice nor suppress the corrected event with the same tick and sequence.
    auto predicted=e;
    predicted.gain={.25f,.25f};
    madi::EXPECT!(!t.confirm(ctl,predicted,clip,0)&&!t.seen);
    madi::REQUIRE!(t.confirm(ctl,e,clip,1));
    madi::EXPECT!(t.confirm(ctl,e,clip,1)==0);
    std::array<float, 1610> out{};
    madi::REQUIRE!(mix.render_block(out));
    madi::EXPECT!(out[1604]==0&&out[1606]==.5f&&out[1608]==0);
    ++e.generation;
    madi::EXPECT!(!t.confirm(ctl,e,clip,1));
}
[[=madi::Suite{"audio", "worker cancellation priming and bounded EOF"}]] void streams() {
    auto data = fixture(17, 8192);
    auto d = descriptor::parse(source(data), 3570);
    madi::REQUIRE!(d);
    mojo::audio::feeder f;
    madi::EXPECT!(!f.start(*d,{1,2,9000}));
    madi::REQUIRE!(f.start(*d));
    f.wait_ready();
    madi::EXPECT!(f.buffer().buffered()>=4096);
    f.cancel();
    madi::EXPECT!(f.buffer().state()==rio::stream_state::cancelled);
}
[[=madi::Suite{"audio", "confirmed history across repeated stage generations"}]] void generation_history() {
    std::array<sample, 2> data{8192, -8192};
    auto replay = [&]() -> rio::result<rio::u64> {
        rio::controller ctl;
        rio::mixer mix(ctl);
        mojo::audio::timeline timeline;
        rio::planar out;
        rio::u64 digest = 0;
        for (unsigned i = 0; i < 10000; ++i) {
            auto bank = ctl.begin_bank()??;
            auto clip = ctl.attach(bank, {data, {}, nullptr, 1})??;
            timeline.reset(bank.generation, ctl.now());
            mojo::audio::audio_event e{0, i, 3501, bank.generation};
            auto id = timeline.confirm(ctl, e, clip, 0)??;
            if ((timeline.confirm(ctl, e, clip, 0)??) != 0)
                return rio::fail(rio::error::order);
            mix.render(out, 1)??;
            rio::reply r{};
            if (!ctl.poll(r) || !r.accepted || r.sequence != id || out.left[0] != .25f)
                return rio::fail(rio::error::stale);
            digest = digest * 31 + r.voice.generation + id;
            auto epoch = ctl.retire_generation(bank)??;
            mix.render(out, 1)??;
            if (ctl.completed_epoch() != epoch || out.left[0] != 0 || ctl.play({clip}, ctl.now()))
                return rio::fail(rio::error::stale);
        }
        return digest;
    };
    auto first = replay(), second = replay();
    madi::EXPECT!(first&&second&&*first==*second);
}
[[=madi::Suite{"audio", "failed retirement never publishes the replacement stream"}]]
void failed_transition() {
    auto data = fixture(17, 8192);
    auto d = descriptor::parse(source(data), 3570);
    madi::REQUIRE!(d);
    rio::controller ctl;
    rio::mixer mix(ctl);
    mojo::audio::tracks tracks;
    madi::REQUIRE!(tracks.play(ctl,*d,true));
    // Pre-retire bank one to exercise stop() returning stale after priming.
    madi::REQUIRE!(ctl.retire_generation({1}));
    auto before=ctl.free_slots();
    auto failed=tracks.play(ctl,*d,false);
    madi::EXPECT!(!failed && failed.error().code==rio::error::stale && ctl.free_slots()==before);
    mix.quiesce();
    madi::EXPECT!(ctl.free_slots()==256);
}
[[=madi::Suite{"audio", "failed playback retains its lease through retirement backpressure"}]]
void failed_playback() {
    struct blocked : rio::controller {
        bool hold = true;
        unsigned attempts{};
        rio::result<rio::u64> play(rio::play_request, rio::u64) { return rio::fail(rio::error::order); }
        rio::result<rio::u64> retire_generation(rio::bank_handle bank) {
            ++attempts;
            if (hold) return rio::fail(rio::error::full);
            return rio::controller::retire_generation(bank);
        }
    } ctl;
    auto data = fixture(17, 8192);
    auto d = descriptor::parse(source(data), 3570);
    madi::REQUIRE!(d);
    rio::mixer mix(ctl);
    mojo::audio::tracks tracks;
    auto failed = tracks.play(ctl, *d, true);
    madi::EXPECT!(!failed && failed.error().code == rio::error::order);
    madi::EXPECT!(ctl.attempts == 1 && ctl.free_slots() == 255 && tracks.primed(~0u));
    madi::REQUIRE!(tracks.stop(ctl));
    ctl.hold = false;
    tracks.collect(ctl);
    madi::EXPECT!(ctl.attempts == 2 && ctl.free_slots() == 255);
    mix.quiesce();
    tracks.collect(ctl);
    madi::EXPECT!(ctl.free_slots() == 256);
}
[[=madi::Suite{"audio", "failed attachment and full command queue leave no leased stream"}]]
void rejected_stream() {
    struct rejected : rio::controller {
        rio::result<rio::clip_handle> attach(rio::bank_handle, rio::clip) {
            return rio::fail(rio::error::argument);
        }
    } ctl;
    auto data = fixture(17, 8192);
    auto d = descriptor::parse(source(data), 3570);
    madi::REQUIRE!(d);
    mojo::audio::tracks tracks;
    madi::EXPECT!(!tracks.play(ctl, *d, false) && ctl.free_slots() == 256);
    for (unsigned i = 0; i < 1016; ++i)
        madi::REQUIRE!(ctl.volume(0, 1, 0));
    auto full = tracks.play(ctl, *d, false);
    madi::EXPECT!(!full && full.error().code == rio::error::full && ctl.free_slots() == 256);
}
[[=madi::Suite{"audio", "pending music owns no mixer lease and can be discarded before publication"}]]
void pending_music() {
    auto data = fixture(17, 8192);
    auto d = descriptor::parse(source(data), 3570);
    madi::REQUIRE!(d);
    rio::controller ctl;
    rio::mixer mix(ctl);
    mojo::audio::tracks tracks;
    madi::REQUIRE!(tracks.play(ctl, *d, true));
    madi::REQUIRE!(tracks.prepare(ctl, *d, false));
    madi::EXPECT!(ctl.free_slots() == 255 && !tracks.prepare(ctl, *d, false));
    tracks.wait_ready();
    madi::EXPECT!(tracks.ready() && ctl.free_slots() == 255);
    tracks.discard();
    madi::EXPECT!(!tracks.ready() && !tracks.commit(ctl) && ctl.free_slots() == 255);
    madi::REQUIRE!(tracks.stop(ctl));
    mix.quiesce();
    tracks.collect(ctl);
    madi::EXPECT!(ctl.free_slots() == 256);
}
[[=madi::Suite{"audio", "a primed replacement survives mixer backpressure"}]]
void retry_music() {
    auto data = fixture(17, 8192);
    auto d = descriptor::parse(source(data), 3570);
    madi::REQUIRE!(d);
    rio::controller ctl;
    rio::mixer mix(ctl);
    mojo::audio::tracks tracks;
    madi::REQUIRE!(tracks.play(ctl, *d, true));
    madi::REQUIRE!(tracks.prepare(ctl, *d, false));
    tracks.wait_ready();
    while (ctl.can_submit(1))
        madi::REQUIRE!(ctl.volume(0, 1, ctl.earliest()));
    auto blocked = tracks.commit(ctl);
    madi::REQUIRE!(!blocked && blocked.error().code == rio::error::full);
    madi::EXPECT!(tracks.ready() && ctl.free_slots() == 255);
    rio::planar output;
    madi::REQUIRE!(mix.render(output, 64));
    madi::REQUIRE!(tracks.commit(ctl));
    madi::EXPECT!(!tracks.ready());
    madi::REQUIRE!(tracks.stop(ctl));
    mix.quiesce();
    tracks.collect(ctl);
    madi::EXPECT!(ctl.free_slots() == 256);
}
[[=madi::Suite{"audio", "two stream slots retire before reuse"}]] void transitions() {
    auto data = fixture(17, 8192);
    auto d = descriptor::parse(source(data), 3570);
    madi::REQUIRE!(d);
    rio::controller ctl;
    rio::mixer mix(ctl);
    mojo::audio::tracks tracks;
    rio::planar output;
    madi::REQUIRE!(tracks.play(ctl,*d,true)&&tracks.play(ctl,*d,false));
    madi::EXPECT!(!tracks.play(ctl,*d,true));
    madi::REQUIRE!(mix.render(output,64)&&tracks.play(ctl,*d,true));
    madi::REQUIRE!(tracks.stop(ctl));
    mix.quiesce();
    tracks.collect(ctl);
    madi::EXPECT!(ctl.free_slots()==256);
}
}
