module;
#include <png.h>
export module mojo.png;
import std;
import norma;

export namespace mojo::png {
using namespace norma;
struct Image {
    png_image image{};
    Image() { image.version = PNG_IMAGE_VERSION; }
    Image(const Image &) = delete;
    ~Image() { png_image_free(&image); }
};
inline result<std::vector<std::byte>> encode(unsigned width, unsigned height, bytes rgba) {
    if (!width || !height || size(width) * height > limits{}.expansion / 4 ||
        size(width) * height * 4 != rgba.size())
        return fail(error_code::invalid_argument, operation::write);
    Image writer;
    auto &img = writer.image;
    img.width = width;
    img.height = height;
    img.format = PNG_FORMAT_RGBA;
    png_alloc_size_t length{};
    auto write = [&](void *dest) -> result<void> {
        if (!png_image_write_to_memory(&img, dest, &length, 0, rgba.data(), 0, nullptr))
            return fail(error_code::io_failure, operation::write);
        return {};
    };
    write(nullptr)??;
    std::vector<std::byte> encoded(length);
    write(encoded.data())??;
    encoded.resize(length);
    Image check;
    auto &read = check.image;
    if (!png_image_begin_read_from_memory(&read, encoded.data(), encoded.size()) || read.width != width ||
        read.height != height)
        return fail(error_code::invalid_header, operation::decode);
    read.format = PNG_FORMAT_RGBA;
    std::vector<std::byte> pixels(rgba.size());
    if (!png_image_finish_read(&read, nullptr, pixels.data(), 0, nullptr) || !std::ranges::equal(pixels, rgba))
        return fail(error_code::checksum_mismatch, operation::decode);
    return encoded;
}
}
