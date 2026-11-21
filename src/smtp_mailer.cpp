#include "smtp_mailer.h"

#include <QDateTime>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QHostAddress>
#include <QLocale>
#include <QMap>
#include <QMimeDatabase>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QSslSocket>
#include <QTimer>
#include <QUuid>

namespace {

constexpr qsizetype kRawBytesPerLine = 57;                 // → 76 base64 chars per line
constexpr qsizetype kRawChunk = kRawBytesPerLine * 4096;   // ~228 KiB read per step
constexpr qint64 kMaxPendingWrite = 512 * 1024;            // socket buffer high-water mark

// ---------- text helpers ----------

bool isAscii(const QByteArray &bytes)
{
    for (const char c : bytes) {
        if (uchar(c) >= 0x80) {
            return false;
        }
    }
    return true;
}

// CR, LF and other controls in a header value would allow header injection.
QString singleLine(QString text)
{
    for (QChar &c : text) {
        if (c.unicode() < 0x20 || c.unicode() == 0x7f) {
            c = QLatin1Char(' ');
        }
    }
    return text.trimmed();
}

QByteArray toCrlf(const QByteArray &text)
{
    QByteArray out;
    out.reserve(text.size() + text.size() / 32 + 2);
    for (qsizetype i = 0; i < text.size(); ++i) {
        const char c = text.at(i);
        if (c == '\r') {
            out += "\r\n";
            if (i + 1 < text.size() && text.at(i + 1) == '\n') {
                ++i;
            }
        } else if (c == '\n') {
            out += "\r\n";
        } else {
            out += c;
        }
    }
    return out;
}

// RFC 5321 4.5.2: a line starting with '.' gets one more '.'. Input must start at a line start.
QByteArray dotStuff(const QByteArray &crlfText)
{
    QByteArray out = crlfText;
    out.replace("\r\n.", "\r\n..");
    if (out.startsWith('.')) {
        out.prepend('.');
    }
    return out;
}

// Splits UTF-8 into pieces of at most maxBytes without cutting a character.
QList<QByteArray> splitUtf8(const QByteArray &utf8, qsizetype maxBytes)
{
    QList<QByteArray> pieces;
    qsizetype start = 0;
    while (start < utf8.size()) {
        qsizetype end = qMin(start + maxBytes, utf8.size());
        while (end < utf8.size() && end > start && (uchar(utf8.at(end)) & 0xC0) == 0x80) {
            --end; // don't start the next piece with a continuation byte
        }
        if (end == start) {
            end = qMin(start + maxBytes, utf8.size());
        }
        pieces << utf8.mid(start, end - start);
        start = end;
    }
    return pieces;
}

QByteArray quoted(const QByteArray &ascii)
{
    QByteArray out = ascii;
    out.replace('\\', "\\\\").replace('"', "\\\"");
    return '"' + out + '"';
}

qint64 base64LinesSize(qint64 rawBytes)
{
    const qint64 full = rawBytes / kRawBytesPerLine;
    const qint64 rest = rawBytes % kRawBytesPerLine;
    return full * 78 + (rest ? (4 * ((rest + 2) / 3) + 2) : 0);
}

// raw.size() must be a multiple of 57 except for the last chunk of an attachment.
void appendBase64Lines(QByteArray &out, const QByteArray &raw)
{
    const QByteArray encoded = raw.toBase64();
    for (qsizetype i = 0; i < encoded.size(); i += 76) {
        out += QByteArrayView(encoded).mid(i, 76);
        out += "\r\n";
    }
}

QString bareAddress(const QString &address)
{
    QString value = address.trimmed();
    const qsizetype open = value.lastIndexOf(QLatin1Char('<'));
    const qsizetype close = value.lastIndexOf(QLatin1Char('>'));
    if (open >= 0 && close > open) {
        value = value.mid(open + 1, close - open - 1).trimmed();
    }
    return value;
}

bool plausibleAddress(const QString &address)
{
    static const QRegularExpression re(QStringLiteral("^[^\\s<>()\\[\\],;:\"@]+@[^\\s<>()\\[\\],;:\"@]+\\.[^\\s<>()\\[\\],;:\"@]+$"));
    return re.match(address).hasMatch();
}

QStringList recipientList(const QString &to)
{
    QStringList result;
    for (const QString &part : to.split(QRegularExpression(QStringLiteral("[,;]")), Qt::SkipEmptyParts)) {
        const QString address = bareAddress(part);
        if (!address.isEmpty()) {
            result << address;
        }
    }
    return result;
}

QByteArray rfc5322Date(const QDateTime &now)
{
    const int offset = now.offsetFromUtc() / 60;
    const QString zone = QStringLiteral("%1%2%3")
                             .arg(offset < 0 ? QLatin1Char('-') : QLatin1Char('+'))
                             .arg(qAbs(offset) / 60, 2, 10, QLatin1Char('0'))
                             .arg(qAbs(offset) % 60, 2, 10, QLatin1Char('0'));
    return (QLocale::c().toString(now, QStringLiteral("ddd, dd MMM yyyy HH:mm:ss ")) + zone).toLatin1();
}

QByteArray mimeParamValue(const QString &value)
{
    const QByteArray utf8 = singleLine(value).toUtf8();
    if (isAscii(utf8) && !utf8.contains("=?")) {
        return quoted(utf8);
    }
    return quoted(SmtpMailer::encodeHeaderText(singleLine(value)));
}

// ---------- message plan (shared by buildMessage and the streaming sender) ----------

struct Part {
    QByteArray literal;           // CRLF text (headers, body, boundaries)
    int attachment = -1;          // or: base64 of mail.attachments[attachment]
    qint64 rawSize = 0;
};

bool makePlan(const SmtpSettings &settings, const Mail &mail, QList<Part> *parts, QString *error)
{
    const auto fail = [error](const QString &message) {
        if (error) {
            *error = message;
        }
        return false;
    };
    const QString from = bareAddress(settings.from);
    if (!plausibleAddress(from)) {
        return fail(QStringLiteral("Invalid sender address: \"%1\"").arg(settings.from));
    }
    const QStringList recipients = recipientList(mail.to);
    if (recipients.isEmpty()) {
        return fail(QStringLiteral("No recipient address"));
    }
    for (const QString &rcpt : recipients) {
        if (!plausibleAddress(rcpt)) {
            return fail(QStringLiteral("Invalid recipient address: \"%1\"").arg(rcpt));
        }
    }

    QByteArray head;
    head += "Date: " + rfc5322Date(QDateTime::currentDateTime()) + "\r\n";
    head += "From: " + from.toUtf8() + "\r\n";
    head += "To: " + recipients.join(QStringLiteral(", ")).toUtf8() + "\r\n";
    head += "Subject: " + SmtpMailer::encodeHeaderText(singleLine(mail.subject)) + "\r\n";
    const QString domain = from.section(QLatin1Char('@'), 1);
    head += "Message-ID: <" + QUuid::createUuid().toString(QUuid::WithoutBraces).toLatin1() + '@'
            + (domain.isEmpty() ? QByteArray("libkeeper.local") : domain.toUtf8()) + ">\r\n";
    head += "MIME-Version: 1.0\r\n";
    head += "X-Mailer: libkeeper\r\n";

    const QByteArray bodyUtf8 = toCrlf(mail.body.toUtf8());
    bool sevenBit = isAscii(bodyUtf8);
    if (sevenBit) {
        for (const QByteArray &line : bodyUtf8.split('\n')) {
            if (line.size() > 990) {
                sevenBit = false;
                break;
            }
        }
    }
    QByteArray bodyHeaders = "Content-Type: text/plain; charset=UTF-8\r\n";
    QByteArray bodyContent;
    if (sevenBit) {
        bodyHeaders += "Content-Transfer-Encoding: 7bit\r\n";
        bodyContent = bodyUtf8;
        if (!bodyContent.isEmpty() && !bodyContent.endsWith("\r\n")) {
            bodyContent += "\r\n";
        }
    } else {
        bodyHeaders += "Content-Transfer-Encoding: base64\r\n";
        appendBase64Lines(bodyContent, mail.body.toUtf8());
    }

    parts->clear();
    if (mail.attachments.isEmpty()) {
        parts->append(Part{head + bodyHeaders + "\r\n" + bodyContent});
        return true;
    }

    const QByteArray boundary = "=_libkeeper_" + QByteArray::number(QRandomGenerator::global()->generate64(), 16)
                                + QByteArray::number(QRandomGenerator::global()->generate64(), 16);
    head += "Content-Type: multipart/mixed;\r\n boundary=\"" + boundary + "\"\r\n\r\n";
    head += "This is a multi-part message in MIME format.\r\n";
    // The CRLF before a boundary belongs to the delimiter, so an empty body still needs one.
    head += "--" + boundary + "\r\n" + bodyHeaders + "\r\n" + (bodyContent.isEmpty() ? QByteArray("\r\n") : bodyContent);
    QByteArray pending = head;

    for (int i = 0; i < mail.attachments.size(); ++i) {
        const MailAttachment &att = mail.attachments.at(i);
        QString name = att.fileName;
        qint64 rawSize = att.data.size();
        if (!att.filePath.isEmpty()) {
            QFile file(att.filePath);
            if (!file.open(QIODevice::ReadOnly)) {
                return fail(QStringLiteral("Cannot read attachment %1: %2").arg(att.filePath, file.errorString()));
            }
            rawSize = file.size();
            if (name.isEmpty()) {
                name = QFileInfo(att.filePath).fileName();
            }
        }
        if (name.isEmpty()) {
            name = QStringLiteral("attachment%1.bin").arg(i + 1);
        }
        const QString mime = att.mimeType.isEmpty() ? SmtpMailer::mimeTypeForFileName(name) : singleLine(att.mimeType);
        pending += "--" + boundary + "\r\n";
        pending += "Content-Type: " + mime.toLatin1() + ";\r\n name=" + mimeParamValue(name) + "\r\n";
        pending += "Content-Disposition: attachment;\r\n " + SmtpMailer::dispositionFileNameParams(name) + "\r\n";
        pending += "Content-Transfer-Encoding: base64\r\n\r\n";
        parts->append(Part{pending});
        pending.clear();
        parts->append(Part{{}, i, rawSize});
    }
    pending += "--" + boundary + "--\r\n";
    parts->append(Part{pending});
    return true;
}

// ---------- SMTP session ----------

struct Reply {
    int code = 0;
    QStringList lines;
    QString text() const { return QString::number(code) + QLatin1Char(' ') + lines.join(QLatin1Char(' ')); }
};

class Session {
public:
    Session(const SmtpSettings &settings, const std::atomic<bool> *cancel) : m_settings(settings), m_cancel(cancel)
    {
        const auto wake = [this] { m_loop.quit(); };
        QObject::connect(&m_socket, &QSslSocket::readyRead, &m_loop, wake);
        QObject::connect(&m_socket, &QSslSocket::bytesWritten, &m_loop, wake);
        QObject::connect(&m_socket, &QSslSocket::connected, &m_loop, wake);
        QObject::connect(&m_socket, &QSslSocket::encrypted, &m_loop, wake);
        QObject::connect(&m_socket, &QSslSocket::disconnected, &m_loop, [this] {
            m_disconnected = true;
            m_loop.quit();
        });
        QObject::connect(&m_socket, &QSslSocket::errorOccurred, &m_loop, [this](QAbstractSocket::SocketError) {
            if (m_socketError.isEmpty()) {
                m_socketError = m_socket.errorString();
            }
            m_loop.quit();
        });
        QObject::connect(&m_socket, &QSslSocket::sslErrors, &m_loop, [this](const QList<QSslError> &errors) {
            QStringList texts;
            for (const QSslError &e : errors) {
                texts << e.errorString();
            }
            m_sslErrors = texts.join(QStringLiteral("; "));
            m_loop.quit();
        });
    }

    ~Session() { m_socket.abort(); }

    QString error;

    bool run(const QList<Part> &plan, const Mail &mail, const SmtpMailer::ProgressFn &progress);

private:
    bool pump(const std::function<bool()> &done, int timeoutMs, const QString &waitingFor);
    bool readReply(Reply *reply, int timeoutMs, const QString &waitingFor);
    bool command(const QByteArray &line, Reply *reply, const QString &what, int timeoutMs = -1);
    bool expect(const Reply &reply, std::initializer_list<int> codes, const QString &what);
    bool connectToServer();
    bool ehlo();
    bool authenticate();
    bool sendData(const QList<Part> &plan, const Mail &mail, qint64 total, const SmtpMailer::ProgressFn &progress);
    QString hostPort() const { return QStringLiteral("%1:%2").arg(m_settings.host).arg(m_settings.port); }
    bool fail(const QString &message)
    {
        if (error.isEmpty()) {
            error = message;
        }
        return false;
    }

    const SmtpSettings &m_settings;
    const std::atomic<bool> *m_cancel;
    QSslSocket m_socket;
    QEventLoop m_loop;
    QByteArray m_buffer;
    Reply m_partial;
    bool m_disconnected = false;
    QString m_socketError;
    QString m_sslErrors;
    QMap<QString, QString> m_caps; // upper-case EHLO keyword → parameters
};

bool Session::pump(const std::function<bool()> &done, int timeoutMs, const QString &waitingFor)
{
    QElapsedTimer timer;
    timer.start();
    QTimer wakeUp;
    wakeUp.setSingleShot(true);
    QObject::connect(&wakeUp, &QTimer::timeout, &m_loop, [this] { m_loop.quit(); });
    for (;;) {
        if (m_socket.bytesAvailable() > 0) {
            m_buffer += m_socket.readAll();
        }
        if (done()) {
            return true;
        }
        if (m_cancel && m_cancel->load()) {
            return fail(QStringLiteral("Canceled"));
        }
        if (!m_sslErrors.isEmpty()) {
            return fail(QStringLiteral("TLS error with %1: %2").arg(hostPort(), m_sslErrors));
        }
        if (!m_socketError.isEmpty() || m_disconnected) {
            QString message = QStringLiteral("Connection to %1 failed while waiting for %2: %3")
                                  .arg(hostPort(), waitingFor,
                                       m_socketError.isEmpty() ? QStringLiteral("connection closed") : m_socketError);
            const QString leftover = QString::fromUtf8(m_buffer).simplified();
            if (!leftover.isEmpty()) {
                message += QStringLiteral(". Server reply: ") + leftover;
            }
            return fail(message);
        }
        const qint64 remaining = timeoutMs - timer.elapsed();
        if (remaining <= 0) {
            QString message = QStringLiteral("Timed out after %1 s waiting for %2 from %3")
                                  .arg(timeoutMs / 1000.0, 0, 'f', timeoutMs % 1000 ? 1 : 0)
                                  .arg(waitingFor, hostPort());
            return fail(message);
        }
        // Wake at least every 100 ms so a cancel request is noticed promptly.
        wakeUp.start(int(qMin<qint64>(remaining, m_cancel ? 100 : remaining)));
        m_loop.exec();
        wakeUp.stop();
    }
}

bool Session::readReply(Reply *reply, int timeoutMs, const QString &waitingFor)
{
    bool complete = false;
    bool malformed = false;
    const bool ok = pump(
        [&] {
            for (;;) {
                const qsizetype eol = m_buffer.indexOf('\n');
                if (eol < 0) {
                    return m_buffer.size() > 64 * 1024 && (malformed = true);
                }
                QByteArray line = m_buffer.left(eol);
                m_buffer.remove(0, eol + 1);
                if (line.endsWith('\r')) {
                    line.chop(1);
                }
                bool digits = false;
                const int code = line.size() >= 3 ? line.left(3).toInt(&digits) : 0;
                if (!digits || code < 100 || code > 599 || (line.size() > 3 && line.at(3) != ' ' && line.at(3) != '-')) {
                    m_partial.lines << QString::fromUtf8(line);
                    malformed = true;
                    return true;
                }
                m_partial.code = code;
                m_partial.lines << QString::fromUtf8(line.mid(4));
                if (line.size() <= 3 || line.at(3) == ' ') {
                    complete = true;
                    return true;
                }
            }
        },
        timeoutMs, waitingFor);
    *reply = m_partial;
    m_partial = Reply();
    if (!ok) {
        return false;
    }
    if (malformed || !complete) {
        return fail(QStringLiteral("Unexpected data from %1 (not an SMTP server?): %2")
                        .arg(hostPort(), reply->lines.join(QLatin1Char(' ')).left(200)));
    }
    return true;
}

bool Session::command(const QByteArray &line, Reply *reply, const QString &what, int timeoutMs)
{
    m_socket.write(line + "\r\n");
    return readReply(reply, timeoutMs < 0 ? m_settings.timeoutMs : timeoutMs,
                     QStringLiteral("the reply to %1").arg(what));
}

QString hintFor(int code, const QString &what, const QString &reply)
{
    const QString lower = reply.toLower();
    if (code == 535 || code == 534 || (code == 530 && what.startsWith(QLatin1String("AUTH")))) {
        return QStringLiteral(
            "Authentication failed: the server rejected the user name or password. "
            "Gmail, Yahoo, iCloud, Yandex, Mail.ru and others require an app password (generated in the "
            "account's security settings, needs 2-step verification) instead of the normal password; "
            "Outlook.com/Hotmail personal accounts may accept only OAuth, which is not supported");
    }
    if (code == 530 && lower.contains(QLatin1String("starttls"))) {
        return QStringLiteral("The server requires encryption: choose STARTTLS (port 587) or SSL/TLS (port 465)");
    }
    if (code == 530) {
        return QStringLiteral("The server requires authentication: enter the user name and password");
    }
    if (what.startsWith(QLatin1String("RCPT")) && (code == 550 || code == 551 || code == 553 || code == 554)) {
        return QStringLiteral("The server rejected the recipient %1").arg(what.mid(5));
    }
    if (what.startsWith(QLatin1String("MAIL")) && (code == 550 || code == 553 || code == 555)) {
        return QStringLiteral("The server rejected the sender address (it usually must match the account you log in with)");
    }
    if (code == 552 || lower.contains(QLatin1String("5.3.4"))) {
        return QStringLiteral("The message is too large for the server");
    }
    if (code == 421) {
        return QStringLiteral("The server closed the session (service not available)");
    }
    if (code >= 400 && code < 500) {
        return QStringLiteral("Temporary failure on %1; try again later").arg(what);
    }
    return QStringLiteral("The server refused %1").arg(what);
}

bool Session::expect(const Reply &reply, std::initializer_list<int> codes, const QString &what)
{
    for (const int code : codes) {
        if (reply.code == code) {
            return true;
        }
    }
    return fail(hintFor(reply.code, what, reply.text()) + QStringLiteral(". Server reply: ") + reply.text());
}

bool Session::connectToServer()
{
    const bool implicitTls = m_settings.security == SmtpSettings::SslTls;
    if (implicitTls) {
        m_socket.connectToHostEncrypted(m_settings.host, quint16(m_settings.port));
    } else {
        m_socket.connectToHost(m_settings.host, quint16(m_settings.port));
    }
    bool tcpConnected = false;
    const bool ok = pump(
        [&] {
            tcpConnected = tcpConnected || m_socket.state() == QAbstractSocket::ConnectedState;
            return implicitTls ? m_socket.isEncrypted() : tcpConnected;
        },
        m_settings.timeoutMs, implicitTls ? QStringLiteral("the TLS connection") : QStringLiteral("the connection"));
    if (ok || (m_cancel && m_cancel->load())) {
        return ok;
    }
    if (!tcpConnected) {
        if (!m_socketError.isEmpty()) {
            error = QStringLiteral("Cannot connect to %1: %2").arg(hostPort(), m_socketError);
        }
        return false;
    }
    // TCP worked but the TLS handshake did not: typically SSL/TLS chosen for a STARTTLS port.
    if (m_sslErrors.isEmpty()) {
        error = QStringLiteral("TLS handshake with %1 failed: %2 (port %3 may expect STARTTLS rather than SSL/TLS; "
                               "SSL/TLS is usually port 465)")
                    .arg(hostPort(), m_socketError.isEmpty() ? error : m_socketError)
                    .arg(m_settings.port);
    }
    return false;
}

bool Session::ehlo()
{
    QHostAddress local = m_socket.localAddress();
    bool isV4 = false;
    const quint32 v4 = local.toIPv4Address(&isV4);
    if (isV4) {
        local = QHostAddress(v4);
    }
    const QByteArray name = local.isNull() ? QByteArray("[127.0.0.1]")
                            : isV4         ? '[' + local.toString().toLatin1() + ']'
                                           : "[IPv6:" + local.toString().toLatin1() + ']';
    Reply reply;
    if (!command("EHLO " + name, &reply, QStringLiteral("EHLO"))) {
        return false;
    }
    if (!expect(reply, {250}, QStringLiteral("EHLO"))) {
        return false;
    }
    m_caps.clear();
    for (qsizetype i = 1; i < reply.lines.size(); ++i) {
        QString line = reply.lines.at(i).trimmed();
        if (line.startsWith(QLatin1String("AUTH="), Qt::CaseInsensitive)) {
            line[4] = QLatin1Char(' ');
        }
        const QString key = line.section(QLatin1Char(' '), 0, 0).toUpper();
        const QString params = line.section(QLatin1Char(' '), 1).toUpper();
        m_caps[key] = m_caps.contains(key) ? m_caps[key] + QLatin1Char(' ') + params : params;
    }
    return true;
}

bool Session::authenticate()
{
    if (m_settings.user.isEmpty()) {
        return true;
    }
    if (!m_caps.contains(QStringLiteral("AUTH"))) {
        return fail(m_socket.isEncrypted()
                        ? QStringLiteral("The server does not offer authentication (no AUTH in the EHLO reply); "
                                         "leave the user name empty if it is an open relay")
                        : QStringLiteral("The server does not offer authentication on an unencrypted connection; "
                                         "choose STARTTLS (port 587) or SSL/TLS (port 465)"));
    }
    const QStringList mechs = m_caps.value(QStringLiteral("AUTH")).split(QLatin1Char(' '), Qt::SkipEmptyParts);
    const QByteArray user = m_settings.user.toUtf8();
    const QByteArray password = m_settings.password.toUtf8();
    Reply reply;
    if (mechs.contains(QStringLiteral("PLAIN"))) {
        const QByteArray token = (QByteArray(1, '\0') + user + '\0' + password).toBase64();
        if (!command("AUTH PLAIN " + token, &reply, QStringLiteral("AUTH PLAIN"))) {
            return false;
        }
        return expect(reply, {235}, QStringLiteral("AUTH PLAIN"));
    }
    if (mechs.contains(QStringLiteral("LOGIN"))) {
        if (!command("AUTH LOGIN", &reply, QStringLiteral("AUTH LOGIN")) || !expect(reply, {334}, QStringLiteral("AUTH LOGIN"))) {
            return false;
        }
        if (!command(user.toBase64(), &reply, QStringLiteral("AUTH LOGIN (user name)"))
            || !expect(reply, {334}, QStringLiteral("AUTH LOGIN (user name)"))) {
            return false;
        }
        if (!command(password.toBase64(), &reply, QStringLiteral("AUTH LOGIN (password)"))) {
            return false;
        }
        return expect(reply, {235}, QStringLiteral("AUTH LOGIN (password)"));
    }
    if (mechs.contains(QStringLiteral("XOAUTH2")) || mechs.contains(QStringLiteral("OAUTHBEARER"))) {
        return fail(QStringLiteral("The server allows only OAuth2 sign-in (%1), which is not supported. "
                                   "Use an app password if the provider offers one, or another SMTP provider")
                        .arg(mechs.join(QLatin1Char(' '))));
    }
    return fail(QStringLiteral("No supported authentication method (server offers: %1; supported: PLAIN, LOGIN)")
                    .arg(mechs.join(QLatin1Char(' '))));
}

bool Session::sendData(const QList<Part> &plan, const Mail &mail, qint64 total, const SmtpMailer::ProgressFn &progress)
{
    qint64 written = 0;
    const auto report = [&] {
        if (progress) {
            progress(written - m_socket.bytesToWrite(), total);
        }
    };
    const auto push = [&](const QByteArray &bytes) {
        if (m_socket.write(bytes) != bytes.size()) {
            return fail(QStringLiteral("Write error: %1").arg(m_socket.errorString()));
        }
        written += bytes.size();
        report();
        if (m_socket.bytesToWrite() > kMaxPendingWrite) {
            const bool ok = pump([&] { return m_socket.bytesToWrite() <= kMaxPendingWrite / 2; }, m_settings.timeoutMs,
                                 QStringLiteral("the server to accept message data"));
            report();
            return ok;
        }
        return true;
    };

    for (const Part &part : plan) {
        if (part.attachment < 0) {
            if (!push(dotStuff(part.literal))) {
                return false;
            }
            continue;
        }
        // Base64 lines never start with '.', so attachments need no dot-stuffing.
        const MailAttachment &att = mail.attachments.at(part.attachment);
        if (att.filePath.isEmpty()) {
            for (qsizetype pos = 0; pos < att.data.size(); pos += kRawChunk) {
                QByteArray chunk;
                appendBase64Lines(chunk, att.data.mid(pos, kRawChunk));
                if (!push(chunk)) {
                    return false;
                }
            }
            continue;
        }
        QFile file(att.filePath);
        if (!file.open(QIODevice::ReadOnly)) {
            return fail(QStringLiteral("Cannot read attachment %1: %2").arg(att.filePath, file.errorString()));
        }
        for (;;) {
            QByteArray raw = file.read(kRawChunk);
            while (raw.size() % kRawBytesPerLine != 0 && !file.atEnd()) { // short read: keep lines aligned
                const QByteArray more = file.read(kRawBytesPerLine - raw.size() % kRawBytesPerLine);
                if (more.isEmpty()) {
                    break;
                }
                raw += more;
            }
            if (raw.isEmpty()) {
                if (file.error() != QFileDevice::NoError) {
                    return fail(QStringLiteral("Cannot read attachment %1: %2").arg(att.filePath, file.errorString()));
                }
                break;
            }
            QByteArray chunk;
            appendBase64Lines(chunk, raw);
            if (!push(chunk)) {
                return false;
            }
        }
    }
    if (!push(".\r\n")) {
        return false;
    }
    if (!pump([&] { return m_socket.bytesToWrite() == 0; }, m_settings.timeoutMs,
              QStringLiteral("the server to accept message data"))) {
        return false;
    }
    report();
    // The server may scan a 50 MB message for a while before answering.
    Reply reply;
    if (!readReply(&reply, m_settings.timeoutMs * 5, QStringLiteral("the reply to the end of DATA"))) {
        return false;
    }
    return expect(reply, {250}, QStringLiteral("the message"));
}

bool Session::run(const QList<Part> &plan, const Mail &mail, const SmtpMailer::ProgressFn &progress)
{
    qint64 total = 3; // ".\r\n"
    for (const Part &part : plan) {
        total += part.attachment < 0 ? dotStuff(part.literal).size() : base64LinesSize(part.rawSize);
    }

    if (!connectToServer()) {
        return false;
    }
    Reply reply;
    if (!readReply(&reply, m_settings.timeoutMs, QStringLiteral("the greeting"))) {
        if (m_settings.security != SmtpSettings::SslTls && error.startsWith(QLatin1String("Timed out"))) {
            error += QStringLiteral(" (if port %1 expects implicit TLS, choose SSL/TLS)").arg(m_settings.port);
        }
        return false;
    }
    if (!expect(reply, {220}, QStringLiteral("the connection")) || !ehlo()) {
        return false;
    }
    if (m_settings.security == SmtpSettings::StartTls) {
        if (!m_caps.contains(QStringLiteral("STARTTLS"))) {
            return fail(QStringLiteral("The server %1 does not offer STARTTLS; choose SSL/TLS (port 465) or check the port")
                            .arg(hostPort()));
        }
        if (!command("STARTTLS", &reply, QStringLiteral("STARTTLS")) || !expect(reply, {220}, QStringLiteral("STARTTLS"))) {
            return false;
        }
        m_buffer.clear(); // anything sent before the handshake must not be trusted (STARTTLS injection)
        m_socket.startClientEncryption();
        if (!pump([&] { return m_socket.isEncrypted(); }, m_settings.timeoutMs, QStringLiteral("the TLS handshake"))
            || !ehlo()) {
            return false;
        }
    }
    if (!authenticate()) {
        return false;
    }

    const qint64 sizeLimit = m_caps.value(QStringLiteral("SIZE")).toLongLong();
    if (sizeLimit > 0 && total > sizeLimit) {
        return fail(QStringLiteral("The message (%1 MB encoded) exceeds the server's size limit (%2 MB)")
                        .arg(total / 1048576.0, 0, 'f', 1)
                        .arg(sizeLimit / 1048576.0, 0, 'f', 1));
    }
    QByteArray mailFrom = "MAIL FROM:<" + bareAddress(m_settings.from).toUtf8() + '>';
    if (m_caps.contains(QStringLiteral("SIZE"))) {
        mailFrom += " SIZE=" + QByteArray::number(total);
    }
    if (!command(mailFrom, &reply, QStringLiteral("MAIL FROM")) || !expect(reply, {250}, QStringLiteral("MAIL FROM"))) {
        return false;
    }
    for (const QString &rcpt : recipientList(mail.to)) {
        const QString what = QStringLiteral("RCPT ") + rcpt;
        if (!command("RCPT TO:<" + rcpt.toUtf8() + '>', &reply, what) || !expect(reply, {250, 251}, what)) {
            return false;
        }
    }
    if (!command("DATA", &reply, QStringLiteral("DATA")) || !expect(reply, {354}, QStringLiteral("DATA"))) {
        return false;
    }
    if (!sendData(plan, mail, total, progress)) {
        return false;
    }
    // The mail is accepted; QUIT is a courtesy and its failure is not an error.
    m_socket.write("QUIT\r\n");
    pump([&] { return m_buffer.contains('\n'); }, qMin(m_settings.timeoutMs, 5000), QStringLiteral("QUIT"));
    m_socket.disconnectFromHost();
    error.clear();
    return true;
}

} // namespace

namespace SmtpMailer {

bool tlsAvailable()
{
    return QSslSocket::supportsSsl();
}

QString tlsBackendDescription()
{
    if (!QSslSocket::supportsSsl()) {
        return QStringLiteral("none (no usable TLS backend; available: %1%2)")
            .arg(QSslSocket::availableBackends().join(QStringLiteral(", ")),
                 QSslSocket::sslLibraryBuildVersionString().isEmpty()
                     ? QString()
                     : QStringLiteral("; built against ") + QSslSocket::sslLibraryBuildVersionString());
    }
    return QStringLiteral("%1 (%2)").arg(QSslSocket::activeBackend(), QSslSocket::sslLibraryVersionString());
}

QByteArray encodeHeaderText(const QString &text)
{
    const QByteArray utf8 = text.toUtf8();
    if (isAscii(utf8) && !utf8.contains("=?")) {
        return utf8;
    }
    // 39 bytes → 52 base64 chars → 64-char encoded-word; keeps "Subject: " lines under 78 chars.
    QList<QByteArray> words;
    for (const QByteArray &piece : splitUtf8(utf8, 39)) {
        words << "=?UTF-8?B?" + piece.toBase64() + "?=";
    }
    return words.join("\r\n ");
}

QByteArray dispositionFileNameParams(const QString &fileName)
{
    const QString name = singleLine(fileName);
    const QByteArray utf8 = name.toUtf8();
    QByteArray result = "filename=" + mimeParamValue(name);
    if (isAscii(utf8)) {
        return result;
    }
    static const QByteArray attrChars = "!#$&+-.^_`|~";
    const auto percent = [](const QByteArray &bytes) {
        QByteArray out;
        for (const char c : bytes) {
            const uchar u = uchar(c);
            if ((u >= 'a' && u <= 'z') || (u >= 'A' && u <= 'Z') || (u >= '0' && u <= '9') || attrChars.contains(c)) {
                out += c;
            } else {
                out += '%' + QByteArray::number(u, 16).toUpper().rightJustified(2, '0');
            }
        }
        return out;
    };
    const QByteArray encoded = percent(utf8);
    if (encoded.size() <= 60) {
        return result + ";\r\n filename*=UTF-8''" + encoded;
    }
    // RFC 2231 section 3 continuations, split at character boundaries (≤ 16 bytes ≈ 48 chars each, lines stay < 78).
    const QList<QByteArray> pieces = splitUtf8(utf8, 16);
    for (int i = 0; i < pieces.size(); ++i) {
        result += ";\r\n filename*" + QByteArray::number(i) + "*=" + (i == 0 ? "UTF-8''" : "") + percent(pieces.at(i));
    }
    return result;
}

QString mimeTypeForFileName(const QString &fileName)
{
    static const QMap<QString, QString> known{
        {QStringLiteral("epub"), QStringLiteral("application/epub+zip")},
        {QStringLiteral("pdf"), QStringLiteral("application/pdf")},
        {QStringLiteral("doc"), QStringLiteral("application/msword")},
        {QStringLiteral("docx"), QStringLiteral("application/vnd.openxmlformats-officedocument.wordprocessingml.document")},
        {QStringLiteral("rtf"), QStringLiteral("application/rtf")},
        {QStringLiteral("txt"), QStringLiteral("text/plain")},
        {QStringLiteral("htm"), QStringLiteral("text/html")},
        {QStringLiteral("html"), QStringLiteral("text/html")},
        {QStringLiteral("jpg"), QStringLiteral("image/jpeg")},
        {QStringLiteral("jpeg"), QStringLiteral("image/jpeg")},
        {QStringLiteral("gif"), QStringLiteral("image/gif")},
        {QStringLiteral("png"), QStringLiteral("image/png")},
        {QStringLiteral("bmp"), QStringLiteral("image/bmp")},
        {QStringLiteral("mobi"), QStringLiteral("application/x-mobipocket-ebook")},
        {QStringLiteral("azw3"), QStringLiteral("application/vnd.amazon.ebook")},
        {QStringLiteral("fb2"), QStringLiteral("application/x-fictionbook+xml")},
        {QStringLiteral("zip"), QStringLiteral("application/zip")},
    };
    const QString suffix = QFileInfo(fileName).suffix().toLower();
    const auto it = known.constFind(suffix);
    if (it != known.constEnd()) {
        return it.value();
    }
    const QMimeType type = QMimeDatabase().mimeTypeForFile(fileName, QMimeDatabase::MatchExtension);
    return type.isValid() && !type.isDefault() ? type.name() : QStringLiteral("application/octet-stream");
}

QByteArray buildMessage(const SmtpSettings &settings, const Mail &mail, QString *error)
{
    QList<Part> plan;
    if (!makePlan(settings, mail, &plan, error)) {
        return {};
    }
    QByteArray out;
    for (const Part &part : plan) {
        if (part.attachment < 0) {
            out += part.literal;
            continue;
        }
        const MailAttachment &att = mail.attachments.at(part.attachment);
        QByteArray data = att.data;
        if (!att.filePath.isEmpty()) {
            QFile file(att.filePath);
            if (!file.open(QIODevice::ReadOnly)) {
                if (error) {
                    *error = QStringLiteral("Cannot read attachment %1: %2").arg(att.filePath, file.errorString());
                }
                return {};
            }
            data = file.readAll();
        }
        appendBase64Lines(out, data);
    }
    return out;
}

bool send(const SmtpSettings &settings, const Mail &mail, QString *error, ProgressFn progress,
          const std::atomic<bool> *cancel)
{
    QString message;
    const auto fail = [&](const QString &text) {
        if (error) {
            *error = text;
        }
        return false;
    };
    if (settings.host.trimmed().isEmpty()) {
        return fail(QStringLiteral("No SMTP server configured"));
    }
    if (settings.port <= 0 || settings.port > 65535) {
        return fail(QStringLiteral("Invalid SMTP port %1").arg(settings.port));
    }
    if (settings.security != SmtpSettings::None && !QSslSocket::supportsSsl()) {
        return fail(QStringLiteral("TLS is not available: %1. Install OpenSSL 3 libraries (or choose the "
                                   "unencrypted mode only for a local relay)")
                        .arg(tlsBackendDescription()));
    }
    QList<Part> plan;
    if (!makePlan(settings, mail, &plan, &message)) {
        return fail(message);
    }
    SmtpSettings effective = settings;
    effective.host = settings.host.trimmed();
    effective.timeoutMs = qMax(100, settings.timeoutMs);
    Session session(effective, cancel);
    if (!session.run(plan, mail, progress)) {
        return fail(session.error);
    }
    if (error) {
        error->clear();
    }
    return true;
}

} // namespace SmtpMailer

namespace Kindle {

QStringList acceptedFormats()
{
    return {QStringLiteral("epub"), QStringLiteral("pdf"), QStringLiteral("doc"), QStringLiteral("docx"),
            QStringLiteral("rtf"),  QStringLiteral("txt"), QStringLiteral("htm"), QStringLiteral("html"),
            QStringLiteral("jpg"),  QStringLiteral("jpeg"), QStringLiteral("gif"), QStringLiteral("png"),
            QStringLiteral("bmp")};
}

bool isAcceptedFile(const QString &fileName)
{
    return acceptedFormats().contains(QFileInfo(fileName).suffix().toLower());
}

bool isKindleAddress(const QString &address)
{
    const QString bare = bareAddress(address).toLower();
    if (!plausibleAddress(bare)) {
        return false;
    }
    const QString domain = bare.section(QLatin1Char('@'), 1);
    return domain == QLatin1String("kindle.com") || domain == QLatin1String("free.kindle.com")
           || domain == QLatin1String("kindle.cn");
}

Mail makeMail(const QString &kindleAddress, const QString &filePath, bool convertPdf, const QString &attachmentName)
{
    Mail mail;
    mail.to = kindleAddress;
    const QFileInfo info(filePath);
    const QString name = attachmentName.isEmpty() ? info.fileName() : attachmentName;
    const bool pdf = info.suffix().compare(QLatin1String("pdf"), Qt::CaseInsensitive) == 0;
    mail.subject = convertPdf && pdf ? QStringLiteral("convert") : QFileInfo(name).completeBaseName();
    mail.body = QStringLiteral("Sent by libkeeper.");
    MailAttachment attachment;
    attachment.fileName = name;
    attachment.filePath = filePath;
    attachment.mimeType = SmtpMailer::mimeTypeForFileName(name);
    mail.attachments << attachment;
    return mail;
}

} // namespace Kindle
