#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>
#include <vector>

// Stills made byte by byte for the engine's tests of what a still may cost FFmpeg (the second security review of
// 0.3.0, 9-C1): a progressive JPEG of the largest picture shown with as many scans as a packet holds (each makes FFmpeg
// visit every block again: 167 s in the release build), a PNG of one pixel whose one zlib stream of zeros inflates to
// a thousand times its size (174 s), and the other ways of the same kind (a packet of tables, of text chunks, ...).
// None is a picture any KVM or server sends. Plain C++.
namespace qkvm::engine::crafted {

using Bytes = std::vector<std::uint8_t>;

// JPEG's order of bits: the highest of a byte first, a 0xFF in the data followed by a stuffed 0x00, and the last byte
// filled with ones.
class JpegBits {
public:
    explicit JpegBits(Bytes& into) : m_into(into) {}
    void put(std::uint32_t value, int count)
    {
        for (int bit = count - 1; bit >= 0; --bit) {
            m_byte = (m_byte << 1U) | ((value >> static_cast<unsigned>(bit)) & 1U);
            if (++m_used == 8) {
                flush();
            }
        }
    }
    void end()
    {
        while (m_used != 0) {
            put(1, 1);
        }
    }

private:
    void flush()
    {
        const auto byte = static_cast<std::uint8_t>(m_byte & 0xFFU);
        m_into.push_back(byte);
        if (byte == 0xFF) {
            m_into.push_back(0x00);
        }
        m_byte = 0;
        m_used = 0;
    }
    Bytes& m_into;
    unsigned m_byte = 0;
    int m_used = 0;
};

inline void jpegSegment(Bytes& into, std::uint8_t marker, const Bytes& body)
{
    const std::size_t length = body.size() + 2;
    into.insert(into.end(),
                {0xFF, marker, static_cast<std::uint8_t>(length >> 8U), static_cast<std::uint8_t>(length & 0xFFU)});
    into.insert(into.end(), body.begin(), body.end());
}

inline Bytes jpegSegment(std::uint8_t marker, const Bytes& body)
{
    Bytes segment;
    jpegSegment(segment, marker, body);
    return segment;
}

inline std::size_t blocksOf(int width, int height)
{
    return static_cast<std::size_t>((width + 7) / 8) * static_cast<std::size_t>((height + 7) / 8);
}

// The head of a JPEG of one grey component: SOI, a quantisation table, its frame (`frame`: the SOF marker), a DC table
// of one code (0: a difference of 0) and an AC table of one code (`acSymbol`).
inline Bytes greyJpegHead(std::uint8_t frame, int width, int height, std::uint8_t acSymbol)
{
    Bytes jpeg{0xFF, 0xD8};
    Bytes table(65, 0x01);
    table[0] = 0x00; // Pq 0, Tq 0
    jpegSegment(jpeg, 0xDB, table);
    jpegSegment(jpeg, frame,
                {8, static_cast<std::uint8_t>(height >> 8), static_cast<std::uint8_t>(height & 0xFF),
                 static_cast<std::uint8_t>(width >> 8), static_cast<std::uint8_t>(width & 0xFF), 1, 1, 0x11, 0});
    Bytes dc(18, 0);
    dc[1] = 1; // Tc 0, Th 0: one code of one bit, a difference of 0
    jpegSegment(jpeg, 0xC4, dc);
    Bytes ac(18, 0);
    ac[0] = 0x10; // Tc 1, Th 0: one code of one bit
    ac[1] = 1;
    ac[17] = acSymbol;
    jpegSegment(jpeg, 0xC4, ac);
    return jpeg;
}

// A progressive JPEG (SOF2) of one grey component, `width` by `height`, of at most `most` bytes: its DC scan, then as
// many AC scans (Ss 1, Se 63) as fit, or `scans` of them where that is not 0, each a few end-of-band runs (the AC
// table's one symbol, EOB14: 16384 blocks and the 14 bits after it more) that cover every block; then EOI. The picture
// needs 16384 blocks at least.
inline Bytes progressiveJpeg(int width, int height, std::size_t most, std::size_t scans = 0)
{
    const std::size_t blocks = blocksOf(width, height);
    Bytes jpeg = greyJpegHead(0xC2, width, height, 0xE0);
    jpegSegment(jpeg, 0xDA, {1, 1, 0x00, 0, 0, 0x00});
    {
        JpegBits bits(jpeg);
        for (std::size_t block = 0; block < blocks; ++block) {
            bits.put(0, 1);
        }
        bits.end();
    }
    Bytes scan;
    jpegSegment(scan, 0xDA, {1, 1, 0x00, 1, 63, 0x00});
    {
        JpegBits bits(scan);
        const std::size_t runs = (blocks + 32766) / 32767;
        std::size_t left = blocks;
        for (std::size_t run = 0; run < runs; ++run) {
            const std::size_t take = left / (runs - run);
            bits.put(0, 1);                                         // the one code: EOB14
            bits.put(static_cast<std::uint32_t>(take - 16384), 14); // the run beyond 2^14
            left -= take;
        }
        bits.end();
    }
    for (std::size_t made = 0; jpeg.size() + scan.size() + 2 <= most && (scans == 0 || made < scans); ++made) {
        jpeg.insert(jpeg.end(), scan.begin(), scan.end());
    }
    jpeg.insert(jpeg.end(), {0xFF, 0xD9});
    return jpeg;
}

// A baseline JPEG (SOF0) of one grey component, `width` by `height`, whose one scan comes again as often as fits in
// `most` bytes, or `scans` times where that is not 0: each a DC difference of 0 and an end of block for every block.
inline Bytes baselineJpeg(int width, int height, std::size_t most, std::size_t scans = 1)
{
    const std::size_t blocks = blocksOf(width, height);
    Bytes jpeg = greyJpegHead(0xC0, width, height, 0x00);
    Bytes scan;
    jpegSegment(scan, 0xDA, {1, 1, 0x00, 0, 63, 0x00});
    {
        JpegBits bits(scan);
        for (std::size_t block = 0; block < blocks; ++block) {
            bits.put(0, 2);
        }
        bits.end();
    }
    for (std::size_t made = 0; jpeg.size() + scan.size() + 2 <= most && (scans == 0 || made < scans); ++made) {
        jpeg.insert(jpeg.end(), scan.begin(), scan.end());
    }
    jpeg.insert(jpeg.end(), {0xFF, 0xD9});
    return jpeg;
}

// A small baseline JPEG (`width` by `height` as its frame says, `frame` its SOF marker; grey, the data of 16 by 16)
// with `before` right after its SOI and `after` after its EOI.
inline Bytes smallJpeg(const Bytes& before = {}, const Bytes& after = {}, std::uint8_t frame = 0xC0, int width = 16,
                       int height = 16)
{
    Bytes made = baselineJpeg(16, 16, std::size_t{1} << 20U);
    if (frame != 0xC0 || width != 16 || height != 16) {
        const Bytes head = greyJpegHead(frame, width, height, 0x00);
        std::copy(head.begin(), head.end(), made.begin()); // (the same length: only the frame's marker and size)
    }
    made.insert(made.begin() + 2, before.begin(), before.end());
    made.insert(made.end(), after.begin(), after.end());
    return made;
}

// `one` again and again, as many whole times as fit in `most` bytes.
inline Bytes repeated(const Bytes& one, std::size_t most)
{
    Bytes all;
    while (all.size() + one.size() <= most) {
        all.insert(all.end(), one.begin(), one.end());
    }
    return all;
}

// A Huffman table segment (DHT) of 162 symbols, as large as a real AC table, for table `id` of class 1.
inline Bytes largeHuffmanTable(int id)
{
    Bytes body{static_cast<std::uint8_t>(0x10 | id), 0, 2, 1, 3, 3, 2, 4, 3, 5, 5, 4, 4, 0, 0, 1, 0x7D};
    for (int symbol = 0; symbol < 162; ++symbol) {
        body.push_back(static_cast<std::uint8_t>(symbol));
    }
    return jpegSegment(0xC4, body);
}

// An APP1 segment of Exif: a TIFF header and one directory of as many entries as fit in a segment, their tags from
// `firstTag` on.
inline Bytes exifSegment(std::uint16_t firstTag)
{
    constexpr std::size_t entries = (65533 - 6 - 8 - 2 - 4) / 12;
    Bytes body{'E', 'x', 'i', 'f', 0, 0, 'I', 'I', 42, 0, 8, 0, 0, 0};
    body.push_back(static_cast<std::uint8_t>(entries & 0xFF));
    body.push_back(static_cast<std::uint8_t>(entries >> 8));
    for (std::size_t entry = 0; entry < entries; ++entry) {
        const auto tag = static_cast<std::uint16_t>(firstTag + entry);
        // The tag, SHORT, one of them, its value.
        body.insert(body.end(), {static_cast<std::uint8_t>(tag & 0xFF), static_cast<std::uint8_t>(tag >> 8), 3, 0, 1, 0,
                                 0, 0, 1, 0, 0, 0});
    }
    body.insert(body.end(), {0, 0, 0, 0});
    return jpegSegment(0xE1, body);
}

// Deflate's order of bits: the lowest of a byte first; a Huffman code from its highest bit.
class DeflateBits {
public:
    explicit DeflateBits(Bytes& into) : m_into(into) {}
    void put(std::uint32_t value, int count) // a number, its lowest bit first
    {
        for (int bit = 0; bit < count; ++bit) {
            one((value >> static_cast<unsigned>(bit)) & 1U);
        }
    }
    void code(std::uint32_t value, int length) // a Huffman code, its highest bit first
    {
        for (int bit = length - 1; bit >= 0; --bit) {
            one((value >> static_cast<unsigned>(bit)) & 1U);
        }
    }
    bool aligned() const { return m_used == 0; }
    void end()
    {
        if (m_used != 0) {
            m_into.push_back(static_cast<std::uint8_t>(m_byte));
            m_byte = 0;
            m_used = 0;
        }
    }

private:
    void one(unsigned bit)
    {
        m_byte |= bit << static_cast<unsigned>(m_used);
        if (++m_used == 8) {
            m_into.push_back(static_cast<std::uint8_t>(m_byte));
            m_byte = 0;
            m_used = 0;
        }
    }
    Bytes& m_into;
    unsigned m_byte = 0;
    int m_used = 0;
};

inline std::uint32_t crc32(std::string_view type, const Bytes& data)
{
    static const std::array<std::uint32_t, 256> table = [] {
        std::array<std::uint32_t, 256> made{};
        for (std::uint32_t n = 0; n < 256; ++n) {
            std::uint32_t c = n;
            for (int k = 0; k < 8; ++k) {
                c = (c & 1U) != 0 ? 0xEDB88320U ^ (c >> 1U) : c >> 1U;
            }
            made[n] = c;
        }
        return made;
    }();
    std::uint32_t crc = 0xFFFFFFFFU;
    const auto add = [&](std::uint8_t byte) { crc = table[(crc ^ byte) & 0xFFU] ^ (crc >> 8U); };
    for (const char letter : type) {
        add(static_cast<std::uint8_t>(letter));
    }
    for (const std::uint8_t byte : data) {
        add(byte);
    }
    return crc ^ 0xFFFFFFFFU;
}

inline void bigEndian(Bytes& into, std::uint32_t value)
{
    into.insert(into.end(), {static_cast<std::uint8_t>(value >> 24U), static_cast<std::uint8_t>(value >> 16U),
                             static_cast<std::uint8_t>(value >> 8U), static_cast<std::uint8_t>(value)});
}

// A chunk of a PNG: its length, type, data and CRC.
inline Bytes pngChunk(std::string_view type, const Bytes& data)
{
    Bytes chunk;
    bigEndian(chunk, static_cast<std::uint32_t>(data.size()));
    chunk.insert(chunk.end(), type.begin(), type.end());
    chunk.insert(chunk.end(), data.begin(), data.end());
    bigEndian(chunk, crc32(type, data));
    return chunk;
}

inline std::uint32_t adler32(const Bytes& data)
{
    std::uint32_t a = 1;
    std::uint32_t b = 0;
    for (const std::uint8_t byte : data) {
        a = (a + byte) % 65521U;
        b = (b + a) % 65521U;
    }
    return (b << 16U) | a;
}

// A zlib stream of `data` (at most 65535 bytes) in one stored block, with `emptyBefore` stored blocks of nothing before
// it and `emptyAfter` after it (the last of them the stream's last block).
inline Bytes storedStream(const Bytes& data, std::size_t emptyBefore = 0, std::size_t emptyAfter = 0)
{
    const auto stored = [](Bytes& into, std::size_t length, bool last) {
        into.insert(into.end(),
                    {static_cast<std::uint8_t>(last ? 0x01 : 0x00), static_cast<std::uint8_t>(length & 0xFFU),
                     static_cast<std::uint8_t>(length >> 8U), static_cast<std::uint8_t>(~length & 0xFFU),
                     static_cast<std::uint8_t>((~length >> 8U) & 0xFFU)});
    };
    Bytes stream{0x78, 0x01};
    for (std::size_t empty = 0; empty < emptyBefore; ++empty) {
        stored(stream, 0, false);
    }
    stored(stream, data.size(), emptyAfter == 0);
    stream.insert(stream.end(), data.begin(), data.end());
    for (std::size_t empty = 0; empty < emptyAfter; ++empty) {
        stored(stream, 0, empty + 1 == emptyAfter);
    }
    bigEndian(stream, adler32(data));
    return stream;
}

// A zlib stream of `zeros` matches of 258 zero bytes after one literal zero (1 + 258 * zeros bytes inflated), in one
// dynamic block whose codes are a bit each: some 1032 bytes inflated for each byte of it.
inline Bytes zerosStream(std::size_t zeros)
{
    Bytes stream{0x78, 0x01};
    DeflateBits bits(stream);
    bits.put(1, 1);  // the last block
    bits.put(2, 2);  // dynamic Huffman codes
    bits.put(29, 5); // HLIT: 286 literal and length codes
    bits.put(0, 5);  // HDIST: one distance code
    bits.put(15, 4); // HCLEN: all 19 code length codes
    // The code length code: 18 (a run of zeros) one bit, 1 and 2 two bits each.
    constexpr std::array<int, 19> order{16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
    for (const int symbol : order) {
        bits.put(symbol == 18 ? 1 : (symbol == 1 || symbol == 2) ? 2 : 0, 3);
    }
    // Lengths: literal 0 two bits, 1 to 255 none, 256 (the end) two bits, 257 to 284 none, 285 (258 bytes) one bit;
    // distance 0 (one back) one bit. Codes of the code length code: 18 is 0, 1 is 10, 2 is 11.
    bits.code(0b11, 2); // literal 0: 2
    bits.code(0, 1);
    bits.put(127, 7); // 138 zeros
    bits.code(0, 1);
    bits.put(106, 7);   // 117 zeros (to 255)
    bits.code(0b11, 2); // 256: 2
    bits.code(0, 1);
    bits.put(17, 7);    // 28 zeros (to 284)
    bits.code(0b10, 2); // 285: 1
    bits.code(0b10, 2); // distance 0: 1
    // The codes: 285 is 0, literal 0 is 10, the end 11; distance 0 is 0. So a match of 258 bytes one back is 00.
    bits.code(0b10, 2); // a literal 0
    std::size_t left = zeros;
    while (left > 0 && !bits.aligned()) {
        bits.code(0, 2);
        --left;
    }
    stream.insert(stream.end(), left / 4, 0x00); // four matches a byte
    for (left %= 4; left > 0; --left) {
        bits.code(0, 2);
    }
    bits.code(0b11, 2); // the end of the block
    bits.end();
    // Adler-32 of so many zeros: its first sum stays 1, its second is the count.
    const std::uint64_t inflated = 1 + std::uint64_t{258} * zeros;
    bigEndian(stream, static_cast<std::uint32_t>(((inflated % 65521U) << 16U) | 1U));
    return stream;
}

// A PNG: its signature, IHDR (`width` by `height`, `depth` bits, colour type `colour`, Adam7 where `interlaced`),
// `chunks` (whole chunks), one IDAT of `stream`, IEND, and `after`.
inline Bytes pngOf(std::uint32_t width, std::uint32_t height, int depth, int colour, bool interlaced,
                   const Bytes& chunks, const Bytes& stream, const Bytes& after = {})
{
    Bytes png{0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
    Bytes header;
    bigEndian(header, width);
    bigEndian(header, height);
    header.insert(header.end(), {static_cast<std::uint8_t>(depth), static_cast<std::uint8_t>(colour), 0, 0,
                                 static_cast<std::uint8_t>(interlaced ? 1 : 0)});
    const Bytes ihdr = pngChunk("IHDR", header);
    png.insert(png.end(), ihdr.begin(), ihdr.end());
    png.insert(png.end(), chunks.begin(), chunks.end());
    const Bytes idat = pngChunk("IDAT", stream);
    png.insert(png.end(), idat.begin(), idat.end());
    const Bytes iend = pngChunk("IEND", {});
    png.insert(png.end(), iend.begin(), iend.end());
    png.insert(png.end(), after.begin(), after.end());
    return png;
}

// A grey PNG of one black pixel (its filter byte and the pixel, stored), with `chunks` before its IDAT.
inline Bytes onePixelPng(const Bytes& chunks = {}, const Bytes& after = {})
{
    return pngOf(1, 1, 8, 0, false, chunks, storedStream({0, 0}), after);
}

// A grey PNG of one pixel whose IDAT is one zlib stream of zeros as long as fits in `most` bytes.
inline Bytes pngOfZeros(std::size_t most)
{
    // The signature, IHDR, IDAT's and IEND's frames, zlib's two bytes and Adler-32, and a few bits of the block's
    // header: what is left is four matches a byte.
    constexpr std::size_t frame = 8 + 25 + 12 + 12 + 2 + 4 + 16;
    return pngOf(1, 1, 8, 0, false, {}, zerosStream(most > frame ? (most - frame) * 4 : 1));
}

} // namespace qkvm::engine::crafted
