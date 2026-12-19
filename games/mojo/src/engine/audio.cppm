export module mojo.audio;
import std;
import hoshino;
import norma;
import mojo.assets;
import mojo.audio_assets;
import rio;

export namespace mojo::audio {
// Cue timing, streamed music and spatial tracking are rio:playback's. audio_event is a confirmed
// cue; the timeline runs at the 60 Hz tick (800 frames).
using audio_event = rio::timed_event;
using rio::timeline;
struct effects {
    static constexpr unsigned first=3501,count=68;
    static constexpr bool contains(unsigned id) noexcept {return id-first<count;}
    struct resident {
        std::vector<sound::sample> decoded;
        std::span<const sound::sample> mapped;
        std::span<const sound::sample> pcm() const noexcept {
            return mapped.empty()?std::span<const sound::sample>(decoded):mapped;
        }
        unsigned channels{}, step{};
        rio::clip_handle clip{};
    };
    std::array<resident,count> sounds;
    rio::bank_handle bank{};
    timeline events;
    norma::result<void> decode(const assets::DiscAssetSource &src) {
        if (bank.generation)
            return norma::fail(norma::error_code::invalid_argument, norma::operation::decode);
        for (unsigned i = 0; i < sounds.size(); ++i) {
            auto desc = sound::open(src, first + i)??;
            if (desc.streamed() || desc.frames() > 1048576)
                return norma::fail(norma::error_code::invalid_header, norma::operation::decode, i);
            auto &r = sounds[i];
            r.channels = desc.channels;
            r.step = desc.pitch * 16;
            r.decoded.resize(desc.frames() * desc.channels);
            r.mapped={};
            sound::reader decoder(desc);
            if ((decoder.pull(r.decoded)??) != desc.frames())
                return norma::fail(norma::error_code::unexpected_eof, norma::operation::decode);
        }
        return {};
    }
    rio::result<void> bind(rio::controller &ctl, rio::u64 start) {
        if (bank.generation)
            return rio::fail(rio::error::busy);
        if (ctl.free_slots() < sounds.size())
            return rio::fail(rio::error::full);
        for (auto &r : sounds)
            if (!rio::clip{r.pcm(), {}, nullptr, r.channels, 0, 0, r.step}.valid())
                return rio::fail(rio::error::format);
        bank = ctl.begin_bank()??;
        for (auto &r : sounds)
            r.clip = ctl.attach(bank, {r.pcm(), {}, nullptr, r.channels, 0, 0, r.step})??;
        events.reset(bank.generation, start);
        return {};
    }
    [[=hoshino::hot]] rio::result<rio::u64> confirm(rio::controller &ctl, audio_event event, unsigned confirmed_through, rio::spatial_target spatial = {}) noexcept {
        if (!contains(event.resource))
            return rio::fail(rio::error::missing);
        return events.confirm(ctl, event, sounds[event.resource - first].clip, confirmed_through, spatial);
    }
};
// A parsed stream descriptor can reference a mapped pack or offline media.
// The caller keeps the source alive through the last feeder callback.
struct music_job {
    sound::descriptor desc;
    music_job(sound::descriptor d) : desc(std::move(d)) {}
    bool valid() const noexcept { return desc.streamed() && desc.channels==2; }
    struct decoder {
        sound::reader reader;
        unsigned step;
        auto pull(std::span<sound::sample> pcm) { return reader.pull(pcm); }
        void rewind() { reader.rewind(); }
        unsigned pitch_step() const noexcept { return step; }
    };
    std::optional<decoder> open() const {
        if(!valid()) return std::nullopt;
        return std::optional<decoder>{std::in_place,sound::reader(desc),desc.pitch*16};
    }
};
using feeder = rio::feeder<music_job>;
using tracks = rio::tracks<music_job>;
}
