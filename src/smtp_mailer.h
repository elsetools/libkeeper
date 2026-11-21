#pragma once

// Minimal blocking SMTP client (RFC 5321 + MIME) used for "Send to Kindle".
//
// SmtpMailer::send() runs its own local QEventLoop around a QSslSocket created in the calling
// thread, so it is safe to call from a worker thread (QtConcurrent::run, QThread) and needs no
// running event loop there. Calling it from the GUI thread works too but re-enters the event loop
// for the duration of the transfer; prefer a worker thread.
//
// Supported: implicit TLS (port 465), STARTTLS (port 587), plain (tests / local relays),
// AUTH PLAIN / AUTH LOGIN, SIZE pre-check, multi-line replies, per-step timeouts, streaming of
// large attachments (files are read and base64-encoded in chunks while writing).
// Not supported: OAuth2 (XOAUTH2), CRAM-MD5, PIPELINING, SMTPUTF8 addresses.

#include <QByteArray>
#include <QList>
#include <QString>
#include <QStringList>

#include <atomic>
#include <functional>

struct SmtpSettings {
    enum Security { StartTls, SslTls, None };

    QString host;
    int port = 587;
    Security security = StartTls;
    QString user;      // empty → no AUTH
    QString password;
    QString from;      // envelope sender and From: header (bare address, e.g. me@example.com)
    int timeoutMs = 60000; // per command / per stalled write; the reply to the end of DATA gets 5×
};

struct MailAttachment {
    QString fileName;  // shown to the recipient (may be non-ASCII); defaults to the file's name
    QString mimeType;  // empty → guessed from the file name (application/octet-stream fallback)
    QByteArray data;   // used when filePath is empty
    QString filePath;  // if set, the file is streamed from disk instead of using data
};

struct Mail {
    QString to;        // one address, or several separated by ',' or ';'
    QString subject;
    QString body;      // text/plain, UTF-8
    QList<MailAttachment> attachments;
};

namespace SmtpMailer {

using ProgressFn = std::function<void(qint64 sent, qint64 total)>;

// Sends the mail; blocks until the server accepted it (true) or something failed (false, *error
// gets a human-readable message that includes the server's reply text). progress is called from
// the calling thread with message bytes handed to the socket. Setting *cancel aborts the session.
bool send(const SmtpSettings &settings, const Mail &mail, QString *error, ProgressFn progress = {},
          const std::atomic<bool> *cancel = nullptr);

// "openssl (OpenSSL 3.0.13 30 Jan 2024)" or "none (no TLS backend: ...)" — for diagnostics.
QString tlsBackendDescription();
// QSslSocket::supportsSsl(): false means only SmtpSettings::None can work.
bool tlsAvailable();

// --- building blocks (public for tests and for previewing) ---

// RFC 2047 "B" encoded-word(s) for a header value; ASCII-only input is returned unchanged.
// Long values are split into several encoded-words (each ≤ 75 chars) joined with "\r\n ".
QByteArray encodeHeaderText(const QString &text);
// Content-Disposition parameters for a file name: filename="..." (RFC 2047 for non-ASCII, as most
// mail clients expect) plus filename*=UTF-8''... (RFC 2231, with continuations when long).
QByteArray dispositionFileNameParams(const QString &fileName);
// MIME type for a file name by extension (Kindle formats explicitly, QMimeDatabase otherwise).
QString mimeTypeForFileName(const QString &fileName);
// Builds the whole message (headers + MIME body, CRLF line ends, NOT dot-stuffed). Reads file
// attachments into memory — meant for tests / small mails; send() streams instead.
QByteArray buildMessage(const SmtpSettings &settings, const Mail &mail, QString *error);

} // namespace SmtpMailer

// Amazon "Send to Kindle" by e-mail (personal documents service), rules as of 2025-2026:
// - Address: <name>@kindle.com (also legacy @free.kindle.com, and @kindle.cn in China).
// - The sender address (SmtpSettings::from) must be on the user's "Approved Personal Document
//   E-mail List" (Amazon → Manage Your Content and Devices → Preferences → Personal Document
//   Settings), otherwise Amazon silently drops the mail (or replies with a rejection notice).
// - Accepted: EPUB, PDF, DOC, DOCX, RTF, TXT, HTM/HTML, JPEG/JPG, GIF, PNG, BMP.
//   MOBI/AZW/AZW3 are no longer accepted (MOBI support ended in 2022–2023); FB2 is not accepted
//   — convert to EPUB first.
// - Up to 25 attachments and 50 MB total per e-mail.
// - Subject "convert" asks Amazon to convert a PDF into Kindle format (reflowable text). For
//   other formats the subject is ignored (EPUB/DOCX/etc. are always converted).
namespace Kindle {

// Lower-case extensions without dot: epub, pdf, doc, docx, rtf, txt, htm, html, jpg, jpeg, gif, png, bmp.
QStringList acceptedFormats();
bool isAcceptedFile(const QString &fileName);
// True for name@kindle.com / name@free.kindle.com / name@kindle.cn (case-insensitive).
bool isKindleAddress(const QString &address);

inline constexpr qint64 kMaxMailBytes = 50LL * 1024 * 1024;
inline constexpr int kMaxAttachments = 25;

// A ready-to-send mail with one file attachment. convertPdf → subject "convert" (only for .pdf;
// ignored for other formats). attachmentName overrides the file name shown on the Kindle.
Mail makeMail(const QString &kindleAddress, const QString &filePath, bool convertPdf = false,
              const QString &attachmentName = {});

} // namespace Kindle

// Compatibility spellings requested by the integration plan.
inline QStringList kindleAcceptedFormats() { return Kindle::acceptedFormats(); }
inline bool isKindleAddress(const QString &address) { return Kindle::isKindleAddress(address); }
