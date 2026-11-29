#pragma once

#include <QByteArray>
#include <QList>
#include <QString>

// APNX: the page numbers file a Kindle reads for a sideloaded MOBI / AZW3 (calibre's
// devices/kindle/apnx.py format). Without one, "Go to page" and page numbers are missing.
// Pages are approximate, by the same model as the EPUB page list (EbookCleanup::addPageList):
// every document starts a page, then a page every 29 lines, a block taking ceil(characters / 68)
// lines.
namespace Apnx {

// Page starts (byte offsets) in the uncompressed book text (KF8 / MOBI markup).
QList<quint32> pagePositions(const QByteArray &html);

// The .apnx file for a MOBI / AZW3 file. Empty (with *error) when the file cannot be read.
QByteArray build(const QByteArray &mobiFile, QString *error = nullptr);

// Where a Kindle looks for it: "<folder>/<name>.sdr/<name>.apnx" (current Kindles: `sidecar`),
// else "<folder>/<name>.apnx".
QString sidecarPath(const QString &bookPath, bool sidecar);

} // namespace Apnx
