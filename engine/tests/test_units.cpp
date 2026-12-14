#include <cstddef>
#include <initializer_list>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include <QTest>

#include <qkvm/base/h264.h>

#include "decoder.h"

using qkvm::engine::Codec;
using qkvm::engine::Decoder;

namespace {

// A packet of H.264 as a KVM's line hands it over: `first`, then `count` access unit delimiters, each behind a start
// code of three bytes (units of two bytes a decoder takes and makes nothing of), and FFmpeg's padding of zeros behind
// it. `bytes`: the packet's own length.
struct Packet {
    std::vector<std::byte> padded;
    std::size_t bytes = 0;
};

Packet packetOf(std::initializer_list<int> first, std::size_t count)
{
    Packet made;
    for (const int byte : first) {
        made.padded.push_back(static_cast<std::byte>(byte));
    }
    for (std::size_t one = 0; one < count; ++one) {
        for (const int byte : {0, 0, 1, 0x09, 0xF0}) {
            made.padded.push_back(static_cast<std::byte>(byte));
        }
    }
    made.bytes = made.padded.size();
    made.padded.resize(made.bytes + AV_INPUT_BUFFER_PADDING_SIZE, std::byte{0});
    return made;
}

// What a decoder made of it: the code of its failure, or "" where it gave a picture or wants more.
std::string codeOf(Decoder& decoder, Packet packet)
{
    const qkvm::base::Result<qkvm::engine::Picture> made = decoder.decode(packet.padded, packet.bytes, 0);
    return made ? std::string() : made.error().code;
}

// How a key frame begins as a JetKVM's connection hands one over (a start code of four bytes and its SPS): a Baseline
// SPS of a picture of 320 by 240, one this program shows.
const std::initializer_list<int> keyFrameBegins{0, 0, 0, 1, 0x67, 0x42, 0xC0, 0x1E, 0xDA, 0x05, 0x07, 0xE4};

} // namespace

// How many units of H.264 one packet is read as having at the most (base/h264.h, mostUnits), and a picture of more
// refused before a decoder is handed it, as every picture the gate refuses (the outside security review of 0.3.0, 9-F4:
// a packet of 4 MiB of units of one byte was read as about a million of them, a span each).
class TestUnits : public QObject {
    Q_OBJECT

private slots:
    void initTestCase() { qkvm::engine::quietFfmpeg(); }

    void aPacketIsReadAsItsUnitsUpToTheMostAndAsNoneBeyond()
    {
        constexpr std::size_t most = qkvm::base::h264::mostUnits;
        const Packet atTheMost = packetOf({}, most);
        const auto read = qkvm::base::h264::units(std::span<const std::byte>(atTheMost.padded).first(atTheMost.bytes));
        QVERIFY(read.has_value());
        QCOMPARE(read ? read->size() : std::size_t{0}, most);
        const Packet oneMore = packetOf({}, most + 1);
        QVERIFY(!qkvm::base::h264::units(std::span<const std::byte>(oneMore.padded).first(oneMore.bytes)).has_value());
    }

    void aPictureOfMoreUnitsThanAnyHasIsRefusedByTheGate()
    {
        // A stream's picture: as many as the most go to the decoder (which makes nothing of them), one more is refused.
        constexpr std::size_t most = qkvm::base::h264::mostUnits;
        auto decoder = qkvm::engine::makeSoftwareDecoder(Codec::H264);
        QVERIFY(decoder.ok());
        QVERIFY(codeOf(*decoder.value(), packetOf({}, most)) != qkvm::engine::refusedByTheGate);
        QCOMPARE(codeOf(*decoder.value(), packetOf({}, most + 1)), std::string(qkvm::engine::refusedByTheGate));
        // A key frame as a still: as many as the most are read for its size (which they do not say: no slice), one
        // more is refused before.
        auto stills = qkvm::engine::makeSoftwareDecoder(Codec::KeyFrameStill);
        QVERIFY(stills.ok());
        QCOMPARE(codeOf(*stills.value(), packetOf(keyFrameBegins, most - 1)), std::string("too_large"));
        QCOMPARE(codeOf(*stills.value(), packetOf(keyFrameBegins, most)), std::string(qkvm::engine::refusedByTheGate));
    }
};

QTEST_GUILESS_MAIN(TestUnits)
#include "test_units.moc"
