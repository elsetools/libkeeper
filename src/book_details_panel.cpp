#include "book_details_panel.h"

#include "archive_scanner.h"
#include "book_content.h"
#include "book_database.h"
#include "genre_catalog.h"
#include "text_catalog.h"

#include "book_files.h"

#include <QCheckBox>
#include <QDesktopServices>
#include <QUrl>
#include <QCoreApplication>
#include <QHBoxLayout>
#include <QImage>
#include <QLabel>
#include <QListWidget>
#include <QLocale>
#include <QPixmap>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QScrollArea>
#include <QTextBrowser>
#include <QThread>
#include <QToolButton>
#include <QVBoxLayout>

namespace {
const int kCoverWidth = 220;

QString stars(int value)
{
    return value > 0 ? QString(value, QChar(0x2605)) + QString(5 - value, QChar(0x2606)) : QString();
}
} // namespace

BookDetailsPanel::BookDetailsPanel(const AppSettings &settings, QWidget *parent)
    : QWidget(parent)
    , m_settings(settings)
{
    auto *outer = new QVBoxLayout(this);
    outer->setContentsMargins(0, 0, 0, 0);
    auto *scroll = new QScrollArea(this);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    outer->addWidget(scroll);
    auto *content = new QWidget(scroll);
    scroll->setWidget(content);
    auto *layout = new QVBoxLayout(content);

    m_cover = new QLabel(content);
    m_cover->setAlignment(Qt::AlignCenter);
    m_cover->setMinimumHeight(60);
    m_title = new QLabel(content);
    m_title->setWordWrap(true);
    m_title->setTextInteractionFlags(Qt::TextSelectableByMouse);
    QFont titleFont = m_title->font();
    titleFont.setBold(true);
    titleFont.setPointSizeF(titleFont.pointSizeF() * 1.15);
    m_title->setFont(titleFont);
    m_info = new QLabel(content);
    m_info->setWordWrap(true);
    m_info->setTextFormat(Qt::RichText);
    m_info->setOpenExternalLinks(false);
    connect(m_info, &QLabel::linkActivated, this, [this](const QString &link) {
        if (link.startsWith(QStringLiteral("libkeeper-format:"))) {
            const int index = link.mid(14).toInt();
            if (index >= 0 && index < m_formats.size()) {
                BookRecord file = m_formats.at(index);
                file.collection = m_record.collection;
                emit openFormatRequested(file);
            }
        } else if (link.startsWith(QStringLiteral("libkeeper-genre:"))) {
            emit applyGenreRequested(link.mid(13));
        } else {
            QDesktopServices::openUrl(QUrl(link));
        }
    });
    m_info->setTextInteractionFlags(Qt::TextBrowserInteraction);
    m_annotation = new QTextBrowser(content);
    m_annotation->setMinimumHeight(120);

    auto *ratingRow = new QHBoxLayout;
    m_ratingLabel = new QLabel(content);
    ratingRow->addWidget(m_ratingLabel);
    for (int i = 1; i <= 5; ++i) {
        auto *star = new QToolButton(content);
        star->setAutoRaise(true);
        star->setText(QString(QChar(0x2606)));
        connect(star, &QToolButton::clicked, this, [this, i]() {
            // Clicking the current rating again clears it.
            setRating(m_database && m_database->userData(m_record.bookKey).rating == i ? 0 : i);
        });
        m_stars << star;
        ratingRow->addWidget(star);
    }
    ratingRow->addStretch();
    m_readCheck = new QCheckBox(content);
    connect(m_readCheck, &QCheckBox::toggled, this, [this](bool read) {
        if (m_updating || !m_database || m_record.bookKey.isEmpty()) {
            return;
        }
        m_database->setRead({m_record.bookKey}, read, nullptr);
        emit userDataChanged();
    });

    m_groupsLabel = new QLabel(content);
    m_groups = new QListWidget(content);
    m_groups->setMaximumHeight(110);
    connect(m_groups, &QListWidget::itemChanged, this, [this](QListWidgetItem *item) {
        if (m_updating || !m_database || m_record.bookKey.isEmpty()) {
            return;
        }
        const int groupId = item->data(Qt::UserRole).toInt();
        if (item->checkState() == Qt::Checked) {
            m_database->addToGroup(groupId, {m_record.bookKey}, nullptr);
        } else {
            m_database->removeFromGroup(groupId, {m_record.bookKey}, nullptr);
        }
        emit userDataChanged();
    });

    m_reviewLabel = new QLabel(content);
    m_review = new QPlainTextEdit(content);
    m_review->setMaximumHeight(110);
    m_saveReview = new QPushButton(content);
    connect(m_saveReview, &QPushButton::clicked, this, &BookDetailsPanel::saveReview);

    auto *buttons = new QHBoxLayout;
    m_openButton = new QPushButton(content);
    m_editButton = new QPushButton(content);
    buttons->addWidget(m_openButton);
    buttons->addWidget(m_editButton);
    buttons->addStretch();
    connect(m_openButton, &QPushButton::clicked, this, &BookDetailsPanel::openRequested);
    connect(m_editButton, &QPushButton::clicked, this, &BookDetailsPanel::editRequested);

    layout->addWidget(m_cover);
    layout->addWidget(m_title);
    layout->addLayout(buttons);
    layout->addWidget(m_info);
    layout->addWidget(m_annotation, 1);
    layout->addLayout(ratingRow);
    layout->addWidget(m_readCheck);
    layout->addWidget(m_groupsLabel);
    layout->addWidget(m_groups);
    layout->addWidget(m_reviewLabel);
    layout->addWidget(m_review);
    layout->addWidget(m_saveReview, 0, Qt::AlignRight);
    setMinimumWidth(kCoverWidth + 40);
    retranslate();
    clear();
}

QString BookDetailsPanel::t(const char *key) const
{
    return Strings::text(QString::fromLatin1(key), m_settings.language());
}

void BookDetailsPanel::setDatabase(BookDatabase *database)
{
    m_database = database;
    clear();
}

void BookDetailsPanel::retranslate()
{
    m_ratingLabel->setText(t("details.my_rating"));
    m_readCheck->setText(t("details.read"));
    m_groupsLabel->setText(t("details.groups"));
    m_reviewLabel->setText(t("details.review"));
    m_saveReview->setText(t("details.save_review"));
    m_openButton->setText(t("details.open"));
    m_editButton->setText(t("details.edit"));
    if (!m_record.bookKey.isEmpty()) {
        showBook(m_record);
    }
}

void BookDetailsPanel::clear()
{
    m_record = BookRecord();
    m_formats.clear();
    m_collectionName.clear();
    ++m_coverGeneration;
    m_cover->clear();
    m_cover->setVisible(false);
    m_title->setText(t("details.none"));
    m_info->clear();
    m_annotation->clear();
    m_groups->clear();
    m_review->clear();
    for (QWidget *widget : std::initializer_list<QWidget *>{m_readCheck, m_groups, m_review, m_saveReview, m_openButton,
                                                            m_editButton}) {
        widget->setEnabled(false);
    }
    for (QToolButton *star : std::as_const(m_stars)) {
        star->setEnabled(false);
        star->setText(QString(QChar(0x2606)));
    }
}

void BookDetailsPanel::showBook(const BookRecord &record)
{
    const bool sameBook = record.bookKey == m_record.bookKey && record.id == m_record.id;
    m_record = record;
    const AppLanguage language = m_settings.language();

    m_title->setText(QString(record.title).replace(QChar(0x1f), QStringLiteral(" › ")));
    QStringList lines;
    const auto row = [&](const char *key, const QString &value) {
        if (!value.isEmpty()) {
            lines << QStringLiteral("<b>%1:</b> %2").arg(t(key).toHtmlEscaped(), value);
        }
    };
    row("details.collection", m_collectionName.toHtmlEscaped());
    row("table.author", record.author.toHtmlEscaped());
    if (!record.series.isEmpty()) {
        row("details.series", record.seriesNumber > 0
                                  ? QStringLiteral("%1 #%2").arg(record.series.toHtmlEscaped()).arg(record.seriesNumber)
                                  : record.series.toHtmlEscaped());
    }
    row("table.genre", GenreCatalog::displayList(record.genre, language).toHtmlEscaped());
    if (record.genre.isEmpty() && !m_suggestions.isEmpty()) {
        QStringList links;
        for (const Suggestion &suggestion : std::as_const(m_suggestions)) {
            links << QStringLiteral("<a href=\"libkeeper-genre:%1\" title=\"%3\">%2</a>")
                         .arg(suggestion.code.toHtmlEscaped(), suggestion.name.toHtmlEscaped(),
                              suggestion.reason.toHtmlEscaped());
        }
        row("details.suggested_genre", links.join(QStringLiteral(" · ")));
    }
    row("table.year_publication", record.yearOfPublication > 0 ? QString::number(record.yearOfPublication) : QString());
    row("table.language", record.language.toHtmlEscaped());
    row("details.added", record.addedDate);
    row("details.also_in", m_alsoIn.toHtmlEscaped());
    row("details.text_hits", m_textHits);
    if (!record.openedAt.isEmpty()) {
        row("details.opened", record.openedAt.left(16).replace(QLatin1Char('T'), QLatin1Char(' ')));
    }
    if (m_formats.size() > 1) {
        // Every file of the book; a click opens that one.
        QStringList links;
        for (int i = 0; i < m_formats.size(); ++i) {
            const BookRecord &file = m_formats.at(i);
            links << QStringLiteral("<a href=\"libkeeper-format:%1\">%2</a>%3")
                         .arg(i)
                         .arg(file.format.toUpper(),
                              file.bookSize > 0 ? QStringLiteral(" (%1)").arg(QLocale().formattedDataSize(file.bookSize))
                                                : QString());
        }
        row("details.formats", links.join(QStringLiteral(" · ")));
    } else {
        row("details.format", record.bookSize > 0 ? QStringLiteral("%1, %2").arg(record.format.toUpper(),
                                                                                QLocale().formattedDataSize(record.bookSize))
                                                  : record.format.toUpper());
    }
    row("details.pages", record.pageCount > 0 ? QLocale().toString(record.pageCount) : QString());
    row("details.lib_rating", stars(record.libRate));
    if (!record.libId.isEmpty()) {
        row("details.librusec", QStringLiteral("<a href=\"http://lib.rus.ec/b/%1\">lib.rus.ec/b/%1</a>")
                                    .arg(record.libId.toHtmlEscaped()));
    }
    row("details.keywords", record.keywords.toHtmlEscaped());
    row("table.location", QStringLiteral("<small>%1</small>").arg(
                              (record.entryPath.isEmpty()
                                   ? record.archivePath
                                   : record.archivePath + QStringLiteral(" › ")
                                         + ArchiveScanner::displayEntryPath(record.entryPath))
                                  .toHtmlEscaped()));
    m_info->setText(lines.join(QStringLiteral("<br>")));
    m_annotation->setPlainText(record.annotation);

    for (QWidget *widget : std::initializer_list<QWidget *>{m_readCheck, m_groups, m_review, m_saveReview, m_openButton,
                                                            m_editButton}) {
        widget->setEnabled(m_database != nullptr);
    }
    for (QToolButton *star : std::as_const(m_stars)) {
        star->setEnabled(m_database != nullptr);
    }
    refreshUserData();
    if (!sameBook) {
        loadCover();
    }
}

void BookDetailsPanel::refreshUserData()
{
    if (!m_database || m_record.bookKey.isEmpty()) {
        return;
    }
    m_updating = true;
    const BookUserData data = m_database->userData(m_record.bookKey);
    for (int i = 0; i < m_stars.size(); ++i) {
        m_stars[i]->setText(QString(i < data.rating ? QChar(0x2605) : QChar(0x2606)));
    }
    m_readCheck->setChecked(data.read);
    m_readCheck->setToolTip(data.readDate);
    if (m_review->property("bookKey").toString() != m_record.bookKey) {
        m_review->setPlainText(data.review);
        m_review->setProperty("bookKey", m_record.bookKey);
    }
    m_groups->clear();
    for (const UserGroup &group : m_database->groups()) {
        auto *item = new QListWidgetItem(group.builtin ? t("group.favorites") : group.name, m_groups);
        item->setData(Qt::UserRole, group.id);
        item->setFlags(item->flags() | Qt::ItemIsUserCheckable);
        item->setCheckState(data.groupIds.contains(group.id) ? Qt::Checked : Qt::Unchecked);
    }
    m_updating = false;
}

void BookDetailsPanel::setRating(int rating)
{
    if (!m_database || m_record.bookKey.isEmpty()) {
        return;
    }
    m_database->setRating({m_record.bookKey}, rating, nullptr);
    refreshUserData();
    emit userDataChanged();
}

void BookDetailsPanel::saveReview()
{
    if (!m_database || m_record.bookKey.isEmpty()) {
        return;
    }
    m_database->setReview(m_record.bookKey, m_review->toPlainText(), nullptr);
    emit userDataChanged();
}

void BookDetailsPanel::loadCover()
{
    const quint64 generation = ++m_coverGeneration;
    m_cover->clear();
    m_cover->setVisible(false);
    const BookRecord record = m_record;
    QPointer<BookDetailsPanel> self(this);
    // Reading the book (often from a zip on an external drive) must not block the GUI.
    QThread *thread = QThread::create([self, record, generation]() {
        const QByteArray cover = BookFiles::coverBytes(record, 2 * kCoverWidth);
        QImage image;
        if (!cover.isEmpty()) {
            image.loadFromData(cover);
            if (!image.isNull() && image.width() > kCoverWidth) {
                image = image.scaledToWidth(kCoverWidth, Qt::SmoothTransformation);
            }
        }
        QMetaObject::invokeMethod(
            QCoreApplication::instance(),
            [self, image, generation]() {
                if (!self || self->m_coverGeneration != generation) {
                    return;
                }
                self->m_cover->setPixmap(QPixmap::fromImage(image));
                self->m_cover->setVisible(!image.isNull());
            },
            Qt::QueuedConnection);
    });
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    thread->start();
}
