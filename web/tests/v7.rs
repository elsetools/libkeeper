//! Converted downloads ("Convert to EPUB / KEPUB / AZW3 / MOBI", also in OPDS) and Send to
//! Kindle, both through the desktop binary (`libkeeper --convert`, `libkeeper --send-mail`).
mod common;

use std::path::{Path, PathBuf};

use axum::body::Body;
use axum::http::{header, Request, StatusCode};
use common::*;
use libkeeper_web::kindle::KindleConfig;
use libkeeper_web::{router, AppState};

/// A stand-in for the desktop binary: logs its arguments; `--convert` prints "CONVERTED:" and
/// its stdin; `--send-mail` copies the attachment and the password into `out/`.
fn fake_libkeeper(f: &Fixture, convert_body: &str) -> PathBuf {
    use std::os::unix::fs::PermissionsExt;
    let d = f.dir.path();
    std::fs::create_dir_all(d.join("out")).unwrap();
    let script = format!(
        "#!/bin/sh\nprintf '%s\\n' \"$*\" >> '{args}'\n\
         if [ \"$1\" = --convert ]; then {convert_body}; fi\n\
         if [ \"$1\" = --send-mail ]; then for a; do last=\"$a\"; done; cp \"$last\" '{out}/'; \
         printf '%s' \"$last\" > '{out}/path'; printf '%s' \"$LIBKEEPER_SMTP_PASSWORD\" > '{out}/password'; \
         echo 'DONE sent=1'; exit 0; fi\nexit 9\n",
        args = d.join("args.txt").display(),
        out = d.join("out").display(),
    );
    let p = d.join("fake-libkeeper");
    std::fs::write(&p, script).unwrap();
    std::fs::set_permissions(&p, std::fs::Permissions::from_mode(0o755)).unwrap();
    p
}

const ECHO: &str = "printf 'CONVERTED:'; cat; exit 0";

fn args_log(f: &Fixture) -> String {
    std::fs::read_to_string(f.dir.path().join("args.txt")).unwrap_or_default()
}

/// Books with only a PDF and only a DjVu file.
fn add_pdf_and_djvu(f: &Fixture) -> (i64, i64) {
    std::fs::write(f.lib.join("plain/manual.pdf"), b"%PDF-1.4 test").unwrap();
    std::fs::write(f.lib.join("plain/atlas.djvu"), b"AT&TFORM test").unwrap();
    let conn = writable(&f.db);
    let pdf = insert(&conn, &B { title: "Manual", authors: &["Writer One"], archive: "plain/manual.pdf".into(), format: "pdf", ..Default::default() });
    let djvu = insert(&conn, &B { title: "Atlas", authors: &["Writer Two"], archive: "plain/atlas.djvu".into(), format: "djvu", ..Default::default() });
    (pdf, djvu)
}

fn with_converter(f: &Fixture, bin: &Path) -> axum::Router {
    let mut c = config(f);
    c.converter = Some(bin.to_owned());
    router(AppState::new(c).unwrap())
}

fn war_fb2(f: &Fixture) -> Vec<u8> {
    f.files.iter().find(|(id, _)| *id == f.ids["war"]).map(|(_, d)| d.clone()).expect("war file")
}

#[tokio::test]
async fn converted_downloads() {
    let f = fixture();
    let (pdf, _) = add_pdf_and_djvu(&f);
    let bin = fake_libkeeper(&f, ECHO);
    let app = with_converter(&f, &bin);
    let war = f.ids["war"];

    let r = get(&app, &format!("/api/books/{war}/convert/kepub")).await;
    assert_eq!(r.status, StatusCode::OK, "{}", r.text());
    assert_eq!(r.header("content-type").as_deref(), Some("application/kepub+zip"));
    let cd = r.header("content-disposition").unwrap();
    assert!(cd.contains(&format!("filename=\"{war}.kepub.epub\"")), "{cd}");
    let mut expected = b"CONVERTED:".to_vec();
    expected.extend(war_fb2(&f));
    assert_eq!(r.body, expected);
    // The book file goes in on stdin; the library metadata goes along.
    let args = args_log(&f);
    assert!(args.starts_with("--convert - - --from fb2 --to kepub --title Война и мир --author "), "{args}");

    assert_eq!(get(&app, &format!("/api/books/{war}/convert/docx")).await.status, StatusCode::BAD_REQUEST);
    assert_eq!(get(&app, &format!("/api/books/{pdf}/convert/epub")).await.status, StatusCode::BAD_REQUEST);
    assert_eq!(get(&app, "/api/books/999999/convert/epub").await.status, StatusCode::NOT_FOUND);

    // Book page and OPDS offer the converted formats (not for a PDF-only book).
    let page = get(&app, &format!("/book/{war}")).await.text();
    for t in ["epub", "kepub", "azw3", "mobi"] {
        assert!(page.contains(&format!("/api/books/{war}/convert/{t}\"")), "{t}: {page}");
    }
    assert!(!get(&app, &format!("/book/{pdf}")).await.text().contains("/convert/"));

    // The EPUB Send to Kindle would get, for Amazon's upload page.
    assert!(page.contains(&format!("/api/books/{war}/convert/kindle\"")), "{page}");
    assert!(page.contains("href=\"https://www.amazon.com/sendtokindle\""), "{page}");
    let r = get(&app, &format!("/api/books/{war}/convert/kindle")).await;
    assert_eq!(r.status, StatusCode::OK, "{}", r.text());
    assert_eq!(r.header("content-type").as_deref(), Some(libkeeper_web::api::EPUB_MIME));
    assert!(r.header("content-disposition").unwrap().contains(&format!("filename=\"{war}.epub\"")));
    let args = args_log(&f);
    let line = args.lines().last().unwrap();
    assert!(line.starts_with("--convert - - --from fb2 --to epub ") && line.ends_with("--for-kindle"), "{line}");

    let opds = get(&app, "/opds/search?q=%D0%92%D0%BE%D0%B9%D0%BD%D0%B0").await.text();
    assert!(opds.contains(&format!("href=\"/api/books/{war}/convert/azw3\"")), "{opds}");
    assert!(opds.contains("type=\"application/kepub+zip\""), "{opds}");

    // Without a converter: nothing offered, the URL answers 404.
    let plain = app_without_converter(&f);
    assert_eq!(get(&plain, &format!("/api/books/{war}/convert/epub")).await.status, StatusCode::NOT_FOUND);
    let plain_page = get(&plain, &format!("/book/{war}")).await.text();
    assert!(!plain_page.contains("/convert/") && !plain_page.contains("sendtokindle"));
    assert!(!get(&plain, "/opds/search?q=%D0%92%D0%BE%D0%B9%D0%BD%D0%B0").await.text().contains("/convert/"));
}

fn app_without_converter(f: &Fixture) -> axum::Router {
    router(AppState::new(config(f)).unwrap())
}

#[tokio::test]
async fn converter_errors() {
    let f = fixture();
    let bin = fake_libkeeper(&f, "cat > /dev/null; echo 'ERROR Not an FB2 book (no <body>)' >&2; exit 1");
    let app = with_converter(&f, &bin);
    let r = get(&app, &format!("/api/books/{}/convert/epub", f.ids["war"])).await;
    assert_eq!(r.status, StatusCode::UNPROCESSABLE_ENTITY);
    assert!(r.text().contains("Not an FB2 book"), "{}", r.text());

    let app = with_converter(&f, Path::new("/nonexistent/libkeeper"));
    let r = get(&app, &format!("/api/books/{}/convert/epub", f.ids["war"])).await;
    assert_eq!(r.status, StatusCode::SERVICE_UNAVAILABLE);
}

fn kindle_config() -> KindleConfig {
    KindleConfig {
        smtp_host: "smtp.example".into(),
        smtp_user: Some("me".into()),
        smtp_password: Some("app-password".into()),
        from: "me@example.com".into(),
        to: vec!["a@kindle.com".into(), "b@kindle.com".into()],
        ..Default::default()
    }
}

fn post_form(uri: &str, body: &str, htmx: bool) -> Request<Body> {
    let mut r = Request::post(uri).header(header::CONTENT_TYPE, "application/x-www-form-urlencoded");
    if htmx {
        r = r.header("hx-request", "true");
    }
    r.body(Body::from(body.to_owned())).unwrap()
}

#[tokio::test]
async fn send_to_kindle() {
    let f = fixture();
    let (pdf, djvu) = add_pdf_and_djvu(&f);
    let bin = fake_libkeeper(&f, ECHO);
    let mut c = config(&f);
    c.converter = Some(bin);
    c.kindle = Some(kindle_config());
    let app = router(AppState::new(c).unwrap());
    let war = f.ids["war"];
    let out = f.dir.path().join("out");

    // Book page: the form with both addresses.
    let page = get(&app, &format!("/book/{war}")).await.text();
    assert!(page.contains(&format!("action=\"/book/{war}/kindle\"")), "{page}");
    assert!(page.contains("b@kindle.com"));
    assert!(!get(&app, &format!("/book/{djvu}")).await.text().contains("/kindle\""), "DjVu cannot be sent");

    // FB2 → converted to EPUB, sent to address #1 with the configured SMTP settings.
    let r = send(&app, post_form(&format!("/book/{war}/kindle"), "to=1", true)).await;
    assert_eq!(r.status, StatusCode::OK);
    assert!(r.text().contains("Sent to b@kindle.com"), "{}", r.text());
    let args = args_log(&f);
    let mail = args.lines().find(|l| l.starts_with("--send-mail")).expect("mail sent");
    assert!(
        mail.starts_with("--send-mail --host smtp.example --port 587 --security starttls --from me@example.com --to b@kindle.com --user me "),
        "{mail}"
    );
    let attached = std::fs::read_to_string(out.join("path")).unwrap();
    assert!(attached.ends_with(".epub"), "{attached}");
    let convert = args.lines().find(|l| l.starts_with("--convert - - --from fb2 --to epub")).expect("converted");
    assert!(convert.ends_with("--for-kindle"), "Send to Kindle EPUBs are prepared for Kindle: {convert}");
    assert!(!Path::new(&attached).exists(), "temporary file removed");
    let name = Path::new(&attached).file_name().unwrap().to_owned();
    let mut expected = b"CONVERTED:".to_vec();
    expected.extend(war_fb2(&f));
    assert_eq!(std::fs::read(out.join(&name)).unwrap(), expected);
    assert_eq!(std::fs::read_to_string(out.join("password")).unwrap(), "app-password");

    // A PDF goes as it is (JSON API, default address #0).
    let r = send(&app, post_form(&format!("/api/books/{pdf}/kindle"), "", false)).await;
    assert_eq!(r.status, StatusCode::OK, "{}", r.text());
    assert_eq!(r.json()["sent_to"], "a@kindle.com");
    assert!(std::fs::read_to_string(out.join("path")).unwrap().ends_with("Writer One - Manual.pdf"));

    // Only configured addresses; formats Amazon does not take are refused.
    assert_eq!(send(&app, post_form(&format!("/api/books/{war}/kindle"), "to=2", false)).await.status, StatusCode::BAD_REQUEST);
    assert_eq!(send(&app, post_form(&format!("/api/books/{war}/kindle"), "to=b@evil.com", false)).await.status, StatusCode::BAD_REQUEST);
    assert_eq!(send(&app, post_form(&format!("/api/books/{djvu}/kindle"), "", false)).await.status, StatusCode::UNPROCESSABLE_ENTITY);

    // Not configured: no form, 404.
    let plain = app_without_converter(&f);
    assert!(!get(&plain, &format!("/book/{war}")).await.text().contains("/kindle\""));
    assert_eq!(send(&plain, post_form(&format!("/api/books/{war}/kindle"), "", false)).await.status, StatusCode::NOT_FOUND);
}

#[tokio::test]
async fn kindle_failure_is_reported_and_config_checked() {
    let f = fixture();
    let bin = fake_libkeeper(&f, ECHO);
    // A mailer that fails like the real one does.
    std::fs::write(&bin, "#!/bin/sh\necho 'ERROR 535 authentication failed' >&2\nexit 1\n").unwrap();
    let mut c = config(&f);
    c.converter = Some(bin);
    c.kindle = Some(kindle_config());
    let app = router(AppState::new(c).unwrap());
    // Send a PDF so the converter is not needed.
    let (pdf, _) = add_pdf_and_djvu(&f);
    let r = send(&app, post_form(&format!("/book/{pdf}/kindle"), "to=0", true)).await;
    let mut req = post_form(&format!("/book/{pdf}/kindle"), "to=0", true);
    req.headers_mut().insert(header::COOKIE, "ui_lang=ru".parse().unwrap());
    let ru = send(&app, req).await;
    assert!(r.text().contains("Not sent: 535 authentication failed"), "{}", r.text());
    assert!(ru.text().contains("Не отправлено: 535 authentication failed"), "{}", ru.text());

    // [kindle] needs the binary and Kindle addresses.
    let mut c = config(&f);
    c.kindle = Some(kindle_config());
    assert!(c.validate().is_err());
    let mut c = config(&f);
    c.converter = Some("/bin/true".into());
    c.kindle = Some(KindleConfig { to: vec![], ..kindle_config() });
    assert!(c.validate().is_err());
}

/// With the real desktop binary (built in ../build), when present.
#[tokio::test]
async fn real_converter() {
    let bin = Path::new(env!("CARGO_MANIFEST_DIR")).join("../build/libkeeper");
    if !bin.exists() {
        eprintln!("skipped: {} not built", bin.display());
        return;
    }
    let f = fixture();
    let app = with_converter(&f, &bin);
    let war = f.ids["war"];
    let epub = get(&app, &format!("/api/books/{war}/convert/epub")).await;
    assert_eq!(epub.status, StatusCode::OK, "{}", epub.text());
    assert!(epub.body.starts_with(b"PK") && epub.body[30..].starts_with(b"mimetypeapplication/epub+zip"));
    let azw3 = get(&app, &format!("/api/books/{war}/convert/azw3")).await;
    assert_eq!(azw3.status, StatusCode::OK, "{}", azw3.text());
    assert_eq!(&azw3.body[60..68], b"BOOKMOBI");
}

/// "Copy to reader" (static/device.js): the book page and the list carry the hidden control with
/// what the script needs; the script is served and allowed by the CSP (same origin).
#[tokio::test]
async fn copy_to_reader_markup() {
    let f = fixture();
    let bin = fake_libkeeper(&f, ECHO);
    let app = with_converter(&f, &bin);
    let war = f.ids["war"];
    let page = get(&app, &format!("/book/{war}")).await.text();
    assert!(page.contains("<script src=\"/static/device.js\" defer>"), "{page}");
    assert!(page.contains(&format!("class=\"device\" hidden data-base=\"\" data-book=\"{war}\" data-convert=\"1\"")), "{page}");
    assert!(page.contains("&quot;copying&quot;:&quot;Copying %1 of %2…&quot;"), "{page}");
    let list = get(&app, "/").await.text();
    assert!(list.contains("class=\"device\" hidden data-base=\"\" data-convert=\"1\""), "{list}");
    // Without a converter the script copies files only as they are.
    let plain = get(&app_without_converter(&f), &format!("/book/{war}")).await.text();
    assert!(plain.contains(&format!("data-book=\"{war}\" data-msgs=")), "{plain}");
    let js = get(&app, "/static/device.js").await;
    assert_eq!(js.status, StatusCode::OK);
    assert!(js.header("content-type").unwrap().starts_with("text/javascript"));
    assert!(js.text().contains("showDirectoryPicker"));
}

/// Send to Kindle of an EPUB: written again by the converter (plain fonts, library metadata),
/// or sent as it is when the converter cannot read it.
#[tokio::test]
async fn kindle_epub_goes_through_converter() {
    let mut f = fixture();
    let id = add_v4_books(&mut f)["epub3"];
    let original = f.files.iter().find(|(i, _)| *i == id).map(|(_, d)| d.clone()).expect("epub3 file");
    let out = f.dir.path().join("out");
    let sent = || {
        let attached = std::fs::read_to_string(out.join("path")).unwrap();
        std::fs::read(out.join(Path::new(&attached).file_name().unwrap())).unwrap()
    };
    for (body, cleaned) in [(ECHO, true), ("cat > /dev/null; echo 'ERROR Cannot read' >&2; exit 1", false)] {
        let bin = fake_libkeeper(&f, body);
        let mut c = config(&f);
        c.converter = Some(bin);
        c.kindle = Some(kindle_config());
        let app = router(AppState::new(c).unwrap());
        let r = send(&app, post_form(&format!("/api/books/{id}/kindle"), "", false)).await;
        assert_eq!(r.status, StatusCode::OK, "{}", r.text());
        let args = args_log(&f);
        let line = args.lines().find(|l| l.starts_with("--convert - - --from epub --to epub")).expect("converted");
        assert!(line.ends_with("--for-kindle"), "{line}");
        let mut expected = if cleaned { b"CONVERTED:".to_vec() } else { Vec::new() };
        expected.extend(&original);
        assert_eq!(sent(), expected, "cleaned: {cleaned}");
    }
}
