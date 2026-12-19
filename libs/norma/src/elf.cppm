export module norma:elf;
import std;
import hoshino;
import :limits;
import :binary;
import :error;
import :source;

export namespace norma {
class elf32 {
  public:
    struct [[=on_disc{36}]] header {
        std::uint16_t type, machine;
        unsigned version, entry, phoff, shoff, flags;
        std::uint16_t ehsize, phsize, phnum, shsize, shnum, names;
    };
    struct [[=on_disc{32}]] segment {
        unsigned type, file, address, physical, stored, memory, flags, alignment;
    };
    struct [[=on_disc{40}]] section {
        unsigned name, type, flags, address, file, length, link, info, alignment, stride;
    };
    struct [[=on_disc{16}]] symbol {
        unsigned name, value, length;
        std::uint8_t info, other;
        std::uint16_t section;
    };

  private:
    source src_;
    header h_{};
    std::vector<segment> programs_;
    std::vector<section> sections_;
    std::vector<std::byte> strings_;
    static result<std::string_view> string(bytes b, unsigned at) {
        if (at >= b.size())
            return fail(error_code::invalid_record, operation::elf, at);
        cursor c(b.subspan(at));
        return c.terminated(b.size() - at);
    }

  public:
    [[=hoshino::pure]] static constexpr bool supported(header h) noexcept {
        return h.machine == 8 && h.version == 1 && h.phnum != 65535 && h.names != 65535 && (h.shnum || !h.shoff);
    }
    static result<elf32> open(source s, limits lim = {}) {
        using enum error_code;
        auto raw = s.load<52>()??;
        if (text_view(raw).substr(0, 4) != "\177ELF")
            return fail(invalid_signature, operation::elf, s.origin());
        if (raw[4] != std::byte{1} || raw[5] != std::byte{1} || raw[6] != std::byte{1})
            return fail(unsupported_format, operation::elf, s.origin() + 4);
        elf32 e;
        e.src_ = s;
        cursor c(bytes(raw).subspan(16));
        auto h = c.record<header>()??;
        e.h_ = h;
        if (!supported(h))
            return fail(unsupported_feature, operation::elf, s.origin() + 16);
        if (h.phnum > lim.headers || h.shnum > lim.headers)
            return fail(capacity_exceeded, operation::elf);
        auto table = [&](unsigned start, unsigned count, unsigned stride, unsigned width) {
            return !count ||
                   (start >= 52 && stride == width && byte_range{start, size(count) * stride}.fits(s.length()));
        };
        if (h.ehsize != 52 || !table(h.phoff, h.phnum, h.phsize, 32) || !table(h.shoff, h.shnum, h.shsize, 40) ||
            (h.names && h.names >= h.shnum))
            return fail(invalid_header, operation::elf, s.origin());
        auto used = size(h.phnum) * 32 + size(h.shnum) * 40;
        if (used > lim.metadata)
            return fail(capacity_exceeded, operation::elf);
        e.programs_.reserve(h.phnum);
        e.sections_.reserve(h.shnum);
        for (unsigned i = 0; i < h.phnum; ++i) {
            auto at = size(h.phoff) + i * 32;
            auto bytes = s.load<32>(at)??;
            auto p = cursor(bytes).record<segment>()??;
            if (!byte_range{p.file, p.stored}.fits(s.length()) ||
                (p.type == 1 && (p.stored > p.memory || size(p.address) + p.memory > 1ull << 32)))
                return fail(invalid_extent, operation::elf, s.origin() + at, 0, 0, i);
            e.programs_.push_back(p);
        }
        for (unsigned i = 0; i < h.shnum; ++i) {
            auto at = size(h.shoff) + i * 40;
            auto bytes = s.load<40>(at)??;
            auto r = cursor(bytes).record<section>()??;
            if ((r.type != 8 && !byte_range{r.file, r.length}.fits(s.length())) ||
                ((r.type == 2 || r.type == 11) && (r.stride != 16 || r.length % 16 || r.link >= h.shnum)))
                return fail(invalid_extent, operation::elf, s.origin() + at, 0, 0, i);
            e.sections_.push_back(r);
        }
        if (h.names) {
            auto t = e.sections_[h.names];
            if (t.type != 3)
                return fail(invalid_record, operation::elf, t.file);
            auto names = s.subrange({t.file, t.length})??;
            e.strings_ = names.materialize(std::min<size>(lim.names, lim.metadata - used))??;
        }
        for (auto r : e.sections_) {
            if (h.names || r.name)
                string(e.strings_, r.name)??;
            if ((r.type == 2 || r.type == 11) && e.sections_[r.link].type != 3)
                return fail(invalid_record, operation::elf, r.file);
        }
        return e;
    }
    header info() const { return h_; }
    unsigned entry_point() const { return h_.entry; }
    std::span<const segment> program_headers() const { return programs_; }
    std::span<const section> section_headers() const { return sections_; }
    result<std::string_view> section_name(unsigned i) const {
        if (i >= sections_.size())
            return fail(error_code::out_of_bounds, operation::elf, i);
        return string(strings_, sections_[i].name);
    }
    result<unsigned> find_section(std::string_view name) const {
        if (h_.names)
            for (unsigned i = 0; i < sections_.size(); ++i)
                if ((section_name(i)??) == name)
                    return i;
        return fail(error_code::not_found, operation::elf);
    }
    result<symbol> read_symbol(unsigned index, unsigned slot) const {
        if (index >= sections_.size())
            return fail(error_code::out_of_bounds, operation::elf, index);
        auto r = sections_[index];
        if ((r.type != 2 && r.type != 11) || slot >= r.length / 16)
            return fail(error_code::invalid_record, operation::elf, slot);
        auto raw = src_.load<16>(size(r.file) + size(slot) * 16)??;
        auto sym = cursor(raw).record<symbol>()??;
        if (sym.name >= sections_[r.link].length)
            return fail(error_code::invalid_record, operation::elf, sym.name);
        return sym;
    }
    result<std::string> symbol_name(unsigned i, unsigned slot, limits lim = {}) const {
        auto sym = read_symbol(i, slot)??;
        auto t = sections_[sections_[i].link];
        auto table =
            src_.subrange({size(t.file) + sym.name, std::min(t.length - sym.name, lim.line_bytes)})??;
        auto data = table.materialize(lim.names)??;
        auto name = string(data, 0)??;
        return std::string(name);
    }
    result<size> translate(size pos, bool to_file) const {
        std::optional<size> found;
        for (auto &p : programs_)
            if (p.type == 1) {
                size from = to_file ? p.address : p.file, to = to_file ? p.file : p.address;
                if (pos >= from && pos - from < p.stored) {
                    if (found && *found != to + (pos - from))
                        return fail(error_code::ambiguous_name, operation::elf, pos);
                    found = to + (pos - from);
                }
            }
        if (!found)
            return fail(error_code::not_found, operation::elf, pos);
        return *found;
    }
    result<size> file_offset(size virtual_address) const { return translate(virtual_address, true); }
    result<size> virtual_address(size file) const { return translate(file, false); }
};
}
