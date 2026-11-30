//! W9: searchKey must match the shared vectors in docs/search_key_vectors.json.

use libkeeper_web::search_key::search_key;

#[test]
fn search_key_matches_shared_vectors() {
    let path = concat!(env!("CARGO_MANIFEST_DIR"), "/../docs/search_key_vectors.json");
    let text = std::fs::read_to_string(path).expect("docs/search_key_vectors.json");
    let vectors: Vec<serde_json::Value> = serde_json::from_str(&text).unwrap();
    assert!(!vectors.is_empty());
    for v in &vectors {
        let input = v["input"].as_str().unwrap();
        let key = v["key"].as_str().unwrap();
        assert_eq!(search_key(input), key, "searchKey({input:?})");
        // Folding is idempotent.
        assert_eq!(search_key(key), key);
    }
}

/// UI strings shared with the desktop app (every key outside `web.*`) must match
/// src/text_catalog.cpp word for word in en/ru/be.
#[test]
fn shared_ui_strings_match_desktop_catalog() {
    let path = concat!(env!("CARGO_MANIFEST_DIR"), "/../src/text_catalog.cpp");
    let cpp = std::fs::read_to_string(path).expect("src/text_catalog.cpp");
    let block = |func: &str| -> std::collections::HashMap<String, String> {
        let start = cpp.find(&format!("{func}()")).unwrap_or_else(|| panic!("{func} not found"));
        let end = start + cpp[start..].find("return values;").unwrap();
        let mut map = std::collections::HashMap::new();
        for line in cpp[start..end].lines() {
            let line = line.trim();
            let Some(rest) = line.strip_prefix("{\"") else { continue };
            let Some((key, rest)) = rest.split_once("\", \"") else { continue };
            let Some(value) = rest.strip_suffix("\"},") else { continue };
            map.insert(key.to_owned(), value.replace("\\n", "\n").replace("\\\"", "\""));
        }
        map
    };
    let langs = [block("englishText"), block("russianText"), block("belarusianText")];
    let mut checked = 0;
    for (key, values) in libkeeper_web::i18n::entries() {
        if key.starts_with("web.") {
            continue;
        }
        for (i, lang) in langs.iter().enumerate() {
            let desktop = lang.get(*key).unwrap_or_else(|| panic!("{key} missing from text_catalog.cpp ({i})"));
            assert_eq!(desktop, values[i], "{key} [{}] differs from text_catalog.cpp", ["en", "ru", "be"][i]);
        }
        checked += 1;
    }
    assert!(checked >= 30, "only {checked} shared keys");
}

/// The language spellings table is the desktop's `src/language_codes.cpp`, entry for entry.
#[test]
fn language_aliases_match_desktop_table() {
    let path = concat!(env!("CARGO_MANIFEST_DIR"), "/../src/language_codes.cpp");
    let cpp = std::fs::read_to_string(path).expect("src/language_codes.cpp");
    let body = &cpp[cpp.find("codes{").expect("table")..];
    let body = &body[..body.find("};").expect("table end")];
    let literal = |s: &str| -> Vec<String> {
        s.split("QStringLiteral(\"").skip(1).map(|p| p[..p.find('"').unwrap()].to_owned()).collect()
    };
    let mut desktop: Vec<(String, Vec<String>)> = Vec::new();
    for entry in body.split("}},").filter(|e| e.contains("QStringLiteral")) {
        let mut words = literal(entry);
        let code = words.remove(0);
        desktop.push((code, words));
    }
    let web: Vec<(String, Vec<String>)> = libkeeper_web::languages::ALIASES
        .iter()
        .map(|(c, a)| ((*c).to_owned(), a.iter().map(|s| (*s).to_owned()).collect()))
        .collect();
    assert_eq!(web, desktop);
}
