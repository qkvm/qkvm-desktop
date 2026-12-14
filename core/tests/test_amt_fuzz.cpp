#include "../../bmc/tests/chance.h"
#include "../fuzz/fuzz_amt.h"

#include <QByteArray>
#include <QList>
#include <QString>
#include <QTest>

#include <cstdint>
#include <span>

// What an Intel AMT engine could answer over WS-Management, made by chance and the same at every run: answers as an
// engine writes them (a listing's page of instances, a Get's instance, a fault), with what the chance adds (a status,
// a kind, a PlatformGUID of every shape: its own, of too few digits, said twice or as a record, with blanks or a sign
// that prints nothing inside, cut short after hundreds of blanks; texts and namespaces too long, too deep, too many
// attributes); and what a 401 says (Digest challenges of any fields, too many, too long). Then damaged (a byte changed,
// bytes left out or added, cut short). Every one is read by the fuzz target's own harness (fuzz/fuzz_amt.h), which
// holds each read to its promises and to its time (L7). The fuzz target itself runs only in the fuzz preset.
using qkvm::bmc::tests::Chance;
namespace fuzz = qkvm::fuzz;

namespace {

QByteArray someText(Chance& chance, int many)
{
    QByteArray text;
    for (int at = 0; at < many; ++at) {
        text.append(static_cast<char>(chance.between(0x20, 0x7e)));
    }
    return text;
}

QByteArray someHex(Chance& chance, int many, int digits = 16)
{
    QByteArray text;
    for (int at = 0; at < many; ++at) {
        text.append("0123456789ABCDEF"[chance.below(digits)]);
    }
    return text;
}

// Escaped as a text of XML.
QByteArray escaped(const QByteArray& text)
{
    QByteArray made = text;
    made.replace('&', "&amp;").replace('<', "&lt;").replace('>', "&gt;");
    return made;
}

QByteArray guidOf(Chance& chance)
{
    switch (chance.below(9)) {
    case 0:
        return someHex(chance, 32, 3); // (too few different digits: none)
    case 1:
        return QByteArray(32, '0');
    case 2:
        return someHex(chance, 16) + QString(QChar(0x200b)).toUtf8() + someHex(chance, 16);
    case 3:
        return someHex(chance, 32) + QByteArray(chance.between(900, 1200), ' ') + someText(chance, 8);
    case 4:
        return "  " + someHex(chance, 32) + "\n ";
    case 5:
        return someHex(chance, 31);
    case 6:
        return escaped(someText(chance, chance.below(60)));
    default:
        return someHex(chance, 32);
    }
}

QByteArray property(Chance& chance, const QByteArray& name, const QByteArray& text)
{
    if (chance.oneIn(12)) {
        return "<g:" + name + "><g:Value>" + text + "</g:Value></g:" + name + ">";
    }
    const QByteArray one = "<g:" + name + ">" + text + "</g:" + name + ">";
    return chance.oneIn(12) ? one + one : one;
}

QByteArray instance(Chance& chance)
{
    QByteArray made = "<g:CIM_ComputerSystemPackage xmlns:g=\"http://schemas.dmtf.org/wbem/wscim/1/cim-schema/2/"
                      "CIM_ComputerSystemPackage\">";
    const int others = chance.oneIn(20) ? chance.between(250, 320) : chance.below(4);
    const bool late = chance.oneIn(3);
    if (!late) {
        made += property(chance, "PlatformGUID", guidOf(chance));
    }
    for (int at = 0; at < others; ++at) {
        made += property(chance, "Other", QByteArray::number(at));
    }
    if (late || chance.oneIn(20)) {
        made += property(chance, "PlatformGUID", guidOf(chance));
    }
    return made + "</g:CIM_ComputerSystemPackage>";
}

QByteArray bodyOf(Chance& chance)
{
    switch (chance.below(5)) {
    case 0:
    case 1: {
        QByteArray items;
        for (int many = chance.between(0, 3); many > 0; --many) {
            items += instance(chance);
        }
        return "<e:PullResponse><e:Items>" + items + "</e:Items>" +
               (chance.oneIn(2) ? QByteArray("<e:EndOfSequence/>")
                                : "<e:EnumerationContext>" + someHex(chance, 8) + "</e:EnumerationContext>") +
               "</e:PullResponse>";
    }
    case 2:
        return "<e:EnumerateResponse><e:EnumerationContext>" + escaped(someText(chance, chance.below(40))) +
               "</e:EnumerationContext></e:EnumerateResponse>";
    case 3:
        return "<a:Fault><a:Code><a:Value>a:Sender</a:Value><a:Subcode><a:Value>b:" +
               escaped(someText(chance, chance.below(90))) + "</a:Value></a:Subcode></a:Code><a:Reason><a:Text>" +
               escaped(someText(chance, chance.below(400))) + "</a:Text></a:Reason></a:Fault>";
    default: {
        // (Deep, wide, long, or of many attributes: past what is read, now and then.)
        const int deep = chance.oneIn(4) ? chance.between(28, 40) : chance.below(5);
        const QByteArray space = chance.oneIn(4) ? someHex(chance, chance.between(240, 270)) : QByteArray("x");
        QByteArray made = "<x:d xmlns:x=\"urn:" + space + "\">";
        made += QByteArray("<x:d>").repeated(deep);
        made += QByteArray("<x:e/>").repeated(chance.oneIn(6) ? chance.between(16000, 16500) : chance.below(10));
        made += escaped(someText(chance, chance.oneIn(3) ? chance.between(500, 1100) : chance.below(30)));
        if (chance.oneIn(5)) {
            QByteArray attributes;
            for (int at = chance.between(60, 70); at > 0; --at) {
                attributes += " x:a" + QByteArray::number(at) + "=\"1\"";
            }
            made += "<x:f" + attributes + "/>";
        }
        made += QByteArray("</x:d>").repeated(deep);
        return made + "</x:d>";
    }
    }
}

QByteArray answerOf(Chance& chance)
{
    return QByteArray("<?xml version=\"1.0\" encoding=\"UTF-8\"?><a:Envelope "
                      "xmlns:a=\"http://www.w3.org/2003/05/soap-envelope\" "
                      "xmlns:b=\"http://schemas.xmlsoap.org/ws/2004/08/addressing\" "
                      "xmlns:e=\"http://schemas.xmlsoap.org/ws/2004/09/enumeration\"><a:Header><b:Action>") +
           escaped(someText(chance, chance.below(20))) + "</b:Action></a:Header><a:Body>" + bodyOf(chance) +
           "</a:Body></a:Envelope>";
}

QByteArray challengeOf(Chance& chance)
{
    QList<QByteArray> fields;
    const auto quoted = [&chance](const QByteArray& name, const QByteArray& value) {
        return name + (chance.oneIn(10) ? "=" + value : "=\"" + value + "\"");
    };
    fields << quoted("realm", chance.oneIn(5) ? someText(chance, chance.below(80)).replace('"', 'q')
                                              : "Digest:" + someHex(chance, 32));
    fields << quoted("nonce", chance.oneIn(8) ? someText(chance, chance.between(0, 1100)).replace('"', 'q')
                                              : someHex(chance, 32));
    if (!chance.oneIn(6)) {
        fields << quoted("qop", chance.oneIn(6) ? QByteArray("auth-int") : QByteArray("auth"));
    }
    if (chance.oneIn(3)) {
        const char* algorithms[] = {"MD5", "MD5-sess", "SHA-256", "SHA-256-sess", "SHA-512", ""};
        fields << QByteArray("algorithm=") + algorithms[chance.below(6)];
    }
    if (chance.oneIn(3)) {
        fields << quoted("stale", chance.oneIn(2) ? QByteArray("true") : QByteArray("false"));
    }
    if (chance.oneIn(4)) {
        fields << quoted("opaque", someText(chance, chance.below(40)).replace('"', 'q').replace('\\', 'b'));
    }
    for (int more = chance.oneIn(8) ? chance.between(25, 60) : 0; more > 0; --more) {
        fields << "f" + QByteArray::number(more) + "=" + someHex(chance, 4);
    }
    if (chance.oneIn(10)) {
        fields << someHex(chance, chance.between(60, 70)) + "=1";
    }
    QByteArray said = (chance.oneIn(10) ? QByteArray("Basic realm=\"x\", ") : QByteArray()) + "Digest " +
                      fields.join(chance.oneIn(8) ? "," : ", ");
    if (chance.oneIn(40)) {
        said = said.repeated(chance.between(40, 300)); // (past 16 KiB, mostly)
    }
    return said;
}

void damage(Chance& chance, QByteArray& bytes)
{
    if (bytes.isEmpty()) {
        return;
    }
    const auto at = static_cast<qsizetype>(chance.below(static_cast<int>(bytes.size())));
    switch (chance.below(4)) {
    case 0:
        bytes[at] = static_cast<char>(chance.below(256));
        break;
    case 1:
        bytes.remove(at, 1);
        break;
    case 2:
        bytes.insert(at, someText(chance, chance.between(1, 20)));
        break;
    default:
        bytes.truncate(at);
        break;
    }
}

fuzz::AmtRead readOf(std::uint8_t status, std::uint8_t kind, const QByteArray& said)
{
    QByteArray input;
    input.append(static_cast<char>(status)).append(static_cast<char>(kind)).append(said);
    return fuzz::readAmt(
        std::span(reinterpret_cast<const std::uint8_t*>(input.constData()), static_cast<std::size_t>(input.size())));
}

} // namespace

class TestAmtFuzz : public QObject {
    Q_OBJECT

private slots:
    void answersAndChallengesByChance()
    {
        Chance chance(0x5EED'A111'0007);
        int soap = 0;
        int numbered = 0;
        int challenges = 0;
        constexpr int rounds = 6000;
        for (int round = 0; round < rounds; ++round) {
            const bool asAChallenge = chance.oneIn(3);
            QByteArray said = asAChallenge ? challengeOf(chance) : answerOf(chance);
            if (chance.oneIn(3)) {
                damage(chance, said);
            }
            // (Status 200 and SOAP's kind most often, else any of each.)
            const auto status = static_cast<std::uint8_t>(chance.oneIn(3) ? chance.below(16) : 0);
            const auto kind = static_cast<std::uint8_t>(chance.oneIn(4) ? chance.below(5) : 0);
            const fuzz::AmtRead came = readOf(status, kind, said);
            soap += came.soap ? 1 : 0;
            numbered += came.numbered ? 1 : 0;
            challenges += came.challenge ? 1 : 0;
        }
        // (Each end is reached often: the chance is not all refusals.)
        QVERIFY2(soap > rounds / 6, qPrintable(QString::number(soap)));
        QVERIFY2(numbered > rounds / 100, qPrintable(QString::number(numbered)));
        QVERIFY2(challenges > rounds / 20, qPrintable(QString::number(challenges)));
    }

    // L7: what made the challenge reader weigh each field against every other (M2), a header of tens of thousands of
    // fields, and the longest answer that is read, each read by the harness within its time (it holds every read to
    // it); one byte past that answer is not read, and an engine's own challenge and page are taken.
    void theLongestOfEachIsReadWithinItsTime()
    {
        QByteArray fields = "Digest realm=\"Digest:A1B2C3D4E5F60718293A4B5C6D7E8F90\", nonce=\"0a1b\", qop=\"auth\"";
        const qsizetype engines = fields.size();
        for (int at = 0; at < 30'000; ++at) {
            fields += ", f" + QByteArray::number(at) + "=1";
        }
        QVERIFY(!readOf(5, 4, fields).challenge);
        QVERIFY(!readOf(5, 4, fields.first(qsizetype{16} * 1024)).challenge);
        QVERIFY(readOf(5, 4, fields.first(engines)).challenge);
        QByteArray page = "<?xml version=\"1.0\" encoding=\"UTF-8\"?><a:Envelope "
                          "xmlns:a=\"http://www.w3.org/2003/05/soap-envelope\" "
                          "xmlns:e=\"http://schemas.xmlsoap.org/ws/2004/09/enumeration\" xmlns:g=\"urn:g\"><a:Body>"
                          "<e:PullResponse><e:Items><g:CIM_ComputerSystemPackage><g:PlatformGUID>"
                          "3C4A5B6C7D8E4F60A1B2C3D4E5F60718</g:PlatformGUID></g:CIM_ComputerSystemPackage>";
        const QByteArray end = "</e:Items></e:PullResponse></a:Body></a:Envelope>";
        const QByteArray other = "<g:Other>" + QByteArray(500, 'x') + "</g:Other>";
        while (page.size() + other.size() + end.size() <= qkvm::core::amt::mostAnswerBytes) {
            page += other;
        }
        page += QByteArray(qkvm::core::amt::mostAnswerBytes - page.size() - end.size(), ' ');
        QCOMPARE(page.size() + end.size(), qkvm::core::amt::mostAnswerBytes);
        const fuzz::AmtRead longest = readOf(0, 0, page + end);
        QVERIFY(longest.soap);
        QVERIFY(longest.numbered);
        QVERIFY(!readOf(0, 0, page + " " + end).soap);
    }

    // L7: what the harness found first: a fault's words cut at their length right after a blank kept that blank at
    // their end (the subcode at 64 signs, the reason at 200).
    void aTextCutAtItsLengthEndsInNoBlank()
    {
        const QByteArray fault = "<?xml version=\"1.0\" encoding=\"UTF-8\"?><a:Envelope "
                                 "xmlns:a=\"http://www.w3.org/2003/05/soap-envelope\"><a:Body><a:Fault><a:Code>"
                                 "<a:Value>a:Sender</a:Value><a:Subcode><a:Value>b:" +
                                 QByteArray(63, 'x') + " y</a:Value></a:Subcode></a:Code><a:Reason><a:Text>" +
                                 QByteArray(199, 'x') + " y</a:Text></a:Reason></a:Fault></a:Body></a:Envelope>";
        const qkvm::base::Result<qkvm::core::amt::Soap> read =
            qkvm::core::amt::soapOf(500, QByteArrayView(qkvm::core::amt::soapKind), fault);
        QVERIFY(read.ok());
        QCOMPARE(read.value().subcode, QString(63, u'x'));
        QCOMPARE(read.value().reason, QString(199, u'x'));
        QVERIFY(readOf(12, 0, fault).soap); // (500, and held to the harness's promises)
    }

    // 030c-1-F12: a sign past the first 65,536 (two halves in a QString) in a fault's words is kept, whole; and a text
    // cut at its length is not cut between its halves: the sign goes where it does not fit whole.
    void aSignPastTheFirstPlaneIsKeptWhole()
    {
        constexpr char32_t beyond = 0x20BB7;
        const QByteArray sign = QString::fromUcs4(&beyond, 1).toUtf8();
        const QByteArray fault = "<?xml version=\"1.0\" encoding=\"UTF-8\"?><a:Envelope "
                                 "xmlns:a=\"http://www.w3.org/2003/05/soap-envelope\"><a:Body><a:Fault><a:Code>"
                                 "<a:Value>a:Sender</a:Value><a:Subcode><a:Value>b:x" +
                                 sign + "</a:Value></a:Subcode></a:Code><a:Reason><a:Text>" + QByteArray(199, 'x') +
                                 sign + "</a:Text></a:Reason></a:Fault></a:Body></a:Envelope>";
        const qkvm::base::Result<qkvm::core::amt::Soap> read =
            qkvm::core::amt::soapOf(500, QByteArrayView(qkvm::core::amt::soapKind), fault);
        QVERIFY(read.ok());
        const QString kept = QString(u'x') + QString::fromUcs4(&beyond, 1);
        QCOMPARE(read.value().subcode, kept);
        QCOMPARE(read.value().reason, QString(199, u'x'));
        QVERIFY(readOf(12, 0, fault).soap); // (held to the harness's promises, which read such a sign as one)
    }

    // 030c-1-F14: XML's white space around the declaration's "=" (a tab, a line's end) is read past: the encoding it
    // names is the one judged, UTF-8 taken and another refused.
    void anEncodingNamedWithWhiteSpaceIsRead()
    {
        const QByteArray tab(1, '\x09');
        const QByteArray lineEnd = QByteArray(1, '\x0D') + QByteArray(1, '\x0A');
        const QByteArray rest = "?><a:Envelope xmlns:a=\"http://www.w3.org/2003/05/soap-envelope\"><a:Body><a:Fault>"
                                "<a:Code><a:Value>a:Sender</a:Value></a:Code><a:Reason><a:Text>x</a:Text></a:Reason>"
                                "</a:Fault></a:Body></a:Envelope>";
        for (const QByteArray& around : {tab, lineEnd, QByteArray(tab + lineEnd + " ")}) {
            const QByteArray said = "<?xml version=\"1.0\" encoding" + around + "=" + around + "\"UTF-8\"" + rest;
            const qkvm::base::Result<qkvm::core::amt::Soap> read =
                qkvm::core::amt::soapOf(500, QByteArrayView(qkvm::core::amt::soapKind), said);
            QVERIFY2(read.ok(), read.ok() ? "" : read.error().message.c_str());
            QCOMPARE(read.value().reason, QString(u'x'));
            const QByteArray other = "<?xml version=\"1.0\" encoding" + around + "=" + around + "\"ISO-8859-1\"" + rest;
            QVERIFY(!qkvm::core::amt::soapOf(500, QByteArrayView(qkvm::core::amt::soapKind), other).ok());
        }
    }
};

QTEST_GUILESS_MAIN(TestAmtFuzz)
#include "test_amt_fuzz.moc"
