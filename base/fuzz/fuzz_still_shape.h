#pragma once

#include <qkvm/base/fuzz_promise.h>
#include <qkvm/base/still_shape.h>
#include <qkvm/rfb/inflate.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

// The harness of what a still from a KVM or a server is held to before FFmpeg or Qt is handed it (still_shape.h: the
// second security review of 0.3.0, 9-C1), a reader by hand of what anybody may send: a JPEG's markers walked, a PNG's
// chunks walked and its picture data inflated a piece at a time within what its picture holds (fuzz_still_shape.cpp,
// libFuzzer's way in; test_core_fuzz_found, what it once found). still_shape.cpp is compiled into the fuzz target, so
// libFuzzer sees its branches; the inflater it reads with (rfb/src/inflate.cpp) too, without libFuzzer's eyes, as its
// own target fuzzes it (base/CMakeLists.txt says why). Each input is read both ways, as a JPEG and as a PNG (the
// decoder reads it the way it begins as), and what either takes is held to promises of the harness's own:
// - a JPEG taken begins as one, ends at its EOI with nothing after it but fill, and has a frame of the kind it is said
//   to be of (progressive, or sequential);
// - a PNG taken begins with its signature and its header, is of a size shown and ends at its IEND; and its picture
//   data, read again whole by another inflater within the blocks its length allows, makes no more than its picture
//   holds, as worked out here again from Adam7's own pattern, apart from the reader's sums.
//
// Its canary (fuzz_promise.h): a JPEG taken with fill bytes (0xFF, which T.81 allows before any marker) in a scan's
// data, walked past them to its end (no seed has them).
namespace qkvm::fuzz {

namespace still_shape {

inline std::uint32_t bigEndian(std::span<const std::uint8_t> bytes, std::size_t at)
{
    return (std::uint32_t{bytes[at]} << 24U) | (std::uint32_t{bytes[at + 1]} << 16U) |
           (std::uint32_t{bytes[at + 2]} << 8U) | std::uint32_t{bytes[at + 3]};
}

// Whether the marker `marker` (0xFF, then it) is anywhere in `jpeg` after its SOI.
inline bool holdsMarker(std::span<const std::uint8_t> jpeg, std::uint8_t marker)
{
    for (std::size_t at = 2; at + 1 < jpeg.size(); ++at) {
        if (jpeg[at] == 0xFF && jpeg[at + 1] == marker) {
            return true;
        }
    }
    return false;
}

// What the picture data of a PNG whose IHDR's body is `header` (of a kind PNG has: the reader took it) inflates to: a
// filter byte and the row's bytes for each row of each pass that has pixels. Adam7's passes from its own 8 by 8
// pattern: each pass's pixels are the columns and the rows of the square that hold its number.
inline std::uint64_t pictureBytes(std::span<const std::uint8_t> header)
{
    const std::uint64_t width = bigEndian(header, 0);
    const std::uint64_t height = bigEndian(header, 4);
    constexpr std::array<std::uint64_t, 7> channels{1, 0, 3, 1, 2, 0, 4}; // by colour type
    const std::uint64_t bits = std::uint64_t{header[8]} * (header[9] < channels.size() ? channels[header[9]] : 0);
    const auto rows = [bits](std::uint64_t across, std::uint64_t down) {
        return across == 0 || down == 0 ? std::uint64_t{0} : (1 + (across * bits + 7) / 8) * down;
    };
    if (header[12] != 1) {
        return rows(width, height);
    }
    constexpr std::array<std::array<std::uint8_t, 8>, 8> adam7{{
        {1, 6, 4, 6, 2, 6, 4, 6},
        {7, 7, 7, 7, 7, 7, 7, 7},
        {5, 6, 5, 6, 5, 6, 5, 6},
        {7, 7, 7, 7, 7, 7, 7, 7},
        {3, 6, 4, 6, 3, 6, 4, 6},
        {7, 7, 7, 7, 7, 7, 7, 7},
        {5, 6, 5, 6, 5, 6, 5, 6},
        {7, 7, 7, 7, 7, 7, 7, 7},
    }};
    std::uint64_t all = 0;
    for (std::uint8_t pass = 1; pass <= 7; ++pass) {
        std::uint64_t across = 0;
        std::uint64_t down = 0;
        for (std::size_t at = 0; at < 8; ++at) {
            const bool column = std::ranges::any_of(
                adam7, [at, pass](const std::array<std::uint8_t, 8>& line) { return line[at] == pass; });
            const bool row = std::ranges::find(adam7[at], pass) != adam7[at].end();
            across += column ? width / 8 + (at < width % 8 ? 1U : 0U) : 0U;
            down += row ? height / 8 + (at < height % 8 ? 1U : 0U) : 0U;
        }
        all += rows(across, down);
    }
    return all;
}

// Whether a scan's data in `jpeg`, a JPEG the reader took, holds fill bytes: 0xFF 0xFF in it, or before the marker
// that ends it. Its segments are walked by their lengths (with the fill T.81 allows before each marker), each scan's
// data to its end: a stuffed 0xFF (0xFF 0x00) and RST0 to RST7 are part of it, any other marker ends it.
inline bool fillInScan(std::span<const std::uint8_t> jpeg)
{
    std::size_t at = 2;
    for (;;) {
        while (at + 1 < jpeg.size() && jpeg[at] == 0xFF && jpeg[at + 1] == 0xFF) {
            ++at;
        }
        if (at + 4 > jpeg.size() || jpeg[at + 1] == 0xD9) {
            return false;
        }
        const bool scan = jpeg[at + 1] == 0xDA;
        at += 2 + ((std::size_t{jpeg[at + 2]} << 8U) | jpeg[at + 3]);
        for (; scan && at + 1 < jpeg.size(); ++at) {
            if (jpeg[at] != 0xFF) {
                continue;
            }
            const std::uint8_t next = jpeg[at + 1];
            if (next == 0xFF) {
                return true;
            }
            if (next != 0x00 && (next < 0xD0 || next > 0xD7)) {
                break;
            }
            ++at;
        }
    }
}

inline void holdJpeg(std::span<const std::uint8_t> jpeg, bool progressive)
{
    promise(jpeg.size() >= 4 && jpeg[0] == 0xFF && jpeg[1] == 0xD8, "a JPEG taken that does not begin as one");
    // Its EOI: the last 0xFF 0xD9 in it (fill and padding, all that may follow it, hold none).
    std::size_t end = jpeg.size();
    while (end >= 4 && (jpeg[end - 2] != 0xFF || jpeg[end - 1] != 0xD9)) {
        --end;
    }
    promise(end >= 4, "a JPEG taken with no end");
    promise(std::all_of(jpeg.begin() + static_cast<std::ptrdiff_t>(end), jpeg.end(),
                        [](std::uint8_t byte) { return byte == 0x00 || byte == 0xFF; }),
            "a JPEG taken with more after its end than fill");
    promise(progressive ? holdsMarker(jpeg, 0xC2) : (holdsMarker(jpeg, 0xC0) || holdsMarker(jpeg, 0xC1)),
            "a JPEG taken with no frame of the kind it is said to be of");
    if (fillInScan(jpeg)) {
        reached("a JPEG taken with fill bytes in a scan's data, walked past them to its end");
    }
}

inline void holdPng(std::span<const std::uint8_t> png)
{
    constexpr std::array<std::uint8_t, 8> signature{0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
    constexpr std::size_t head = 8 + 12 + 13; // the signature and IHDR
    promise(png.size() >= head + 12 && std::equal(signature.begin(), signature.end(), png.begin()) &&
                bigEndian(png, 8) == 13 && bigEndian(png, 12) == 0x49484452U,
            "a PNG taken that does not begin with its signature and its header");
    const std::uint32_t width = bigEndian(png, 16);
    const std::uint32_t height = bigEndian(png, 20);
    promise(width >= 1 && height >= 1 && width <= static_cast<std::uint32_t>(base::mostStillWidth) &&
                height <= static_cast<std::uint32_t>(base::mostStillHeight),
            "a PNG taken of a size not shown");
    promise(bigEndian(png, png.size() - 12) == 0 && bigEndian(png, png.size() - 8) == 0x49454E44U,
            "a PNG taken that does not end at its IEND");
    // Its picture data: the IDAT chunks' bodies, in their order.
    std::vector<std::uint8_t> data;
    for (std::size_t at = 8; at + 12 <= png.size();) {
        const std::size_t length = bigEndian(png, at);
        promise(length <= png.size() - at - 12, "a PNG taken with a chunk longer than itself");
        if (bigEndian(png, at + 4) == 0x49444154U) {
            const std::span<const std::uint8_t> body = png.subspan(at + 8, length);
            data.insert(data.end(), body.begin(), body.end());
        }
        at += 12 + length;
    }
    const std::uint64_t holds = pictureBytes(png.subspan(16, 13));
    rfb::Inflater inflater;
    rfb::InflateBounds bounds;
    bounds.mostBlocks = 1 + data.size() / base::pngBytesForEachBlock;
    std::vector<std::uint8_t> picture;
    const base::Result<void> read = inflater.inflate(data, static_cast<std::size_t>(holds), picture, bounds);
    const std::string code = read.ok() ? std::string() : read.error().code;
    promise(code != "too_long", "a PNG taken whose picture data makes more than its picture holds");
    promise(code != "too_costly", "a PNG taken whose picture data is in more blocks than its length allows");
    promise(read.ok(), "a PNG taken whose picture data, read whole, is refused");
}

} // namespace still_shape

inline void readStill(std::span<const std::uint8_t> input)
{
    const std::span<const std::byte> bytes = std::as_bytes(input);
    if (const base::JpegShape jpeg = base::jpegShape(bytes); jpeg.refused.empty()) {
        still_shape::holdJpeg(input, jpeg.progressive);
    }
    if (base::pngRefused(bytes).empty()) {
        still_shape::holdPng(input);
    }
}

} // namespace qkvm::fuzz
