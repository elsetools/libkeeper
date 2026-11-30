//! Other spellings of language codes met in libraries (INPX / FB2 `<lang>`): three-letter ISO 639-2
//! codes, wrong codes ("sp", "ua") and Russian words ("ру", "русский"). Same table as the desktop
//! app's `src/language_codes.cpp` (tests/contract.rs checks it). Lowercase, as `language_lc`.

pub const ALIASES: &[(&str, &[&str])] = &[
    ("ru", &["rus", "ру", "рус", "русский"]),
    ("uk", &["ua", "ukr", "укр", "украинский", "українська"]),
    ("be", &["bel", "by", "бел", "беларуская", "белорусский"]),
    ("bg", &["bul", "бг", "болг", "български", "болгарский"]),
    ("en", &["eng", "англ", "английский"]),
    ("es", &["sp", "spa", "esp", "исп", "испанский"]),
    ("pl", &["pol", "польский"]),
    ("de", &["ger", "deu", "нем", "немецкий"]),
    ("fr", &["fre", "fra", "фр", "французский"]),
    ("it", &["ita"]),
    ("cs", &["cz", "cze", "ces"]),
    ("sk", &["slo", "slk"]),
    ("lv", &["lav"]),
    ("lt", &["lit"]),
    ("et", &["est"]),
    ("nl", &["dut", "nld"]),
    ("hu", &["hun"]),
    ("ro", &["rum", "ron"]),
    ("pt", &["por"]),
    ("sv", &["swe"]),
    ("fi", &["fin"]),
    ("da", &["dan"]),
    ("el", &["gr", "gre", "ell"]),
    ("sr", &["srp", "scc"]),
    ("hr", &["hrv", "scr"]),
    ("tr", &["tur"]),
    ("kk", &["kaz"]),
    ("tt", &["tat"]),
    ("zh", &["chi", "zho", "cn"]),
    ("ja", &["jp", "jpn"]),
    ("he", &["heb", "iw"]),
    ("id", &["in", "ind"]),
    ("la", &["lat"]),
    ("eo", &["epo"]),
];

/// Native names of common languages, for the filter list.
const NAMES: &[(&str, &str)] = &[
    ("ru", "русский"),
    ("uk", "українська"),
    ("be", "беларуская"),
    ("bg", "български"),
    ("en", "English"),
    ("es", "español"),
    ("pl", "polski"),
    ("de", "Deutsch"),
    ("fr", "français"),
    ("it", "italiano"),
    ("cs", "čeština"),
    ("sk", "slovenčina"),
    ("lv", "latviešu"),
    ("lt", "lietuvių"),
    ("et", "eesti"),
    ("nl", "Nederlands"),
    ("hu", "magyar"),
    ("ro", "română"),
    ("pt", "português"),
    ("sv", "svenska"),
    ("fi", "suomi"),
    ("da", "dansk"),
    ("el", "Ελληνικά"),
    ("sr", "српски"),
    ("hr", "hrvatski"),
    ("tr", "Türkçe"),
    ("kk", "қазақ тілі"),
    ("tt", "татар"),
    ("zh", "中文"),
    ("ja", "日本語"),
    ("he", "עברית"),
    ("id", "Indonesia"),
    ("la", "Latina"),
    ("eo", "Esperanto"),
    ("no", "norsk"),
    ("ar", "العربية"),
    ("sq", "shqip"),
    ("uz", "oʻzbek"),
    ("az", "azərbaycan"),
    ("ka", "ქართული"),
    ("hy", "հայերեն"),
    ("vi", "Tiếng Việt"),
    ("ko", "한국어"),
    ("fa", "فارسی"),
    ("sl", "slovenščina"),
    ("mk", "македонски"),
    ("ga", "Gaeilge"),
    ("ca", "català"),
    ("eu", "euskara"),
    ("is", "íslenska"),
    ("cu", "церковнославянский"),
    ("ba", "башҡорт"),
    ("cv", "чӑваш"),
    ("ab", "аԥсуа"),
    ("ia", "interlingua"),
    ("sh", "srpskohrvatski"),
];

/// The usual code for another spelling ("sp" → "es", "български" → "bg", "ru-ru" → "ru"), else the
/// value itself.
pub fn canonical(language_lc: &str) -> String {
    let v = language_lc.trim();
    if let Some((code, _)) = ALIASES.iter().find(|(_, aliases)| aliases.contains(&v)) {
        return (*code).to_owned();
    }
    region_less(v).unwrap_or(v).to_owned()
}

/// "ru-ru" / "en_us" → "ru" / "en" (a two-letter code with a region or script).
fn region_less(v: &str) -> Option<&str> {
    let (code, rest) = v.split_once(['-', '_'])?;
    (code.len() == 2 && code.chars().all(|c| c.is_ascii_lowercase()) && !rest.is_empty()).then_some(code)
}

/// Every stored spelling that `canonical` maps to `code` is matched by: `code` itself, its aliases,
/// and `code-*` / `code_*`.
pub fn aliases(code: &str) -> &'static [&'static str] {
    ALIASES.iter().find(|(c, _)| *c == code).map(|(_, a)| *a).unwrap_or(&[])
}

/// "ru — русский" style label, or the code alone.
pub fn label(code: &str) -> String {
    match NAMES.iter().find(|(c, _)| *c == code) {
        Some((_, name)) => format!("{code} — {name}"),
        None => code.to_owned(),
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn spellings() {
        assert_eq!(canonical("sp"), "es");
        assert_eq!(canonical("ua"), "uk");
        assert_eq!(canonical("български"), "bg");
        assert_eq!(canonical("ру"), "ru");
        assert_eq!(canonical("ru-ru"), "ru");
        assert_eq!(canonical("en_us"), "en");
        assert_eq!(canonical("und"), "und");
        assert!(aliases("es").contains(&"sp"));
        assert_eq!(label("ru"), "ru — русский");
        assert_eq!(label("und"), "und");
    }
}
