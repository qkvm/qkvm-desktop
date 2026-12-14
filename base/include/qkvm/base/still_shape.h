#pragma once

#include <cstddef>
#include <span>
#include <string_view>

namespace qkvm::base {

// What a still (a JPEG or a PNG: a KVM's picture, a qKVM server's live JPEG or its cards, a KVM's snapshot, an alert's
// picture) is held to before FFmpeg or Qt sees a byte of it (the second security review of 0.3.0, 9-C1). The engine
// holds each still it decodes to it (engine/src/decoder.cpp), and the interface each picture it hands Qt's decoders: a
// snapshot a screen watch compares (ui/screen_shrink.cpp) and an alert's picture opened (ui/details_view.cpp). Neither
// decoder can be stopped once it decodes, and each does whatever work a picture asks of it: measured in the release
// build, a progressive JPEG of the largest size shown with as many tiny scans as a packet holds took FFmpeg 167 s of
// one core and Qt more than 300 s (each scan visits every block again), and a PNG of one pixel whose picture data is
// 8 MiB of one zlib stream of zeros took FFmpeg 174 s and Qt 22 s (each inflates on past the picture); each held a
// decoding thread that long. So a still is held to the shape a KVM or a server sends, as core's jpeg_pixels.cpp holds a
// Tight JPEG, and anything else is refused unread. Plain C++ on the standard library and the program's own inflater
// (rfb/inflate.h): a small library of its own (qkvm_still_shape, base/CMakeLists.txt) that the engine and the interface
// link; any thread.
//
// A JPEG: one frame, baseline or extended sequential (SOF0, SOF1) with one scan for each of its components at the most,
// or progressive (SOF2) with mostProgressiveScans at the most; of a size shown (at most mostStillWidth by
// mostStillHeight); each marker held to its exact length rule, its tables read whole and the entropy-coded data of its
// scans walked, mostJpegMarkers markers in all, each table counted as one; then EOI, and nothing after it but 0xFF or
// 0x00.
struct JpegShape {
    std::string_view refused; // why it was refused; empty where FFmpeg may be handed it
    bool progressive = false; // SOF2 (decoder.cpp lets go of such a picture's decoder with it)
};
JpegShape jpegShape(std::span<const std::byte> jpeg);

// A PNG: its signature, then IHDR of a size shown and a kind PNG has; chunks walked by their lengths, none but those
// listed in still_shape.cpp (nothing FFmpeg inflates or reads into a list of its own: no zTXt, iTXt, iCCP or eXIf),
// mostPngChunks of them besides IDAT; its IDAT one run of chunks, whose one zlib stream is inflated here before FFmpeg
// is handed it, by the program's own inflater (rfb/inflate.h) into a buffer of its own a piece at a time, and refused
// where it inflates past what its picture holds ((row bytes + 1) times the rows, of each pass where interlaced), has
// bytes after its end, is no zlib stream, or comes in more blocks than its length allows (pngBytesForEachBlock); then
// IEND, and nothing at all after it. Gives why it was refused, or nothing where FFmpeg may be handed it. The reading
// costs what inflating the picture costs, once more: at the largest (75.5 MB of 16-bit RGBA) some 0.65 s in the release
// build, and a packet's worst within these rules about 1 s with FFmpeg's own decoding (the one PNG a KVM or server is
// known to send here is a qKVM server's picture of no signal, of one pixel).
std::string_view pngRefused(std::span<const std::byte> png);

// The most scans a progressive JPEG may have. libjpeg's own progressive scripts (jpeg_simple_progression, which
// libjpeg-turbo, Qt, Pillow and ImageMagick use) make 6 scans of a grey picture, 10 of a colour one and 18 of four
// components, and mozjpeg's searched ones fewer than 20; no KVM or server this program meets sends a progressive JPEG
// at all (ustreamer, kvmd and FFmpeg's encoder make baseline ones). Each scan costs FFmpeg a visit of every block: 64
// of them some 42 ms at the largest size, in the release build.
inline constexpr int mostProgressiveScans = 64;
// The most markers a JPEG may have in all, each quantisation or Huffman table counted as one whether its segment holds
// it alone or with others: a progressive one's scans, a table before each, and as many others (a baseline picture has
// some ten, its two quantisation and four Huffman tables among them). Each costs FFmpeg work of its own (a Huffman
// table built anew, an Exif segment read into a list): a packet of them is refused, and so is a few segments of
// hundreds of tables each (one DHT segment holds 366 tables of a real AC table's size). Exif segments pass by their
// length: measured in the release build, FFmpeg read 125 of the largest (5,459 entries each) in 2.3 ms and Qt in
// 26 ms, and one whose directory points to itself in a tenth of a millisecond, without going round.
inline constexpr int mostJpegMarkers = 3 * mostProgressiveScans;
// The most chunks a PNG may have besides IDAT (a real one has IHDR, IEND and a few of colour and size).
inline constexpr int mostPngChunks = 64;
// The IDAT stream's bytes for each deflate block it may have, and one more: zlib, which every PNG this program meets is
// made with (FFmpeg's encoder, libpng, Pillow, Python's zlib), ends a block only when it holds 16,383 symbols, a bit
// each at the least (2 KiB), when it is a stored one of 32 KiB, or at the stream's end. The inflater here builds three
// tables 32,768 entries wide for each dynamic block: a stream of tiny ones is refused as it is read.
inline constexpr std::size_t pngBytesForEachBlock = 2048;
// The largest still taken: the largest picture the engine shows (engine/types.h: maxPictureWidth by maxPictureHeight,
// held equal to these in engine/src/decoder.cpp).
inline constexpr int mostStillWidth = 4096;
inline constexpr int mostStillHeight = 2304;

} // namespace qkvm::base
