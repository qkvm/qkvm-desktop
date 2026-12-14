#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <iterator>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <qkvm/base/still_shape.h>

#include <QBuffer>
#include <QByteArray>
#include <QImage>
#include <QImageWriter>
#include <QTest>

#include <windows.h>

#include <psapi.h>

#include "crafted_stills.h"
#include "decoder.h"

using qkvm::engine::Codec;
using qkvm::engine::crafted::Bytes;
namespace crafted = qkvm::engine::crafted;

namespace {

constexpr std::size_t most = qkvm::engine::maxPacketBytes;
// How long a still may take to be refused: it is read, and never decoded.
constexpr double refusedWithinMs = 50;

// What a still's decoder made of a still: the code of its failure ("" where it gave a picture), the picture's size, and
// how long the decoder took.
struct Made {
    QString code;
    int width = 0;
    int height = 0;
    double ms = 0;
};

Made decoded(qkvm::engine::Decoder& decoder, const Bytes& still)
{
    std::vector<std::byte> padded(still.size() + AV_INPUT_BUFFER_PADDING_SIZE, std::byte{0});
    if (!still.empty()) {
        std::memcpy(padded.data(), still.data(), still.size());
    }
    const auto began = std::chrono::steady_clock::now();
    const qkvm::base::Result<qkvm::engine::Picture> made = decoder.decode(padded, still.size(), 0);
    Made said;
    said.ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - began).count();
    if (!made) {
        said.code = QString::fromStdString(made.error().code);
    } else if (!made.value()) {
        said.code = QStringLiteral("no picture");
    } else {
        said.width = made.value().frame->width;
        said.height = made.value().frame->height;
    }
    return said;
}

// By a still's decoder of its own, as a stream's (Codec::Still).
Made decoded(const Bytes& still)
{
    auto decoder = qkvm::engine::makeSoftwareDecoder(Codec::Still);
    if (!decoder) {
        return {QStringLiteral("no decoder")};
    }
    return decoded(*decoder.value(), still);
}

const QString refused = QString::fromLatin1(qkvm::engine::refusedByTheGate.data(),
                                            static_cast<qsizetype>(qkvm::engine::refusedByTheGate.size()));

Bytes concatenated(std::initializer_list<Bytes> parts)
{
    Bytes all;
    for (const Bytes& part : parts) {
        all.insert(all.end(), part.begin(), part.end());
    }
    return all;
}

// A zlib stream of `bytes` zeros, as zlib makes it (Qt's own: qCompress puts the length in front of it).
Bytes zlibOfZeros(std::size_t bytes)
{
    const QByteArray made = qCompress(QByteArray(static_cast<qsizetype>(bytes), '\0'));
    return Bytes(made.begin() + 4, made.end());
}

// What a PNG's picture data inflates to, worked out here on its own: a filter byte and the row's bytes for each row of
// each pass (Adam7's seven where interlaced) that has pixels.
std::size_t pictureBytes(std::size_t width, std::size_t height, std::size_t bitsPerPixel, bool interlaced)
{
    const auto bytesOf = [bitsPerPixel](std::size_t across, std::size_t rows) {
        return across == 0 || rows == 0 ? std::size_t{0} : ((across * bitsPerPixel + 7) / 8 + 1) * rows;
    };
    if (!interlaced) {
        return bytesOf(width, height);
    }
    constexpr std::array<std::array<std::size_t, 4>, 7> passes{
        {{0, 0, 8, 8}, {4, 0, 8, 8}, {0, 4, 4, 8}, {2, 0, 4, 4}, {0, 2, 2, 4}, {1, 0, 2, 2}, {0, 1, 1, 2}}};
    std::size_t all = 0;
    for (const auto& [x, y, everyX, everyY] : passes) {
        all += bytesOf(width > x ? (width - x + everyX - 1) / everyX : 0,
                       height > y ? (height - y + everyY - 1) / everyY : 0);
    }
    return all;
}

// A screen as a KVM shows one: bands of colour, blocks, and some noise.
QImage aScreen(int width, int height, QImage::Format format)
{
    QImage image(width, height, QImage::Format_RGB32);
    std::uint32_t seed = 12345;
    for (int y = 0; y < image.height(); ++y) {
        auto* line = reinterpret_cast<QRgb*>(image.scanLine(y));
        for (int x = 0; x < image.width(); ++x) {
            seed = seed * 1664525U + 1013904223U;
            const int noise = static_cast<int>((seed >> 24U) & 0x0FU);
            const bool block = ((x / 256) + (y / 128)) % 3 == 0;
            line[x] = qRgb((x / 16 + noise) & 0xFF, block ? 200 : (y / 9) & 0xFF, ((x + y) / 32 + noise) & 0xFF);
        }
    }
    return image.convertToFormat(format);
}

// A picture as Qt's own writers make it (libjpeg-turbo's and libpng's).
Bytes written(const QImage& image, const char* format, int quality = -1, bool optimized = false,
              bool progressive = false)
{
    QByteArray bytes;
    QBuffer buffer(&bytes);
    buffer.open(QIODevice::WriteOnly);
    QImageWriter writer(&buffer, format);
    writer.setQuality(quality);
    writer.setOptimizedWrite(optimized);
    writer.setProgressiveScanWrite(progressive);
    if (!writer.write(image)) {
        return {};
    }
    return Bytes(bytes.begin(), bytes.end());
}

int scansOf(const Bytes& jpeg)
{
    int scans = 0;
    for (std::size_t at = 0; at + 1 < jpeg.size(); ++at) {
        scans += jpeg[at] == 0xFF && jpeg[at + 1] == 0xDA ? 1 : 0;
    }
    return scans;
}

// A JPEG without its Huffman tables, as a USB capture's MJPEG comes (its decoder takes JPEG's own tables, K.3, which a
// JPEG whose coding was not optimised was made with): its segments before the first scan walked by their lengths.
Bytes withoutHuffmanTables(const Bytes& jpeg)
{
    Bytes kept(jpeg.begin(), jpeg.begin() + 2);
    std::size_t at = 2;
    while (at + 4 <= jpeg.size() && jpeg[at] == 0xFF && jpeg[at + 1] != 0xDA) {
        const std::size_t length = (std::size_t{jpeg[at + 2]} << 8U) | jpeg[at + 3];
        if (jpeg[at + 1] != 0xC4) {
            kept.insert(kept.end(), jpeg.begin() + static_cast<std::ptrdiff_t>(at),
                        jpeg.begin() + static_cast<std::ptrdiff_t>(at + 2 + length));
        }
        at += 2 + length;
    }
    kept.insert(kept.end(), jpeg.begin() + static_cast<std::ptrdiff_t>(at), jpeg.end());
    return kept;
}

Bytes fileOf(const std::filesystem::path& path)
{
    std::ifstream in(path, std::ios::binary);
    return Bytes(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

[[maybe_unused]] double privateMb() // (not under the address sanitizer: aProgressiveJpegsDecoderIsLetGoOfWithIt)
{
    PROCESS_MEMORY_COUNTERS_EX counters{};
    counters.cb = sizeof(counters);
    GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&counters), sizeof(counters));
    return static_cast<double>(counters.PrivateUsage) / (1024.0 * 1024.0);
}

} // namespace

// A still is held to the shape a KVM or a server sends before FFmpeg sees a byte of it (the second security review of
// 0.3.0, 9-C1: still_shape.h). Each crafted still is refused by the gate in under 50 ms, unread by FFmpeg (in the
// release build a packet of progressive scans took 167 s, a PNG of a packet of zeros 174 s, one of a packet of text
// chunks more than five minutes); real stills of every kind this program is sent are decoded as before.
class TestStills : public QObject {
    Q_OBJECT

private slots:
    void initTestCase() { qkvm::engine::quietFfmpeg(); }

    void aProgressiveJpegOfMoreScansThanAnyEncoderMakesIsRefusedUnread()
    {
        // At the most (its DC scan and 63 AC scans) it is decoded; one more scan is refused.
        const Made atTheMost =
            decoded(crafted::progressiveJpeg(4096, 2304, most, qkvm::base::mostProgressiveScans - 1));
        QCOMPARE(atTheMost.code, QString());
        QCOMPARE(atTheMost.width, 4096);
        QCOMPARE(decoded(crafted::progressiveJpeg(4096, 2304, most, qkvm::base::mostProgressiveScans)).code, refused);
        // A packet of them: 418,502 scans, each of which FFmpeg would visit every block of the picture for.
        const Bytes packet = crafted::progressiveJpeg(4096, 2304, most);
        QVERIFY(packet.size() <= most && scansOf(packet) > 400000);
        const Made all = decoded(packet);
        QCOMPARE(all.code, refused);
        QVERIFY2(all.ms < refusedWithinMs, qPrintable(QStringLiteral("refused after %1 ms").arg(all.ms)));
    }

    void aSequentialJpegHasAScanForEachComponentAtMost()
    {
        QCOMPARE(decoded(crafted::baselineJpeg(64, 64, most, 1)).code, QString());
        QCOMPARE(decoded(crafted::baselineJpeg(64, 64, most, 2)).code, refused);
        const Made all = decoded(crafted::baselineJpeg(4096, 2304, most, 0));
        QCOMPARE(all.code, refused);
        QVERIFY2(all.ms < refusedWithinMs, qPrintable(QStringLiteral("refused after %1 ms").arg(all.ms)));
    }

    void aJpegOfMoreMarkersThanAnyPictureHasIsRefused()
    {
        // The small JPEG has six (its table, frame, two Huffman tables, scan and end): comments up to the most are
        // decoded, one more is refused.
        const Bytes comment = crafted::jpegSegment(0xFE, {'q'});
        const auto comments = [&comment](int count) {
            return crafted::repeated(comment, comment.size() * static_cast<std::size_t>(count));
        };
        QCOMPARE(decoded(crafted::smallJpeg(comments(qkvm::base::mostJpegMarkers - 6))).code, QString());
        QCOMPARE(decoded(crafted::smallJpeg(comments(qkvm::base::mostJpegMarkers - 5))).code, refused);
        // A packet of Huffman tables of 162 symbols, each built anew by FFmpeg (45,840 of them: 312 ms).
        const Made tables = decoded(crafted::smallJpeg(crafted::repeated(crafted::largeHuffmanTable(1), most - 256)));
        QCOMPARE(tables.code, refused);
        QVERIFY2(tables.ms < refusedWithinMs, qPrintable(QStringLiteral("refused after %1 ms").arg(tables.ms)));
    }

    void eachTableOfASegmentCountsAsAMarkerOfItsOwn()
    {
        // FFmpeg builds each table anew whether its segment holds it alone or with others, and one segment holds
        // hundreds (the second security review of 0.3.0): a packet of segments of 366 Huffman tables of 162 symbols
        // each (46,848 tables in 128 segments) is refused at once.
        const auto segmentOf = [](std::uint8_t marker, const Bytes& table, int count) {
            const std::size_t bytes = table.size() * static_cast<std::size_t>(count);
            return crafted::jpegSegment(marker, crafted::repeated(table, bytes));
        };
        const Bytes large = crafted::largeHuffmanTable(1);
        const Bytes many = crafted::repeated(segmentOf(0xC4, Bytes(large.begin() + 4, large.end()), 366), most - 256);
        const Made tables = decoded(crafted::smallJpeg(many));
        QVERIFY2(tables.code == refused && tables.ms < refusedWithinMs,
                 qPrintable(QStringLiteral("\"%1\" after %2 ms").arg(tables.code).arg(tables.ms)));
        // The small JPEG has six markers: a segment of tables up to the most is decoded, one table more is refused, of
        // either kind.
        Bytes oneCode(18, 0); // a DC table (Tc 0, Th 0) of one code of one bit, a difference of 0
        oneCode[1] = 1;
        const Bytes quantisation(65, 0x01); // Pq 0, Tq 1
        for (const auto& [marker, table] :
             {std::pair{std::uint8_t{0xC4}, oneCode}, std::pair{std::uint8_t{0xDB}, quantisation}}) {
            QCOMPARE(decoded(crafted::smallJpeg(segmentOf(marker, table, qkvm::base::mostJpegMarkers - 6))).code,
                     QString());
            QCOMPARE(decoded(crafted::smallJpeg(segmentOf(marker, table, qkvm::base::mostJpegMarkers - 5))).code,
                     refused);
        }
    }

    void aJpegOfAKindOrSizeNoKvmSendsIsRefused()
    {
        QCOMPARE(decoded(crafted::baselineJpeg(4096, 2304, most, 1)).width, 4096);
        QCOMPARE(decoded(crafted::smallJpeg({}, {}, 0xC0, 4097, 16)).code, refused);
        QCOMPARE(decoded(crafted::smallJpeg({}, {}, 0xC0, 16, 2305)).code, refused);
        QCOMPARE(decoded(crafted::smallJpeg({}, {}, 0xC0, 16, 0)).code, refused); // (its height said later, by DNL)
        // Extended sequential, as baseline.
        QCOMPARE(decoded(crafted::smallJpeg({}, {}, 0xC1)).code, QString());
        // Lossless, differential, arithmetic coding, JPEG-LS.
        for (const std::uint8_t frame : std::initializer_list<std::uint8_t>{0xC3, 0xC5, 0xC9, 0xCA, 0xF7}) {
            QCOMPARE(decoded(crafted::smallJpeg({}, {}, frame)).code, refused);
        }
        // A second frame, and a marker of no length where one with a length is due.
        QCOMPARE(decoded(crafted::smallJpeg(crafted::jpegSegment(0xC0, {8, 0, 16, 0, 16, 1, 1, 0x11, 0}))).code,
                 refused);
        QCOMPARE(decoded(crafted::smallJpeg({0xFF, 0xD0})).code, refused);
    }

    void aJpegEndsAtItsEoi()
    {
        // Fill after it, as a capture's buffer may hold.
        QCOMPARE(decoded(crafted::smallJpeg({}, {0x00, 0x00, 0xFF})).code, QString());
        QCOMPARE(decoded(crafted::smallJpeg({}, {'x'})).code, refused);
        QCOMPARE(decoded(crafted::smallJpeg({}, crafted::smallJpeg())).code, refused); // a second picture after it
        Bytes cut = crafted::smallJpeg();
        cut.resize(cut.size() - 2); // no EOI
        QCOMPARE(decoded(cut).code, refused);
    }

    void aPngWhoseDataInflatesPastItsPictureIsRefusedUnread()
    {
        QCOMPARE(decoded(crafted::pngOfZeros(4096)).code, refused);
        // A packet of one zlib stream of zeros (some 8.6 GB), which FFmpeg inflates two bytes at a time.
        const Bytes packet = crafted::pngOfZeros(most);
        QVERIFY(packet.size() <= most && packet.size() > most - 64);
        const Made all = decoded(packet);
        QCOMPARE(all.code, refused);
        QVERIFY2(all.ms < refusedWithinMs, qPrintable(QStringLiteral("refused after %1 ms").arg(all.ms)));
    }

    void aPngIsInflatedToWhatItsPictureHoldsAndNoMore_data()
    {
        QTest::addColumn<int>("depth");
        QTest::addColumn<int>("colour");
        QTest::addColumn<int>("channels");
        // Every kind PNG has, each as wide as no whole byte and as high as no whole pass of Adam7's.
        const std::array<std::array<int, 3>, 15> kinds{{{1, 0, 1},
                                                        {2, 0, 1},
                                                        {4, 0, 1},
                                                        {8, 0, 1},
                                                        {16, 0, 1},
                                                        {8, 2, 3},
                                                        {16, 2, 3},
                                                        {1, 3, 1},
                                                        {2, 3, 1},
                                                        {4, 3, 1},
                                                        {8, 3, 1},
                                                        {8, 4, 2},
                                                        {16, 4, 2},
                                                        {8, 6, 4},
                                                        {16, 6, 4}}};
        for (const auto& [depth, colour, channels] : kinds) {
            QTest::addRow("colour %d, %d bits", colour, depth) << depth << colour << channels;
        }
    }

    void aPngIsInflatedToWhatItsPictureHoldsAndNoMore()
    {
        QFETCH(int, depth);
        QFETCH(int, colour);
        QFETCH(int, channels);
        const Bytes palette = colour == 3 ? crafted::pngChunk("PLTE", {0, 0, 0}) : Bytes{};
        for (const bool interlaced : {false, true}) {
            for (const std::pair<int, int>& size : {std::pair{13, 7}, std::pair{1, 1}, std::pair{9, 2}}) {
                const int width = size.first;
                const int height = size.second;
                const std::size_t bits = static_cast<std::size_t>(channels) * static_cast<std::size_t>(depth);
                const std::size_t holds =
                    pictureBytes(static_cast<std::size_t>(width), static_cast<std::size_t>(height), bits, interlaced);
                const auto png = [&](std::size_t bytes) {
                    return crafted::pngOf(static_cast<std::uint32_t>(width), static_cast<std::uint32_t>(height), depth,
                                          colour, interlaced, palette, zlibOfZeros(bytes));
                };
                const QByteArray where = QStringLiteral("%1 by %2%3")
                                             .arg(width)
                                             .arg(height)
                                             .arg(interlaced ? QStringLiteral(", Adam7") : QString())
                                             .toUtf8();
                const Made whole = decoded(png(holds));
                QVERIFY2(whole.code.isEmpty() && whole.width == width && whole.height == height,
                         qPrintable(QStringLiteral("%1: %2").arg(QString::fromUtf8(where), whole.code)));
                QVERIFY2(decoded(png(holds + 1)).code == refused, where.constData());
            }
        }
    }

    void aPngOfAChunkFfmpegInflatesOrListsIsRefused()
    {
        QCOMPARE(decoded(crafted::onePixelPng()).code, QString());
        QCOMPARE(decoded(crafted::onePixelPng(crafted::pngChunk("tEXt", {'k', 0, 'v'}))).code, QString());
        const Bytes stream = crafted::storedStream({'v'});
        for (const auto& [type, head] :
             {std::pair{"zTXt", Bytes{'k', 0, 0}}, std::pair{"iTXt", Bytes{'k', 0, 1, 0, 0, 0}},
              std::pair{"iCCP", Bytes{'p', 0, 0}}, std::pair{"eXIf", Bytes{}}, std::pair{"abCd", Bytes{}}}) {
            QVERIFY2(decoded(crafted::onePixelPng(crafted::pngChunk(type, concatenated({head, stream})))).code ==
                         refused,
                     type);
        }
        // As many chunks besides IDAT as the most are decoded; one more is refused.
        Bytes texts;
        int key = 0;
        const auto addText = [&texts, &key] {
            const std::string name = "k" + std::to_string(key++);
            Bytes body(name.begin(), name.end());
            body.push_back(0);
            const Bytes chunk = crafted::pngChunk("tEXt", body);
            texts.insert(texts.end(), chunk.begin(), chunk.end());
        };
        while (key < qkvm::base::mostPngChunks) {
            addText();
        }
        QCOMPARE(decoded(crafted::onePixelPng(texts)).code, QString());
        addText();
        QCOMPARE(decoded(crafted::onePixelPng(texts)).code, refused);
        // A packet of them, of keys all different: FFmpeg's list of them took more than five minutes.
        while (texts.size() + 128 < most) {
            addText();
        }
        const Made all = decoded(crafted::onePixelPng(texts));
        QCOMPARE(all.code, refused);
        QVERIFY2(all.ms < refusedWithinMs, qPrintable(QStringLiteral("refused after %1 ms").arg(all.ms)));
    }

    void aPngEndsAtItsIendAndItsDataAtItsStreamsEnd()
    {
        QCOMPARE(decoded(crafted::onePixelPng({}, {0x00})).code, refused);
        QCOMPARE(decoded(crafted::onePixelPng({}, crafted::onePixelPng())).code, refused);
        // Bytes after the zlib stream's end, in its IDAT.
        QCOMPARE(
            decoded(crafted::pngOf(1, 1, 8, 0, false, {}, concatenated({crafted::storedStream({0, 0}), {0}}))).code,
            refused);
        // Its IDAT in two runs, a chunk between them.
        const Bytes stream = crafted::storedStream({0, 0});
        Bytes split = crafted::pngOf(1, 1, 8, 0, false, {}, Bytes(stream.begin(), stream.begin() + 4));
        split.resize(split.size() - 12); // without IEND
        split = concatenated({split, crafted::pngChunk("tEXt", {'k', 0}),
                              crafted::pngChunk("IDAT", Bytes(stream.begin() + 4, stream.end())),
                              crafted::pngChunk("IEND", {})});
        QCOMPARE(decoded(split).code, refused);
        // No IEND.
        Bytes cut = crafted::onePixelPng();
        cut.resize(cut.size() - 12);
        QCOMPARE(decoded(cut).code, refused);
    }

    void aPngOfDataInMoreBlocksThanItsLengthAllowsIsRefused()
    {
        // One block for its first 2 KiB, and one more for each 2 KiB after: a picture of 2100 bytes stored, then an
        // empty last block, is decoded; one more empty block is refused, and so is a tiny stream of two.
        const Bytes rows(2100, 0); // 1 by 1050, grey: a filter byte and a pixel a row
        QCOMPARE(decoded(crafted::pngOf(1, 1050, 8, 0, false, {}, crafted::storedStream(rows, 0, 1))).code, QString());
        QCOMPARE(decoded(crafted::pngOf(1, 1050, 8, 0, false, {}, crafted::storedStream(rows, 0, 2))).code, refused);
        QCOMPARE(decoded(crafted::pngOf(1, 1, 8, 0, false, {}, crafted::storedStream({0, 0}, 1))).code, refused);
        // A packet of empty blocks.
        const Made all =
            decoded(crafted::pngOf(1, 1, 8, 0, false, {}, crafted::storedStream({0, 0}, (most - 128) / 5)));
        QCOMPARE(all.code, refused);
        QVERIFY2(all.ms < refusedWithinMs, qPrintable(QStringLiteral("refused after %1 ms").arg(all.ms)));
    }

    void aPngOfASizeOrKindNoKvmSendsIsRefused()
    {
        QCOMPARE(decoded(crafted::pngOf(4096, 1, 8, 0, false, {}, zlibOfZeros(4097))).width, 4096);
        QCOMPARE(decoded(crafted::pngOf(4097, 1, 8, 0, false, {}, zlibOfZeros(4098))).code, refused);
        QCOMPARE(decoded(crafted::pngOf(1, 2305, 8, 0, false, {}, zlibOfZeros(std::size_t{2} * 2305))).code, refused);
        QCOMPARE(decoded(crafted::pngOf(1, 1, 8, 1, false, {}, zlibOfZeros(2))).code, refused); // no colour type 1
        QCOMPARE(decoded(crafted::pngOf(1, 1, 3, 0, false, {}, zlibOfZeros(2))).code, refused); // no depth of 3
        QCOMPARE(decoded(crafted::pngOf(1, 1, 8, 0, true, {}, zlibOfZeros(2))).code, QString());
        Bytes wrongMethod = crafted::onePixelPng();
        wrongMethod[8 + 8 + 11] = 1; // its filter method (and its CRC, which FFmpeg does not read, left as it was)
        QCOMPARE(decoded(wrongMethod).code, refused);
    }

    void stillsOfEveryProducerAreDecodedAsBefore()
    {
        const auto picture = [](const Bytes& still, int width, int height, const char* what) {
            const Made made = decoded(still);
            QVERIFY2(!still.empty() && made.code.isEmpty() && made.width == width && made.height == height,
                     qPrintable(QStringLiteral("%1: %2").arg(QString::fromUtf8(what), made.code)));
        };
        // A KVM's and a server's JPEGs and PNGs as FFmpeg's encoders make them (the web's own pictures, a server's
        // cards), tools/make_testdata.ps1's: a card's 4:2:0 and a KVM's 4:2:2, and a PNG in each way one holds a
        // picture.
        const std::filesystem::path data(QKVM_TESTDATA);
        for (const char* name :
             {"desktop-preview-480/001.jpg", "desktop-preview-480/002.jpg", "desktop-preview-640-422/001.jpg"}) {
            const Bytes still = fileOf(data / name);
            const bool wide = std::string_view(name).find("640") != std::string_view::npos;
            picture(still, wide ? 640 : 480, wide ? 360 : 270, name);
        }
        for (const char* name :
             {"rgb", "rgb-16", "rgba-half", "palette", "grey", "grey-16", "grey-alpha", "black-white"}) {
            const std::string file = std::string("desktop-stills-png/") + name + ".png";
            picture(fileOf(data / file), 480, 270, file.c_str());
        }
        // As libjpeg makes them (ustreamer's and kvmd's own, Pillow's: Qt's writer is libjpeg-turbo): at a card's size
        // and the largest, baseline, its coding optimised, and progressive (libjpeg's own script: ten scans of a
        // colour picture, six of a grey one); without Huffman tables, as a USB capture's MJPEG comes; and with zeros
        // after its end, as a capture's buffer may hold.
        for (const auto& [width, height] : {std::pair{640, 360}, std::pair{4096, 2304}}) {
            const QImage screen = aScreen(width, height, QImage::Format_RGB888);
            picture(written(screen, "jpeg"), width, height, "baseline");
            picture(written(screen, "jpeg", 90, true), width, height, "optimised");
            const Bytes progressive = written(screen, "jpeg", 90, false, true);
            QCOMPARE(scansOf(progressive), 10);
            picture(progressive, width, height, "progressive");
            const Bytes grey = written(screen.convertToFormat(QImage::Format_Grayscale8), "jpeg", 75, true, true);
            QCOMPARE(scansOf(grey), 6);
            picture(grey, width, height, "progressive, grey");
            picture(withoutHuffmanTables(written(screen, "jpeg")), width, height, "no Huffman tables");
            picture(concatenated({written(screen, "jpeg"), Bytes(4096, 0)}), width, height, "zeros after");
        }
        // As libpng makes them (Qt's writer): at a card's size in each kind, and at the largest a grey screen and the
        // most a packet's PNG inflates to (16 bits of four channels, smooth: 532 KB to 75.5 MB).
        const QImage card = aScreen(640, 360, QImage::Format_RGB888);
        for (const QImage::Format format :
             {QImage::Format_RGB888, QImage::Format_ARGB32, QImage::Format_Grayscale8, QImage::Format_Grayscale16,
              QImage::Format_Indexed8, QImage::Format_RGBA64}) {
            picture(written(card.convertToFormat(format), "png"), 640, 360, "Qt's PNG");
        }
        const Bytes greyPng = written(aScreen(4096, 2304, QImage::Format_Grayscale8), "png");
        QVERIFY(greyPng.size() <= most);
        picture(greyPng, 4096, 2304, "Qt's PNG, grey, the largest");
        QImage deep(4096, 2304, QImage::Format_RGBA64);
        for (int y = 0; y < deep.height(); ++y) {
            auto* line = reinterpret_cast<QRgba64*>(deep.scanLine(y));
            for (int x = 0; x < deep.width(); ++x) {
                line[x] = QRgba64::fromRgba64(static_cast<std::uint16_t>(x * 16), static_cast<std::uint16_t>(y * 28),
                                              static_cast<std::uint16_t>((x + y) * 8), 0xFFFF);
            }
        }
        const Bytes deepest = written(deep, "png");
        QVERIFY(deepest.size() <= most);
        picture(deepest, 4096, 2304, "Qt's PNG, 16 bits of four channels, the largest");
        // A JetKVM's PNG of no signal as a qKVM server sends it (jetkvm.py, _dark_pixel: one dark pixel, Python's
        // zlib), byte for byte.
        const Bytes darkPixel{0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A, 0x00, 0x00, 0x00, 0x0D, 0x49, 0x48,
                              0x44, 0x52, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x08, 0x02, 0x00, 0x00,
                              0x00, 0x90, 0x77, 0x53, 0xDE, 0x00, 0x00, 0x00, 0x0C, 0x49, 0x44, 0x41, 0x54, 0x78,
                              0x9C, 0x63, 0x10, 0x93, 0x90, 0x05, 0x00, 0x00, 0x93, 0x00, 0x4C, 0xB3, 0xD2, 0xD0,
                              0x1B, 0x00, 0x00, 0x00, 0x00, 0x49, 0x45, 0x4E, 0x44, 0xAE, 0x42, 0x60, 0x82};
        picture(darkPixel, 1, 1, "a JetKVM's no signal");
    }

    void aProgressiveJpegsDecoderIsLetGoOfWithIt()
    {
#if defined(__SANITIZE_ADDRESS__)
        QSKIP("The address sanitizer keeps what is freed for a while: what is committed says nothing there.");
#else
        // The coefficients of every block of a progressive picture of the largest size (one grey component: some
        // 19 MB) are not kept by the stream's decoder until its next JPEG.
        auto decoder = qkvm::engine::makeSoftwareDecoder(Codec::Still);
        QVERIFY(decoder.ok());
        QCOMPARE(decoded(*decoder.value(), crafted::baselineJpeg(4096, 2304, most, 1)).width, 4096);
        const double before = privateMb();
        QCOMPARE(decoded(*decoder.value(), crafted::progressiveJpeg(4096, 2304, most, 16)).width, 4096);
        const double after = privateMb();
        QVERIFY2(after - before < 8, qPrintable(QStringLiteral("%1 MB more kept").arg(after - before)));
        // And the next JPEG is decoded by a decoder made anew.
        QCOMPARE(decoded(*decoder.value(), crafted::baselineJpeg(4096, 2304, most, 1)).width, 4096);
#endif
    }
};

QTEST_GUILESS_MAIN(TestStills)
#include "test_stills.moc"
