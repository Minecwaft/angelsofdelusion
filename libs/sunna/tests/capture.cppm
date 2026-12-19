export module sunna_fixture.capture;
import std;

export namespace sunna_tests {
template <class Record> class capture {
    std::unique_ptr<Record[]> records_;
    std::unique_ptr<std::byte[]> bytes_;
    std::size_t used_{}, remaining_, count_{}, capacity_;
    bool overflow_{};

  public:
    explicit capture(std::size_t rows = 4096, std::size_t bytes = 1 << 20)
        : records_(std::make_unique_for_overwrite<Record[]>(rows)),
          bytes_(std::make_unique_for_overwrite<std::byte[]>(bytes)), remaining_(bytes), capacity_(rows) {}
    void push_back(Record entry) noexcept {
        auto size = entry.bytes.size();
        if (count_ == capacity_ || size > remaining_) {
            overflow_ = true;
            return;
        }
        if (size)
            std::memcpy(bytes_.get() + used_, entry.bytes.data(), size);
        entry.bytes = {bytes_.get() + used_, size};
        records_[count_++] = entry;
        used_ += size;
        remaining_ -= size;
    }
    bool overflow() const noexcept { return overflow_; }
    std::size_t size() const noexcept { return count_; }
    const Record *begin() const noexcept { return records_.get(); }
    const Record *end() const noexcept { return begin() + count_; }
    const Record &operator[](std::size_t i) const noexcept pre (i < count_) { return records_[i]; }
};
}
