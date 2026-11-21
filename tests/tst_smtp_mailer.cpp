// Tests for SmtpMailer against an in-process fake SMTP server (plain TCP, security = None).
// The mailer runs in QtConcurrent::run (as the app will use it) while the server lives in the
// test thread and answers from the event loop that QTRY_* spins.

#include "smtp_mailer.h"

#include <QElapsedTimer>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryFile>
#include <QtConcurrent>
#include <QtTest>

namespace {

bool isAscii(const QByteArray &bytes)
{
    return std::all_of(bytes.begin(), bytes.end(), [](char c) { return uchar(c) < 0x80; });
}

struct ServerConfig {
    QByteArray authMechs = "PLAIN LOGIN";
    bool failAuth = false;
    bool rejectRcpt = false;
    bool silent = false;        // never send the greeting
    qint64 sizeLimit = 0;       // advertise SIZE when > 0
};

class FakeSmtpServer : public QObject {
public:
    explicit FakeSmtpServer(ServerConfig config) : m_config(config)
    {
        QVERIFY(m_server.listen(QHostAddress::LocalHost));
        connect(&m_server, &QTcpServer::newConnection, this, [this] {
            m_client = m_server.nextPendingConnection();
            connect(m_client, &QTcpSocket::readyRead, this, [this] { onReadyRead(); });
            if (!m_config.silent) {
                reply("220 fake.test ESMTP ready");
            }
        });
    }

    quint16 port() const { return m_server.serverPort(); }

    QList<QByteArray> commands;    // client command lines (DATA content excluded)
    QByteArray rawData;            // DATA as received (dot-stuffed), without the final ".\r\n"
    QByteArray message;            // DATA after removing the dot-stuffing
    QByteArray authMechanism;
    QByteArray authUser;
    QByteArray authPassword;
    bool quitReceived = false;

private:
    void reply(const QByteArray &line) { m_client->write(line + "\r\n"); }

    void onReadyRead()
    {
        m_buffer += m_client->readAll();
        qsizetype start = 0;
        for (;;) {
            const qsizetype eol = m_buffer.indexOf("\r\n", start);
            if (eol < 0) {
                break;
            }
            const QByteArray line = m_buffer.mid(start, eol - start);
            start = eol + 2;
            handleLine(line);
        }
        m_buffer.remove(0, start);
    }

    void handleLine(const QByteArray &line)
    {
        if (m_state == Data) {
            if (line == ".") {
                m_state = Command;
                reply("250 2.0.0 OK queued as 12345");
                return;
            }
            rawData += line + "\r\n";
            message += (line.startsWith('.') ? line.mid(1) : line) + "\r\n";
            return;
        }
        if (m_state == AuthLoginUser) {
            authUser = QByteArray::fromBase64(line);
            m_state = AuthLoginPassword;
            reply("334 UGFzc3dvcmQ6");
            return;
        }
        if (m_state == AuthLoginPassword) {
            authPassword = QByteArray::fromBase64(line);
            m_state = Command;
            finishAuth();
            return;
        }
        commands << line;
        const QByteArray upper = line.toUpper();
        if (upper.startsWith("EHLO")) {
            QByteArrayList caps{"250-fake.test greets you"};
            if (!m_config.authMechs.isEmpty()) {
                caps << "250-AUTH " + m_config.authMechs;
            }
            if (m_config.sizeLimit > 0) {
                caps << "250-SIZE " + QByteArray::number(m_config.sizeLimit);
            }
            caps << "250 8BITMIME";
            reply(caps.join("\r\n"));
        } else if (upper.startsWith("AUTH PLAIN ")) {
            authMechanism = "PLAIN";
            const QList<QByteArray> fields = QByteArray::fromBase64(line.mid(11)).split('\0');
            authUser = fields.value(1);
            authPassword = fields.value(2);
            finishAuth();
        } else if (upper == "AUTH LOGIN") {
            authMechanism = "LOGIN";
            m_state = AuthLoginUser;
            reply("334 VXNlcm5hbWU6");
        } else if (upper.startsWith("MAIL FROM:")) {
            reply("250 2.1.0 OK");
        } else if (upper.startsWith("RCPT TO:")) {
            reply(m_config.rejectRcpt ? "550 5.1.1 The email account that you tried to reach does not exist"
                                      : "250 2.1.5 OK");
        } else if (upper == "DATA") {
            m_state = Data;
            reply("354 Go ahead");
        } else if (upper == "QUIT") {
            quitReceived = true;
            reply("221 2.0.0 Bye");
            m_client->disconnectFromHost();
        } else {
            reply("502 5.5.1 Unrecognized command");
        }
    }

    void finishAuth()
    {
        if (m_config.failAuth) {
            reply("535-5.7.8 Username and Password not accepted. For more information, go to\r\n"
                  "535 5.7.8  https://support.google.com/mail/?p=BadCredentials");
        } else {
            reply("235 2.7.0 Accepted");
        }
    }

    enum State { Command, Data, AuthLoginUser, AuthLoginPassword };
    ServerConfig m_config;
    QTcpServer m_server;
    QTcpSocket *m_client = nullptr;
    QByteArray m_buffer;
    State m_state = Command;
};

struct SendResult {
    bool ok = false;
    QString error;
    qint64 lastSent = -1;
    qint64 lastTotal = -1;
    qint64 elapsedMs = 0;
};

SendResult sendAsync(const SmtpSettings &settings, const Mail &mail, const std::atomic<bool> *cancel = nullptr)
{
    auto result = std::make_shared<SendResult>();
    QElapsedTimer timer;
    timer.start();
    QFuture<void> future = QtConcurrent::run([=] {
        result->ok = SmtpMailer::send(settings, mail, &result->error,
                                      [result](qint64 sent, qint64 total) {
                                          result->lastSent = sent;
                                          result->lastTotal = total;
                                      },
                                      cancel);
    });
    [&] { QTRY_VERIFY_WITH_TIMEOUT(future.isFinished(), 60000); }();
    future.waitForFinished();
    result->elapsedMs = timer.elapsed();
    return *result;
}

SmtpSettings settingsFor(const FakeSmtpServer &server)
{
    SmtpSettings s;
    s.host = QStringLiteral("127.0.0.1");
    s.port = server.port();
    s.security = SmtpSettings::None;
    s.user = QStringLiteral("reader@example.com");
    s.password = QStringLiteral("app-pass word");
    s.from = QStringLiteral("reader@example.com");
    s.timeoutMs = 10000;
    return s;
}

// --- minimal MIME parsing for assertions ---

struct MimePart {
    QByteArray headers; // unfolded
    QByteArray content;
};

QByteArray unfold(QByteArray headers)
{
    return headers.replace("\r\n ", " ").replace("\r\n\t", " ");
}

QByteArray headerValue(const QByteArray &unfoldedHeaders, const QByteArray &name)
{
    for (const QByteArray &line : unfoldedHeaders.split('\n')) {
        if (line.toLower().startsWith(name.toLower() + ':')) {
            return line.mid(name.size() + 1).trimmed();
        }
    }
    return {};
}

QString decodeRfc2047(const QByteArray &value)
{
    static const QRegularExpression word(QStringLiteral("=\\?UTF-8\\?B\\?([^?]*)\\?="));
    if (!value.contains("=?")) {
        return QString::fromUtf8(value);
    }
    QByteArray bytes;
    auto it = word.globalMatch(QString::fromLatin1(value));
    while (it.hasNext()) {
        bytes += QByteArray::fromBase64(it.next().captured(1).toLatin1());
    }
    return QString::fromUtf8(bytes);
}

QString decodeRfc2231FileName(const QByteArray &disposition)
{
    static const QRegularExpression param(QStringLiteral("filename\\*(?:(\\d+)\\*)?=([^;\\s]+)"));
    QMap<int, QByteArray> pieces;
    auto it = param.globalMatch(QString::fromLatin1(disposition));
    while (it.hasNext()) {
        const auto m = it.next();
        pieces[m.captured(1).isEmpty() ? 0 : m.captured(1).toInt()] = m.captured(2).toLatin1();
    }
    QByteArray joined;
    for (const QByteArray &piece : std::as_const(pieces)) {
        joined += piece;
    }
    if (joined.startsWith("UTF-8''")) {
        joined = joined.mid(7);
    }
    return QString::fromUtf8(QByteArray::fromPercentEncoding(joined));
}

bool parseMessage(const QByteArray &message, QByteArray *topHeaders, QList<MimePart> *parts)
{
    const qsizetype split = message.indexOf("\r\n\r\n");
    if (split < 0) {
        return false;
    }
    *topHeaders = unfold(message.left(split + 2));
    const QByteArray body = message.mid(split + 4);
    static const QRegularExpression boundaryRe(QStringLiteral("boundary=\"([^\"]+)\""));
    const auto m = boundaryRe.match(QString::fromLatin1(headerValue(*topHeaders, "Content-Type")));
    if (!m.hasMatch()) {
        return false;
    }
    const QByteArray delimiter = "\r\n--" + m.captured(1).toLatin1();
    QByteArray rest = "\r\n" + body;
    qsizetype pos = rest.indexOf(delimiter);
    while (pos >= 0) {
        const qsizetype start = pos + delimiter.size();
        if (rest.mid(start, 2) == "--") {
            return rest.mid(start + 2) == "\r\n";
        }
        const qsizetype next = rest.indexOf(delimiter, start);
        if (next < 0) {
            return false;
        }
        const QByteArray partText = rest.mid(start + 2, next - start - 2); // skip CRLF after the boundary
        const qsizetype headerEnd = partText.indexOf("\r\n\r\n");
        if (headerEnd < 0) {
            return false;
        }
        parts->append(MimePart{unfold(partText.left(headerEnd + 2)), partText.mid(headerEnd + 4)});
        pos = next;
    }
    return false;
}

// Decodes base64 content while checking line lengths and CRLF line ends (the CRLF before the
// next boundary belongs to the delimiter, so the last line has none).
QByteArray decodeBase64Lines(QByteArray content, bool *wellFormed)
{
    *wellFormed = true;
    if (content.endsWith("\r\n")) {
        content.chop(2); // single (non-multipart) body: the message ends with CRLF
    }
    QByteArray joined;
    const QList<QByteArray> lines = content.split('\n');
    for (qsizetype i = 0; i < lines.size(); ++i) {
        QByteArray line = lines.at(i);
        const bool last = i + 1 == lines.size();
        if (!last) {
            if (!line.endsWith('\r')) {
                *wellFormed = false;
            }
            line.chop(1);
        }
        if (line.size() > 76 || (!last && line.size() != 76) || line.contains('\r')) {
            *wellFormed = false; // every line except the last is exactly 76 chars
        }
        joined += line;
    }
    return QByteArray::fromBase64(joined, QByteArray::AbortOnBase64DecodingErrors);
}

QByteArray randomBytes(qsizetype size, quint32 seed)
{
    QRandomGenerator generator(seed);
    QByteArray data(size, Qt::Uninitialized);
    generator.fillRange(reinterpret_cast<quint32 *>(data.data()), size / 4);
    for (qsizetype i = size / 4 * 4; i < size; ++i) {
        data[i] = char(generator.generate());
    }
    return data;
}

} // namespace

class SmtpMailerTest : public QObject {
    Q_OBJECT

private slots:
    void initTestCase() { qInfo() << "TLS backend:" << SmtpMailer::tlsBackendDescription(); }
    void headerEncoding();
    void kindleHelpers();
    void longCyrillicFileName();
    void authPlainDotStuffingAndStructure();
    void authLogin();
    void largeAttachmentsRoundTrip();
    void authFailure535();
    void recipientRejected550();
    void sizeLimit();
    void greetingTimeout();
    void cancel();
    void startTlsNotOffered();
    void implicitTlsAgainstPlainServer();
    void connectionRefused();
};

void SmtpMailerTest::headerEncoding()
{
    QCOMPARE(SmtpMailer::encodeHeaderText(QStringLiteral("Plain subject")), QByteArray("Plain subject"));
    const QString cyr = QStringLiteral("Война и мир — том первый, часть вторая (издание исправленное и дополненное)");
    const QByteArray encoded = SmtpMailer::encodeHeaderText(cyr);
    QVERIFY(isAscii(encoded));
    for (const QByteArray &line : encoded.split('\n')) {
        QVERIFY2(line.trimmed().size() <= 75, line.constData());
    }
    QCOMPARE(decodeRfc2047(unfold(encoded)), cyr);
    // Text that looks like an encoded-word is encoded too, so it survives literally.
    QCOMPARE(decodeRfc2047(SmtpMailer::encodeHeaderText(QStringLiteral("=?x?="))), QStringLiteral("=?x?="));
    QCOMPARE(SmtpMailer::mimeTypeForFileName(QStringLiteral("a.EPUB")), QStringLiteral("application/epub+zip"));
    QCOMPARE(SmtpMailer::mimeTypeForFileName(QStringLiteral("a.docx")),
             QStringLiteral("application/vnd.openxmlformats-officedocument.wordprocessingml.document"));
    QCOMPARE(SmtpMailer::mimeTypeForFileName(QStringLiteral("a.unknownext")), QStringLiteral("application/octet-stream"));
}

void SmtpMailerTest::kindleHelpers()
{
    const QStringList formats = kindleAcceptedFormats();
    for (const char *ext : {"epub", "pdf", "doc", "docx", "rtf", "txt", "html", "htm", "jpg", "jpeg", "png", "gif", "bmp"}) {
        QVERIFY2(formats.contains(QString::fromLatin1(ext)), ext);
    }
    for (const char *ext : {"mobi", "azw", "azw3", "fb2"}) {
        QVERIFY2(!formats.contains(QString::fromLatin1(ext)), ext);
    }
    QVERIFY(Kindle::isAcceptedFile(QStringLiteral("/x/Книга.EPUB")));
    QVERIFY(!Kindle::isAcceptedFile(QStringLiteral("/x/book.azw3")));

    QVERIFY(isKindleAddress(QStringLiteral("john_42@kindle.com")));
    QVERIFY(isKindleAddress(QStringLiteral(" John <John.Doe@Kindle.COM> ")));
    QVERIFY(isKindleAddress(QStringLiteral("x@free.kindle.com")));
    QVERIFY(isKindleAddress(QStringLiteral("x@kindle.cn")));
    QVERIFY(!isKindleAddress(QStringLiteral("x@gmail.com")));
    QVERIFY(!isKindleAddress(QStringLiteral("x@notkindle.com")));
    QVERIFY(!isKindleAddress(QStringLiteral("x@kindle.com.evil.org")));
    QVERIFY(!isKindleAddress(QStringLiteral("@kindle.com")));
    QVERIFY(!isKindleAddress(QString()));

    Mail pdf = Kindle::makeMail(QStringLiteral("me@kindle.com"), QStringLiteral("/tmp/Отчёт.pdf"), true);
    QCOMPARE(pdf.subject, QStringLiteral("convert"));
    QCOMPARE(pdf.attachments.size(), 1);
    QCOMPARE(pdf.attachments.first().mimeType, QStringLiteral("application/pdf"));
    QCOMPARE(pdf.attachments.first().fileName, QStringLiteral("Отчёт.pdf"));
    Mail epub = Kindle::makeMail(QStringLiteral("me@kindle.com"), QStringLiteral("/tmp/Книга.epub"), true);
    QCOMPARE(epub.subject, QStringLiteral("Книга")); // "convert" only applies to PDF
}

void SmtpMailerTest::longCyrillicFileName()
{
    const QString name = QStringLiteral("Лев Толстой - Война и мир. Том 1. Часть 1 (полное собрание сочинений).epub");
    SmtpSettings s;
    s.from = QStringLiteral("me@example.com");
    Mail mail;
    mail.to = QStringLiteral("me@kindle.com");
    mail.subject = QStringLiteral("Книга");
    mail.attachments << MailAttachment{name, {}, QByteArray("abc"), {}};
    QString error;
    const QByteArray message = SmtpMailer::buildMessage(s, mail, &error);
    QVERIFY2(!message.isEmpty(), qPrintable(error));
    QVERIFY(isAscii(message));
    for (const QByteArray &line : message.split('\n')) {
        QVERIFY2(line.size() <= 78, line.constData());
    }
    QByteArray top;
    QList<MimePart> parts;
    QVERIFY(parseMessage(message, &top, &parts));
    QCOMPARE(parts.size(), 2);
    const QByteArray disposition = headerValue(parts.at(1).headers, "Content-Disposition");
    QVERIFY(disposition.contains("filename*0*=UTF-8''"));
    QVERIFY(disposition.contains("filename*1*="));
    QCOMPARE(decodeRfc2231FileName(disposition), name);
    static const QRegularExpression quotedName(QStringLiteral("filename=\"([^\"]*)\""));
    QCOMPARE(decodeRfc2047(quotedName.match(QString::fromLatin1(disposition)).captured(1).toLatin1()), name);
}

void SmtpMailerTest::authPlainDotStuffingAndStructure()
{
    FakeSmtpServer server({});
    SmtpSettings s = settingsFor(server);
    Mail mail;
    mail.to = QStringLiteral("someone@kindle.com");
    mail.subject = QStringLiteral("Анна Каренина");
    mail.body = QStringLiteral("first line\n.leading dot\n..two dots\n.\nlast line");
    const QByteArray payload = randomBytes(1000, 7);
    mail.attachments << MailAttachment{QStringLiteral("Толстой - Анна Каренина.epub"), {}, payload, {}};

    const SendResult r = sendAsync(s, mail);
    QVERIFY2(r.ok, qPrintable(r.error));
    QTRY_VERIFY(server.quitReceived);

    QCOMPARE(server.authMechanism, QByteArray("PLAIN"));
    QCOMPARE(server.authUser, QByteArray("reader@example.com"));
    QCOMPARE(server.authPassword, QByteArray("app-pass word"));
    QVERIFY(server.commands.first().startsWith("EHLO ["));
    QVERIFY(server.commands.contains("MAIL FROM:<reader@example.com>"));
    QVERIFY(server.commands.contains("RCPT TO:<someone@kindle.com>"));
    QCOMPARE(server.commands.last(), QByteArray("QUIT"));

    // Dot-stuffing on the wire, transparent after unstuffing.
    QVERIFY(server.rawData.contains("\r\n..leading dot\r\n"));
    QVERIFY(server.rawData.contains("\r\n...two dots\r\n"));
    QVERIFY(server.rawData.contains("\r\n..\r\n"));
    QCOMPARE(r.lastSent, r.lastTotal);
    QCOMPARE(r.lastTotal, server.rawData.size() + 3);

    QByteArray top;
    QList<MimePart> parts;
    QVERIFY(parseMessage(server.message, &top, &parts));
    QCOMPARE(headerValue(top, "MIME-Version"), QByteArray("1.0"));
    QVERIFY(headerValue(top, "Content-Type").startsWith("multipart/mixed;"));
    QCOMPARE(headerValue(top, "From"), QByteArray("reader@example.com"));
    QCOMPARE(headerValue(top, "To"), QByteArray("someone@kindle.com"));
    QCOMPARE(decodeRfc2047(headerValue(top, "Subject")), mail.subject);
    QVERIFY(QRegularExpression(QStringLiteral("^<[0-9a-f-]{36}@example\\.com>$"))
                .match(QString::fromLatin1(headerValue(top, "Message-ID")))
                .hasMatch());
    QVERIFY2(QRegularExpression(QStringLiteral("^[A-Z][a-z]{2}, \\d{2} [A-Z][a-z]{2} \\d{4} \\d{2}:\\d{2}:\\d{2} [+-]\\d{4}$"))
                 .match(QString::fromLatin1(headerValue(top, "Date")))
                 .hasMatch(),
             headerValue(top, "Date").constData());

    QCOMPARE(parts.size(), 2);
    QCOMPARE(headerValue(parts.at(0).headers, "Content-Type"), QByteArray("text/plain; charset=UTF-8"));
    QCOMPARE(parts.at(0).content, QByteArray("first line\r\n.leading dot\r\n..two dots\r\n.\r\nlast line"));

    const MimePart &att = parts.at(1);
    QVERIFY(headerValue(att.headers, "Content-Type").startsWith("application/epub+zip;"));
    QCOMPARE(headerValue(att.headers, "Content-Transfer-Encoding"), QByteArray("base64"));
    const QByteArray disposition = headerValue(att.headers, "Content-Disposition");
    QVERIFY(disposition.startsWith("attachment;"));
    QCOMPARE(decodeRfc2231FileName(disposition), QStringLiteral("Толстой - Анна Каренина.epub"));
    bool wellFormed = false;
    QCOMPARE(decodeBase64Lines(att.content, &wellFormed), payload);
    QVERIFY(wellFormed);
}

void SmtpMailerTest::authLogin()
{
    ServerConfig config;
    config.authMechs = "LOGIN XOAUTH2";
    FakeSmtpServer server(config);
    Mail mail;
    mail.to = QStringLiteral("a@kindle.com; b@example.org");
    mail.subject = QStringLiteral("hello");
    mail.body = QStringLiteral("Привет"); // non-ASCII body → base64 text part
    const SendResult r = sendAsync(settingsFor(server), mail);
    QVERIFY2(r.ok, qPrintable(r.error));
    QCOMPARE(server.authMechanism, QByteArray("LOGIN"));
    QCOMPARE(server.authUser, QByteArray("reader@example.com"));
    QCOMPARE(server.authPassword, QByteArray("app-pass word"));
    QVERIFY(server.commands.contains("RCPT TO:<a@kindle.com>"));
    QVERIFY(server.commands.contains("RCPT TO:<b@example.org>"));
    const qsizetype split = server.message.indexOf("\r\n\r\n");
    const QByteArray headers = unfold(server.message.left(split + 2));
    QCOMPARE(headerValue(headers, "Content-Type"), QByteArray("text/plain; charset=UTF-8"));
    QCOMPARE(headerValue(headers, "Subject"), QByteArray("hello"));
    bool wellFormed = false;
    QCOMPARE(QString::fromUtf8(decodeBase64Lines(server.message.mid(split + 4), &wellFormed)), mail.body);
}

void SmtpMailerTest::largeAttachmentsRoundTrip()
{
    FakeSmtpServer server({});
    const QByteArray big = randomBytes(3 * 1024 * 1024 + 11, 42); // not a multiple of 57 or 3
    const QByteArray fromFile = randomBytes(1234567, 43);
    QTemporaryFile file;
    QVERIFY(file.open());
    QCOMPARE(file.write(fromFile), qint64(fromFile.size()));
    file.close();

    Mail mail;
    mail.to = QStringLiteral("someone@kindle.com");
    mail.subject = QStringLiteral("big");
    mail.attachments << MailAttachment{QStringLiteral("blob.bin"), QStringLiteral("application/octet-stream"), big, {}};
    mail.attachments << MailAttachment{QStringLiteral("Документ.pdf"), {}, {}, file.fileName()};
    const SendResult r = sendAsync(settingsFor(server), mail);
    QVERIFY2(r.ok, qPrintable(r.error));
    QCOMPARE(r.lastSent, r.lastTotal);
    QCOMPARE(r.lastTotal, server.rawData.size() + 3);

    QByteArray top;
    QList<MimePart> parts;
    QVERIFY(parseMessage(server.message, &top, &parts));
    QCOMPARE(parts.size(), 3);
    QCOMPARE(parts.at(0).content, QByteArray());
    bool wellFormed = false;
    QVERIFY(decodeBase64Lines(parts.at(1).content, &wellFormed) == big);
    QVERIFY(wellFormed);
    QVERIFY(decodeBase64Lines(parts.at(2).content, &wellFormed) == fromFile);
    QVERIFY(wellFormed);
    QVERIFY(headerValue(parts.at(2).headers, "Content-Type").startsWith("application/pdf;"));
    QCOMPARE(decodeRfc2231FileName(headerValue(parts.at(2).headers, "Content-Disposition")), QStringLiteral("Документ.pdf"));
}

void SmtpMailerTest::authFailure535()
{
    ServerConfig config;
    config.failAuth = true;
    FakeSmtpServer server(config);
    Mail mail;
    mail.to = QStringLiteral("someone@kindle.com");
    const SendResult r = sendAsync(settingsFor(server), mail);
    QVERIFY(!r.ok);
    QVERIFY2(r.error.contains(QLatin1String("app password")), qPrintable(r.error));
    QVERIFY2(r.error.contains(QLatin1String("535 5.7.8 Username and Password not accepted")), qPrintable(r.error));
    QVERIFY(!r.error.contains(QLatin1String("app-pass word"))); // never leak the password
    QVERIFY(!server.commands.contains("DATA"));
}

void SmtpMailerTest::recipientRejected550()
{
    ServerConfig config;
    config.rejectRcpt = true;
    FakeSmtpServer server(config);
    Mail mail;
    mail.to = QStringLiteral("nobody@kindle.com");
    const SendResult r = sendAsync(settingsFor(server), mail);
    QVERIFY(!r.ok);
    QVERIFY2(r.error.contains(QLatin1String("rejected the recipient nobody@kindle.com")), qPrintable(r.error));
    QVERIFY2(r.error.contains(QLatin1String("550 5.1.1")), qPrintable(r.error));
    QVERIFY(!server.commands.contains("DATA"));
}

void SmtpMailerTest::sizeLimit()
{
    ServerConfig config;
    config.sizeLimit = 2000;
    FakeSmtpServer server(config);
    Mail mail;
    mail.to = QStringLiteral("someone@kindle.com");
    mail.attachments << MailAttachment{QStringLiteral("a.bin"), {}, randomBytes(5000, 1), {}};
    const SendResult r = sendAsync(settingsFor(server), mail);
    QVERIFY(!r.ok);
    QVERIFY2(r.error.contains(QLatin1String("size limit")), qPrintable(r.error));
    QVERIFY(!server.commands.contains("DATA"));

    // Small enough: MAIL FROM carries SIZE=.
    FakeSmtpServer roomy(ServerConfig{"PLAIN", false, false, false, 100000});
    mail.attachments.clear();
    const SendResult ok = sendAsync(settingsFor(roomy), mail);
    QVERIFY2(ok.ok, qPrintable(ok.error));
    bool found = false;
    for (const QByteArray &command : std::as_const(roomy.commands)) {
        found = found || (command.startsWith("MAIL FROM:<reader@example.com> SIZE="));
    }
    QVERIFY(found);
}

void SmtpMailerTest::greetingTimeout()
{
    ServerConfig config;
    config.silent = true;
    FakeSmtpServer server(config);
    SmtpSettings s = settingsFor(server);
    s.timeoutMs = 500;
    Mail mail;
    mail.to = QStringLiteral("someone@kindle.com");
    const SendResult r = sendAsync(s, mail);
    QVERIFY(!r.ok);
    QVERIFY2(r.error.contains(QLatin1String("Timed out")) && r.error.contains(QLatin1String("greeting")), qPrintable(r.error));
    QVERIFY(r.elapsedMs >= 450);
    QVERIFY(r.elapsedMs < 5000);
}

void SmtpMailerTest::cancel()
{
    ServerConfig config;
    config.silent = true;
    FakeSmtpServer server(config);
    std::atomic<bool> canceled{false};
    QTimer::singleShot(200, [&] { canceled = true; });
    Mail mail;
    mail.to = QStringLiteral("someone@kindle.com");
    const SendResult r = sendAsync(settingsFor(server), mail, &canceled);
    QVERIFY(!r.ok);
    QCOMPARE(r.error, QStringLiteral("Canceled"));
    QVERIFY(r.elapsedMs < 3000);
}

void SmtpMailerTest::startTlsNotOffered()
{
    FakeSmtpServer server({});
    SmtpSettings s = settingsFor(server);
    s.security = SmtpSettings::StartTls;
    Mail mail;
    mail.to = QStringLiteral("someone@kindle.com");
    const SendResult r = sendAsync(s, mail);
    QVERIFY(!r.ok);
    if (SmtpMailer::tlsAvailable()) {
        QVERIFY2(r.error.contains(QLatin1String("does not offer STARTTLS")), qPrintable(r.error));
        QVERIFY(server.authMechanism.isEmpty()); // no credentials over plaintext
    } else {
        QVERIFY2(r.error.contains(QLatin1String("TLS is not available")), qPrintable(r.error));
    }
}

void SmtpMailerTest::implicitTlsAgainstPlainServer()
{
    if (!SmtpMailer::tlsAvailable()) {
        QSKIP("no TLS backend");
    }
    FakeSmtpServer server({});
    SmtpSettings s = settingsFor(server);
    s.security = SmtpSettings::SslTls;
    s.timeoutMs = 3000;
    Mail mail;
    mail.to = QStringLiteral("someone@kindle.com");
    const SendResult r = sendAsync(s, mail);
    QVERIFY(!r.ok);
    QVERIFY2(r.error.contains(QLatin1String("STARTTLS")), qPrintable(r.error)); // hint about the port/mode
    QVERIFY(server.authMechanism.isEmpty());
}

void SmtpMailerTest::connectionRefused()
{
    quint16 port = 0;
    {
        QTcpServer probe;
        QVERIFY(probe.listen(QHostAddress::LocalHost));
        port = probe.serverPort();
    }
    SmtpSettings s;
    s.host = QStringLiteral("127.0.0.1");
    s.port = port;
    s.security = SmtpSettings::None;
    s.from = QStringLiteral("a@example.com");
    Mail mail;
    mail.to = QStringLiteral("someone@kindle.com");
    const SendResult r = sendAsync(s, mail);
    QVERIFY(!r.ok);
    QVERIFY2(r.error.startsWith(QStringLiteral("Cannot connect to 127.0.0.1:%1").arg(port)), qPrintable(r.error));
}

QTEST_GUILESS_MAIN(SmtpMailerTest)
#include "tst_smtp_mailer.moc"
