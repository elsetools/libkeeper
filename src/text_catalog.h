#pragma once

#include <QString>

enum class AppLanguage {
    English,
    Russian,
    Belarusian,
};

enum class AppTheme {
    System,
    Light,
    Dark,
};

class Strings {
public:
    static QString text(const QString &key, AppLanguage language);
    static QString languageLabel(AppLanguage language);
    static QString themeLabel(AppTheme theme, AppLanguage language);
    static AppLanguage languageFromCode(const QString &code);
    static QString languageCode(AppLanguage language);
    static AppTheme themeFromCode(const QString &code);
    static QString themeCode(AppTheme theme);
};
