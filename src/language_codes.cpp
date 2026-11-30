#include "language_codes.h"

#include <QHash>
#include <QRegularExpression>

namespace LanguageCodes {
namespace {

const QHash<QString, QStringList> &table()
{
    static const QHash<QString, QStringList> codes{
        {QStringLiteral("ru"), {QStringLiteral("rus"), QStringLiteral("ру"), QStringLiteral("рус"), QStringLiteral("русский")}},
        {QStringLiteral("uk"), {QStringLiteral("ua"), QStringLiteral("ukr"), QStringLiteral("укр"), QStringLiteral("украинский"),
                                QStringLiteral("українська")}},
        {QStringLiteral("be"), {QStringLiteral("bel"), QStringLiteral("by"), QStringLiteral("бел"), QStringLiteral("беларуская"),
                                QStringLiteral("белорусский")}},
        {QStringLiteral("bg"), {QStringLiteral("bul"), QStringLiteral("бг"), QStringLiteral("болг"), QStringLiteral("български"),
                                QStringLiteral("болгарский")}},
        {QStringLiteral("en"), {QStringLiteral("eng"), QStringLiteral("англ"), QStringLiteral("английский")}},
        {QStringLiteral("es"), {QStringLiteral("sp"), QStringLiteral("spa"), QStringLiteral("esp"), QStringLiteral("исп"),
                                QStringLiteral("испанский")}},
        {QStringLiteral("pl"), {QStringLiteral("pol"), QStringLiteral("польский")}},
        {QStringLiteral("de"), {QStringLiteral("ger"), QStringLiteral("deu"), QStringLiteral("нем"), QStringLiteral("немецкий")}},
        {QStringLiteral("fr"), {QStringLiteral("fre"), QStringLiteral("fra"), QStringLiteral("фр"), QStringLiteral("французский")}},
        {QStringLiteral("it"), {QStringLiteral("ita")}},
        {QStringLiteral("cs"), {QStringLiteral("cz"), QStringLiteral("cze"), QStringLiteral("ces")}},
        {QStringLiteral("sk"), {QStringLiteral("slo"), QStringLiteral("slk")}},
        {QStringLiteral("lv"), {QStringLiteral("lav")}},
        {QStringLiteral("lt"), {QStringLiteral("lit")}},
        {QStringLiteral("et"), {QStringLiteral("est")}},
        {QStringLiteral("nl"), {QStringLiteral("dut"), QStringLiteral("nld")}},
        {QStringLiteral("hu"), {QStringLiteral("hun")}},
        {QStringLiteral("ro"), {QStringLiteral("rum"), QStringLiteral("ron")}},
        {QStringLiteral("pt"), {QStringLiteral("por")}},
        {QStringLiteral("sv"), {QStringLiteral("swe")}},
        {QStringLiteral("fi"), {QStringLiteral("fin")}},
        {QStringLiteral("da"), {QStringLiteral("dan")}},
        {QStringLiteral("el"), {QStringLiteral("gr"), QStringLiteral("gre"), QStringLiteral("ell")}},
        {QStringLiteral("sr"), {QStringLiteral("srp"), QStringLiteral("scc")}},
        {QStringLiteral("hr"), {QStringLiteral("hrv"), QStringLiteral("scr")}},
        {QStringLiteral("tr"), {QStringLiteral("tur")}},
        {QStringLiteral("kk"), {QStringLiteral("kaz")}},
        {QStringLiteral("tt"), {QStringLiteral("tat")}},
        {QStringLiteral("zh"), {QStringLiteral("chi"), QStringLiteral("zho"), QStringLiteral("cn")}},
        {QStringLiteral("ja"), {QStringLiteral("jp"), QStringLiteral("jpn")}},
        {QStringLiteral("he"), {QStringLiteral("heb"), QStringLiteral("iw")}},
        {QStringLiteral("id"), {QStringLiteral("in"), QStringLiteral("ind")}},
        {QStringLiteral("la"), {QStringLiteral("lat")}},
        {QStringLiteral("eo"), {QStringLiteral("epo")}},
    };
    return codes;
}

} // namespace

QString canonical(const QString &languageLc)
{
    const QString value = languageLc.trimmed();
    const auto &codes = table();
    for (auto it = codes.cbegin(); it != codes.cend(); ++it) {
        if (it.value().contains(value)) {
            return it.key();
        }
    }
    // "ru-ru", "en_us": the two-letter code with a region.
    static const QRegularExpression withRegion(QStringLiteral("^([a-z]{2})[-_].+$"));
    const auto match = withRegion.match(value);
    return match.hasMatch() ? match.captured(1) : value;
}

QStringList aliases(const QString &code)
{
    return table().value(code);
}

} // namespace LanguageCodes
