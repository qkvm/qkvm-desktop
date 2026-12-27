#include "../fuzz/fuzz_kvmd.h"

#include <QByteArray>
#include <QTest>

#include <cstdint>
#include <span>

// The very sources fuzz_kvmd is built of (qkvm_answer_readers, core/CMakeLists.txt), linked here in every preset with
// nothing else of this program: a reader that begins to use another source does not link until the list has it. And
// what a KVM answers, whole and cut short at every byte, read through that target's own harness, which holds each read
// to its promises. The fuzz target itself runs only in the fuzz preset.
class TestKvmdFuzz : public QObject {
    Q_OBJECT

private slots:
    void whatAKvmAnswersIsReadWhole_data()
    {
        QTest::addColumn<QByteArray>("answer");
        QTest::newRow("nothing") << QByteArray();
        QTest::newRow("what it is") << QByteArray(
            R"({"ok":true,"result":{"meta":{"server":{"host":"kvm.example"}},"system":{"kvmd":)"
            R"({"version":"4.20"},"streamer":{"app":"ustreamer","version":"6.12"}},"hw":{"platform":)"
            R"({"base":"A board of tests","type":"rpi"},"health":{"temp":{"cpu":41.5}}}}})");
        QTest::newRow("its streamer") << QByteArray(
            R"({"ok":true,"result":{"streamer":{"source":{"online":true,"captured_fps":30,)"
            R"("resolution":{"width":1920,"height":1080}},"encoder":{"quality":80}}}})");
        QTest::newRow("a refusal") << QByteArray(
            R"({"ok":false,"result":{"error":"UnauthorizedError","error_msg":"Unauthorized"}})");
    }
    void whatAKvmAnswersIsReadWhole()
    {
        QFETCH(QByteArray, answer);
        for (const char status : {'\0', '\1', '\x7f'}) {
            for (qsizetype length = 0; length <= answer.size(); ++length) {
                const QByteArray input = status + answer.first(length);
                // (A promise that is broken ends this program with its words.)
                qkvm::fuzz::readKvmd(
                    {reinterpret_cast<const std::uint8_t*>(input.constData()), static_cast<std::size_t>(input.size())});
            }
        }
    }
};

QTEST_GUILESS_MAIN(TestKvmdFuzz)

#include "test_kvmd_fuzz.moc"
