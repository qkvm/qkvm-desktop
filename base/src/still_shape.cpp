#include <qkvm/base/still_shape.h>

#include <qkvm/rfb/inflate.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <vector>

namespace qkvm::base {

namespace {

using Bytes = std::span<const std::uint8_t>;

Bytes asBytes(std::span<const std::byte> bytes)
{
    return {reinterpret_cast<const std::uint8_t*>(bytes.data()), bytes.size()};
}

// The next marker from `at`, skipping 0xFF fill bytes (T.81 B.1.1.2 allows any number of 0xFF before a marker): the
// offset of its 0xFF in `markerAt` and the marker byte returned, or 0 where none is left. `at` must be at a 0xFF.
std::uint8_t markerFrom(Bytes jpeg, std::size_t at, std::size_t& markerAt)
{
    while (at + 1 < jpeg.size() && jpeg[at] == 0xFF && jpeg[at + 1] == 0xFF) {
        ++at;
    }
    if (at + 1 >= jpeg.size() || jpeg[at] != 0xFF) {
        return 0;
    }
    markerAt = at;
    return jpeg[at + 1];
}

// The entropy-coded data of a scan, from `at`: 0xFF00 is a stuffed 0xFF, RST0 to RST7 are part of it, and 0xFF fill
// bytes may come before any of these or before the marker that ends the scan. Returns the offset of that marker's 0xFF;
// `found` is set false where the data runs off the end with no marker.
std::size_t pastEntropy(Bytes jpeg, std::size_t at, bool& found)
{
    found = false;
    while (at < jpeg.size()) {
        if (jpeg[at] != 0xFF) {
            ++at;
            continue;
        }
        std::size_t fill = at;
        while (fill + 1 < jpeg.size() && jpeg[fill + 1] == 0xFF) {
            ++fill;
        }
        if (fill + 1 >= jpeg.size()) {
            return jpeg.size();
        }
        const std::uint8_t next = jpeg[fill + 1];
        if (next == 0x00 || (next >= 0xD0 && next <= 0xD7)) {
            at = fill + 2; // a stuffed 0xFF, or a restart marker: still the scan's data
            continue;
        }
        found = true;
        return fill;
    }
    return at;
}

// How many tables a quantisation table segment's body (DQT) holds: a run of tables, each a byte (Pq, Tq) then
// 64 * (1 + Pq) bytes, that exactly fills it; -1 where it is not that. FFmpeg reads whole tables and then looks for
// markers from where it stopped: a tail left over by a claimed length could hide one.
int dqtTables(Bytes body)
{
    int tables = 0;
    std::size_t at = 0;
    while (at < body.size()) {
        if ((body[at] >> 4) > 1 || (body[at] & 0x0F) > 3) {
            return -1;
        }
        at += std::size_t{1} + std::size_t{64} * static_cast<std::size_t>(1 + (body[at] >> 4));
        if (at > body.size()) {
            return -1;
        }
        ++tables;
    }
    return tables;
}

// How many tables a Huffman table segment's body (DHT) holds, the same way: a run of tables, each a byte (Tc, Th),
// sixteen counts, then the sum of the counts in symbols.
int dhtTables(Bytes body)
{
    int tables = 0;
    std::size_t at = 0;
    while (at < body.size()) {
        if ((body[at] >> 4) > 1 || (body[at] & 0x0F) > 3 || at + 17 > body.size()) {
            return -1;
        }
        std::size_t sum = 0;
        for (std::size_t one = 0; one < 16; ++one) {
            sum += body[at + 1 + one];
        }
        at += 17 + sum;
        if (at > body.size()) {
            return -1;
        }
        ++tables;
    }
    return tables;
}

std::uint32_t bigEndian(Bytes bytes, std::size_t at)
{
    return (std::uint32_t{bytes[at]} << 24U) | (std::uint32_t{bytes[at + 1]} << 16U) |
           (std::uint32_t{bytes[at + 2]} << 8U) | std::uint32_t{bytes[at + 3]};
}

// What a PNG's picture data inflates to: for each pass (one, or Adam7's seven where interlaced) that has pixels, a
// filter byte and the row's bytes for each of its rows. Zero where IHDR states no kind PNG has.
std::uint64_t pngPictureBytes(std::uint32_t width, std::uint32_t height, int depth, int colour, bool interlaced)
{
    int channels = 0;
    switch (colour) {
    case 0: // grey
        channels = depth == 1 || depth == 2 || depth == 4 || depth == 8 || depth == 16 ? 1 : 0;
        break;
    case 3: // a palette's indexes
        channels = depth == 1 || depth == 2 || depth == 4 || depth == 8 ? 1 : 0;
        break;
    case 2: // red, green, blue
    case 4: // grey and alpha
    case 6: // red, green, blue and alpha
        channels = depth == 8 || depth == 16 ? (colour == 2 ? 3 : colour == 4 ? 2 : 4) : 0;
        break;
    default:
        break;
    }
    if (channels == 0) {
        return 0;
    }
    const std::uint64_t bitsPerPixel = static_cast<std::uint64_t>(channels) * static_cast<std::uint64_t>(depth);
    const auto bytesOf = [bitsPerPixel](std::uint64_t across, std::uint64_t rows) {
        return across == 0 || rows == 0 ? std::uint64_t{0} : ((across * bitsPerPixel + 7) / 8 + 1) * rows;
    };
    if (!interlaced) {
        return bytesOf(width, height);
    }
    // Adam7's passes: where each begins across and down, and every how many pixels.
    constexpr std::array<std::array<std::uint64_t, 4>, 7> passes{{
        {0, 0, 8, 8},
        {4, 0, 8, 8},
        {0, 4, 4, 8},
        {2, 0, 4, 4},
        {0, 2, 2, 4},
        {1, 0, 2, 2},
        {0, 1, 1, 2},
    }};
    std::uint64_t all = 0;
    for (const auto& [x, y, everyX, everyY] : passes) {
        const std::uint64_t across = width > x ? (width - x + everyX - 1) / everyX : 0;
        const std::uint64_t rows = height > y ? (height - y + everyY - 1) / everyY : 0;
        all += bytesOf(across, rows);
    }
    return all;
}

// The chunks a PNG may have besides IHDR, IDAT and IEND: its palette and transparency, and what FFmpeg reads of its
// colour, size and text as a few numbers or one copy (a tEXt's text). Nothing FFmpeg inflates (zTXt, iTXt, iCCP) or
// reads into a list (eXIf) is on it, and any other chunk is refused unread.
constexpr std::array<std::array<char, 4>, 13> pngChunksAllowed{{
    {'P', 'L', 'T', 'E'},
    {'t', 'R', 'N', 'S'},
    {'g', 'A', 'M', 'A'},
    {'c', 'H', 'R', 'M'},
    {'s', 'R', 'G', 'B'},
    {'s', 'B', 'I', 'T'},
    {'c', 'I', 'C', 'P'},
    {'m', 'D', 'C', 'V'},
    {'c', 'L', 'L', 'I'},
    {'p', 'H', 'Y', 's'},
    {'b', 'K', 'G', 'D'},
    {'t', 'I', 'M', 'E'},
    {'t', 'E', 'X', 't'},
}};

bool sameByte(std::uint8_t one, char other)
{
    return one == static_cast<std::uint8_t>(other);
}

bool isChunk(Bytes type, const char (&name)[5])
{
    return std::equal(type.begin(), type.end(), name, name + 4, sameByte);
}

bool isAllowedChunk(Bytes type)
{
    for (const std::array<char, 4>& allowed : pngChunksAllowed) {
        if (std::equal(type.begin(), type.end(), allowed.begin(), allowed.end(), sameByte)) {
            return true;
        }
    }
    return false;
}

} // namespace

JpegShape jpegShape(std::span<const std::byte> bytes)
{
    const Bytes jpeg = asBytes(bytes);
    const auto refused = [](std::string_view why) { return JpegShape{why, false}; };
    if (jpeg.size() < 4 || jpeg[0] != 0xFF || jpeg[1] != 0xD8) {
        return refused("A JPEG that does not begin as one.");
    }
    std::size_t at = 2;
    int markers = 0;
    int sof = 0;
    int components = 0;
    int scans = 0;
    bool sawEnd = false;
    while (at < jpeg.size()) {
        std::size_t markerAt = 0;
        const std::uint8_t marker = markerFrom(jpeg, at, markerAt);
        if (marker == 0) {
            return refused("A JPEG with no marker where one is due.");
        }
        if (++markers > mostJpegMarkers) {
            return refused("A JPEG of more parts than any picture has.");
        }
        if (marker == 0xD9) { // EOI: no length, the end
            sawEnd = true;
            at = markerAt + 2;
            break;
        }
        // Everything from here has a two-byte length; a standalone marker (TEM, RSTn, SOI) or any marker not on the
        // list below is refused, as FFmpeg would read markers inside a segment skipped by a false length.
        if (markerAt + 4 > jpeg.size()) {
            return refused("A JPEG that ends inside a marker.");
        }
        const std::size_t length = (std::size_t{jpeg[markerAt + 2]} << 8U) | jpeg[markerAt + 3];
        if (length < 2 || markerAt + 2 + length > jpeg.size()) {
            return refused("A JPEG with a part longer than itself.");
        }
        const std::size_t body = markerAt + 4;
        const std::size_t next = markerAt + 2 + length;
        if (marker == 0xC0 || marker == 0xC1 || marker == 0xC2) {
            // A frame header: baseline, extended sequential or progressive (Huffman), exactly one, of length 8 + 3*Nf,
            // of a size shown.
            if (sof != 0 || length < 8) {
                return refused("A JPEG of more than one frame.");
            }
            components = jpeg[markerAt + 9];
            if (components < 1 || components > 4 ||
                length != 8 + std::size_t{3} * static_cast<std::size_t>(components)) {
                return refused("A JPEG whose frame is of no shape a picture has.");
            }
            const int height = (jpeg[markerAt + 5] << 8) | jpeg[markerAt + 6];
            const int width = (jpeg[markerAt + 7] << 8) | jpeg[markerAt + 8];
            if (width < 1 || height < 1 || width > mostStillWidth || height > mostStillHeight) {
                return refused("A JPEG of no size this program shows.");
            }
            sof = marker;
            at = next;
        } else if (marker == 0xDA) {
            // A scan, of length 6 + 2*Ns, then its entropy-coded data: one for each component at the most in a
            // sequential frame (each is in one scan), mostProgressiveScans in a progressive one.
            const int mostScans = sof == 0xC2 ? mostProgressiveScans : components;
            if (sof == 0 || ++scans > mostScans || length < 3) {
                return refused("A JPEG of more scans than any picture of its kind has.");
            }
            const int many = jpeg[body];
            if (many < 1 || many > components || length != 6 + std::size_t{2} * static_cast<std::size_t>(many)) {
                return refused("A JPEG whose scan is of no shape a picture has.");
            }
            bool nextMarker = false;
            at = pastEntropy(jpeg, next, nextMarker);
            if (!nextMarker) {
                return refused("A JPEG whose scan runs off its end.");
            }
        } else if (marker == 0xDD) {
            if (length != 4) { // a restart interval (DRI) is always four
                return refused("A JPEG whose restart interval is of no shape.");
            }
            at = next;
        } else if (marker == 0xDB || marker == 0xC4) {
            // Quantisation or Huffman tables, read whole and not by the segment's claimed length; each counted as a
            // marker of its own, as FFmpeg builds each anew whether its segment holds it alone or with hundreds of
            // others (the second security review of 0.3.0).
            const Bytes segment = jpeg.subspan(body, length - 2);
            const int tables = marker == 0xDB ? dqtTables(segment) : dhtTables(segment);
            if (tables < 0) {
                return refused("A JPEG whose tables are of no shape.");
            }
            markers += std::max(tables, 1) - 1;
            if (markers > mostJpegMarkers) {
                return refused("A JPEG of more parts than any picture has.");
            }
            at = next;
        } else if (marker == 0xFE || (marker >= 0xE0 && marker <= 0xEF)) {
            at = next; // a comment (COM) or application segment (APPn): free-form, skipped by its length
        } else {
            return refused("A JPEG of a kind no KVM sends."); // another frame kind, JPGn, DNL, reserved, ...
        }
    }
    if (!sawEnd || sof == 0 || scans == 0) {
        return refused("A JPEG with no frame, no scan or no end.");
    }
    // After EOI only 0xFF fill or 0x00 padding may remain.
    if (!std::all_of(jpeg.begin() + static_cast<std::ptrdiff_t>(at), jpeg.end(),
                     [](std::uint8_t byte) { return byte == 0xFF || byte == 0x00; })) {
        return refused("A JPEG with more after its end.");
    }
    return {{}, sof == 0xC2};
}

std::string_view pngRefused(std::span<const std::byte> bytes)
{
    const Bytes png = asBytes(bytes);
    constexpr std::array<std::uint8_t, 8> signature{0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
    if (png.size() < signature.size() || !std::equal(signature.begin(), signature.end(), png.begin())) {
        return "A PNG that does not begin as one.";
    }
    // The picture data's stream, a piece of it at a time (each inflates to some 1 MiB at the most, kept no longer
    // than its piece), never past what the picture holds, and in no more blocks than its length allows.
    constexpr std::size_t piece = 1024;
    rfb::Inflater inflater;
    std::vector<std::uint8_t> inflated;
    std::uint64_t holds = 0;
    std::uint64_t taken = 0;
    std::uint64_t fed = 0;
    std::uint64_t blocks = 0;
    enum class Data : std::uint8_t { NotYet, Reading, Over };
    Data data = Data::NotYet;
    int chunks = 0;
    bool sawHeader = false;
    std::size_t at = signature.size();
    for (;;) {
        if (at + 12 > png.size()) {
            return "A PNG that ends inside a chunk, or with no IEND.";
        }
        const std::uint32_t length = bigEndian(png, at);
        const Bytes type = png.subspan(at + 4, 4);
        if (length > 0x7FFFFFFFU || length > png.size() - at - 12) {
            return "A PNG with a chunk longer than itself.";
        }
        const Bytes body = png.subspan(at + 8, length);
        at += std::size_t{12} + length;
        if (!sawHeader) {
            // IHDR first, of a size shown and a kind PNG has: compression and filter 0, interlace none or Adam7.
            if (!isChunk(type, "IHDR") || length != 13) {
                return "A PNG that does not begin with its header.";
            }
            const std::uint32_t width = bigEndian(body, 0);
            const std::uint32_t height = bigEndian(body, 4);
            if (width < 1 || height < 1 || width > static_cast<std::uint32_t>(mostStillWidth) ||
                height > static_cast<std::uint32_t>(mostStillHeight)) {
                return "A PNG of no size this program shows.";
            }
            holds = body[10] == 0 && body[11] == 0 && body[12] <= 1
                        ? pngPictureBytes(width, height, body[8], body[9], body[12] == 1)
                        : 0;
            if (holds == 0) {
                return "A PNG of a kind there is none of.";
            }
            sawHeader = true;
        } else if (isChunk(type, "IDAT")) {
            if (data == Data::Over) {
                return "A PNG whose picture data is not in one run of chunks.";
            }
            data = Data::Reading;
            for (std::size_t from = 0; from < body.size(); from += piece) {
                const Bytes part = body.subspan(from, std::min(piece, body.size() - from));
                fed += part.size();
                rfb::InflateBounds bounds;
                bounds.mostBlocks = 1 + fed / pngBytesForEachBlock - blocks;
                inflated.clear();
                const base::Result<void> read =
                    inflater.inflate(part, static_cast<std::size_t>(holds - taken), inflated, bounds);
                blocks += inflater.blocksTaken();
                taken += inflated.size();
                if (!read) {
                    return read.error().code == "too_long"     ? "A PNG whose picture data inflates past its picture."
                           : read.error().code == "too_costly" ? "A PNG whose picture data is in more blocks than "
                                                                 "any encoder makes."
                           : read.error().code == "ended"      ? "A PNG with more after its picture data's end."
                                                               : "A PNG whose picture data is no zlib stream.";
                }
            }
        } else if (isChunk(type, "IEND")) {
            if (length != 0 || data == Data::NotYet) {
                return "A PNG with no picture data, or an end of no shape.";
            }
            if (at != png.size()) {
                return "A PNG with more after its end.";
            }
            return {};
        } else {
            if (data == Data::Reading) {
                data = Data::Over;
            }
            if (++chunks > mostPngChunks) {
                return "A PNG of more chunks than any picture has.";
            }
            if (!isAllowedChunk(type)) {
                return "A PNG with a chunk no KVM sends.";
            }
        }
    }
}

} // namespace qkvm::base
