// libkeeper-web: copy books to an e-reader connected to this computer (Chrome / Edge File System
// Access API). The reader's folder is chosen once and remembered in this browser (IndexedDB); its
// kind decides where books go and in which format, as in the desktop app (src/reader_devices.cpp):
// Kindle gets AZW3, Kobo KEPUB, PocketBook FB2 as it is, others EPUB. Conversions are made by the
// server (/api/books/{id}/convert/{target}). Shown only where the API exists (secure contexts:
// HTTPS or localhost).
(function () {
  "use strict";
  var supported = typeof window.showDirectoryPicker === "function";

  // Where books go (first existing folder, else `fallback` is created; "" = the folder itself),
  // the formats the device reads (best first), and what EPUB/FB2 become when it has none of them.
  var KINDS = {
    kindle: { name: "Kindle", folders: ["documents"], fallback: "documents",
              formats: ["azw3", "mobi", "pdf", "txt"], convert: "azw3" },
    kobo: { name: "Kobo", folders: [], fallback: "",
            formats: ["epub", "pdf", "mobi", "rtf", "txt"], convert: "kepub", kepubFirst: true },
    pocketbook: { name: "PocketBook", folders: ["Books", "books"], fallback: "",
                  formats: ["fb2", "epub", "pdf", "djvu", "mobi", "azw3", "docx", "doc", "rtf", "chm", "txt"],
                  convert: "epub" },
    nook: { name: "Nook", folders: ["my documents", "My Files", "NOOK/My Books", "NOOK/My Files"], fallback: "NOOK",
            formats: ["epub", "pdf"], convert: "epub" },
    sony: { name: "Sony Reader", folders: ["Sony_Reader/media/books", "database/media/books"], fallback: "",
            formats: ["epub", "pdf", "rtf", "txt"], convert: "epub" },
    android: { name: "Android", folders: ["Books", "eBooks", "Documents"], fallback: "Books",
               formats: ["epub", "fb2", "pdf", "djvu", "mobi", "azw3", "docx", "rtf", "doc", "chm", "txt"],
               convert: "epub" },
    generic: { name: null, folders: [], fallback: "", formats: [], convert: "" }
  };
  var KIND_ORDER = ["kindle", "kobo", "pocketbook", "android", "nook", "sony", "generic"];

  // ---- remembered reader (IndexedDB; handles can be stored there, not in localStorage)
  function db() {
    return new Promise(function (resolve, reject) {
      var r = indexedDB.open("libkeeper-web", 1);
      r.onupgradeneeded = function () { r.result.createObjectStore("kv"); };
      r.onsuccess = function () { resolve(r.result); };
      r.onerror = function () { reject(r.error); };
    });
  }
  async function load() {
    try {
      var d = await db();
      return await new Promise(function (resolve) {
        var q = d.transaction("kv").objectStore("kv").get("reader");
        q.onsuccess = function () { resolve(q.result || null); };
        q.onerror = function () { resolve(null); };
      });
    } catch (e) { return null; }
  }
  async function save(value) {
    try {
      var d = await db();
      var t = d.transaction("kv", "readwrite");
      t.objectStore("kv").put(value, "reader");
    } catch (e) { /* remembered for this page only */ }
  }

  // ---- folders
  async function dirAt(root, path, create) {
    var dir = root;
    var parts = path.split("/").filter(Boolean);
    for (var i = 0; i < parts.length; i++) dir = await dir.getDirectoryHandle(parts[i], { create: !!create });
    return dir;
  }
  async function hasDir(root, path) {
    try { await dirAt(root, path); return true; } catch (e) { return false; }
  }
  async function hasFile(root, path) {
    var i = path.lastIndexOf("/");
    try { await (await dirAt(root, path.slice(0, i))).getFileHandle(path.slice(i + 1)); return true; }
    catch (e) { return false; }
  }

  // ReaderDevices::identify: the folders the device has. A Kindle's own "documents" folder
  // (picked when the browser refuses the drive itself) counts as a Kindle too.
  async function identify(root) {
    if (await hasDir(root, ".kobo")) return "kobo";
    if (await hasDir(root, "documents") && await hasDir(root, "system")) return "kindle";
    if (await hasDir(root, "system/config") || await hasDir(root, "system/profiles")
        || await hasFile(root, "system/explorer-3/explorer-3.db")) return "pocketbook";
    if (await hasDir(root, "NOOK") || await hasDir(root, "my documents")) return "nook";
    if (await hasDir(root, "database/media/books") || await hasDir(root, "Sony_Reader/media/books")) return "sony";
    if (await hasDir(root, "Android") || await hasDir(root, "Download")) return "android";
    if (root.name === "documents") return "kindle";
    return "generic";
  }

  // Is `root` the device's top folder (with the books folder below it), or the books folder itself?
  async function booksFolder(root, kind) {
    var k = KINDS[kind];
    if (kind === "kindle" && root.name === "documents" && !(await hasDir(root, "documents"))) return root;
    for (var i = 0; i < k.folders.length; i++) {
      if (await hasDir(root, k.folders[i])) return dirAt(root, k.folders[i]);
    }
    return k.fallback ? dirAt(root, k.fallback, true) : root;
  }

  // ---- which file of a book goes, and as what (MainWindow::sendToDevice)
  function plan(book, kind, canConvert) {
    var k = KINDS[kind];
    var files = book.files && book.files.length ? book.files : [];
    var byFormat = function (f) { return files.find(function (x) { return x.format === f; }); };
    var source = byFormat("epub") || byFormat("fb2");
    var converted = function (target) {
      return { url: book.base + "/api/books/" + book.id + "/convert/" + target, format: target };
    };
    if (!k.formats.length) return files.length ? { url: files[0].download_url, format: files[0].format } : null;
    if (k.kepubFirst && source && canConvert) return converted("kepub");
    // A page-image format (PDF, DjVu) only when there is no EPUB or FB2 to convert: reflowable
    // text reads better on a small screen.
    var convertible = !!(k.convert && source && canConvert);
    for (var i = 0; i < k.formats.length; i++) {
      if (convertible && (k.formats[i] === "pdf" || k.formats[i] === "djvu")) continue;
      var f = byFormat(k.formats[i]);
      if (f) return { url: f.download_url, format: f.format };
    }
    if (k.convert && source && canConvert) return converted(k.convert);
    return null;
  }

  // ReaderDevices::deviceFileName: "Author - Series N - Title.ext", safe on FAT/exFAT.
  function clean(text, max) {
    text = String(text || "").replace(/[\\/:*?"<>|\x00-\x1f]/g, "_").replace(/\s+/g, " ").trim();
    text = text.replace(/[. ]+$/, "");
    return text.slice(0, max).trim();
  }
  function fileName(book, format) {
    var author = clean(book.authors && book.authors.length ? book.authors[0].name : book.author, 60);
    var title = clean(book.title, 100) || "book";
    if (book.series_number > 0 && book.series) title = clean(book.series, 40) + " " + book.series_number + " - " + title;
    return (author ? author + " - " + title : title) + "." + (format === "kepub" ? "kepub.epub" : format);
  }

  // ---- Kindle home-screen cover (ReaderDevices::writeKindleThumbnail): without it sideloaded
  // AZW3/MOBI books often lose their covers.
  function exth(bytes, wanted) {
    var v = new DataView(bytes.buffer, bytes.byteOffset, bytes.byteLength);
    var u32 = function (at) { return at + 4 <= bytes.length ? v.getUint32(at) : 0; };
    var str = function (at, n) { return String.fromCharCode.apply(null, bytes.subarray(at, at + n)); };
    if (bytes.length < 86) return null;
    var r0 = u32(78);
    if (r0 + 132 > bytes.length || str(r0 + 16, 4) !== "MOBI" || !(u32(r0 + 128) & 0x40)) return null;
    var at = r0 + 16 + u32(r0 + 20);
    if (str(at, 4) !== "EXTH") return null;
    var count = u32(at + 8);
    at += 12;
    for (var i = 0; i < count && at + 8 <= bytes.length; i++) {
      var type = u32(at), len = u32(at + 4);
      if (len < 8) break;
      if (type === wanted) return str(at + 8, len - 8);
      at += len;
    }
    return null;
  }
  async function kindleThumbnail(root, bytes, coverUrl) {
    var asin = exth(bytes, 113) || exth(bytes, 504);
    if (!asin || !/^[\w-]+$/.test(asin)) return;
    var type = exth(bytes, 501) || "EBOK";
    if (!/^\w+$/.test(type)) type = "EBOK";
    var r = await fetch(coverUrl, { credentials: "same-origin" });
    if (!r.ok) return;
    var img = await createImageBitmap(await r.blob());
    var h = 500, w = Math.max(1, Math.round(img.width * h / img.height));
    var canvas = document.createElement("canvas");
    canvas.width = w; canvas.height = h;
    var g = canvas.getContext("2d");
    g.fillStyle = "#fff"; g.fillRect(0, 0, w, h);
    g.drawImage(img, 0, 0, w, h);
    var jpeg = await new Promise(function (resolve) { canvas.toBlob(resolve, "image/jpeg", 0.9); });
    if (!jpeg) return;
    var dir = await dirAt(root, "system/thumbnails", true);
    var out = await (await dir.getFileHandle("thumbnail_" + asin + "_" + type + "_portrait.jpg", { create: true })).createWritable();
    await out.write(jpeg);
    await out.close();
  }

  // ---- UI
  function msgs(box) {
    try { return JSON.parse(box.getAttribute("data-msgs") || "{}"); } catch (e) { return {}; }
  }
  function say(box, text, cls) {
    var out = box.querySelector("output");
    out.textContent = text;
    out.className = cls || "";
  }
  function kindName(kind, m) { return KINDS[kind].name || m.other; }

  var reader = null;  // {handle, kind, auto}: the remembered reader

  function showTarget(box) {
    var m = msgs(box);
    var span = box.querySelector(".device-target");
    span.textContent = "";
    if (!reader) return;
    var sel = document.createElement("select");
    sel.setAttribute("aria-label", m.kind);
    sel.title = m.kind;
    KIND_ORDER.forEach(function (k) {
      var o = document.createElement("option");
      o.value = k;
      o.textContent = (k === reader.auto ? "✓ " : "") + kindName(k, m);
      if (k === reader.kind) o.selected = true;
      sel.appendChild(o);
    });
    sel.addEventListener("change", function () {
      reader.kind = sel.value;
      save(reader);
      refreshAll();
    });
    var name = document.createElement("span");
    name.className = "device-folder";
    name.textContent = reader.handle.name + " ";
    var change = document.createElement("button");
    change.type = "button";
    change.className = "linkish";
    change.textContent = m.change;
    change.title = m.pick_hint;
    change.addEventListener("click", function () { choose(box).catch(function (e) { fail(box, e); }); });
    span.append(name, sel, " ", change);
  }
  function refreshAll() {
    document.querySelectorAll(".device").forEach(showTarget);
  }

  async function use(handle) {
    var auto = await identify(handle);
    reader = { handle: handle, kind: auto, auto: auto };
    await save(reader);
    refreshAll();
  }
  async function choose(box) {
    var handle = await window.showDirectoryPicker({ id: "libkeeper-reader", mode: "readwrite" });
    await use(handle);
    return reader;
  }

  async function ready(box) {
    if (reader) {
      var p = await reader.handle.requestPermission({ mode: "readwrite" });
      if (p === "granted") {
        try { await reader.handle.values().next(); return reader; }  // still connected?
        catch (e) { say(box, msgs(box).gone, "error"); }
      }
    }
    return choose(box);
  }

  function fail(box, e) {
    if (e && e.name === "AbortError") { say(box, ""); return; }  // picker closed
    say(box, msgs(box).failed.replace("%1", (e && e.message) || String(e)), "error");
  }

  function selectedIds(box) {
    if (box.hasAttribute("data-book")) return [box.getAttribute("data-book")];
    var ids = [];
    document.querySelectorAll('#rows input[name="ids"]:checked').forEach(function (b) { ids.push(b.value); });
    return ids;
  }

  async function errorText(r) {
    var text = await r.text();
    try { return JSON.parse(text).error || text; } catch (e) { return text || String(r.status); }
  }

  async function copy(box) {
    var m = msgs(box);
    var ids = selectedIds(box);
    if (!ids.length) { say(box, m.select, "error"); return; }
    var dev = await ready(box);
    var base = box.getAttribute("data-base") || "";
    var canConvert = box.hasAttribute("data-convert");
    var dir = await booksFolder(dev.handle, dev.kind);
    var copied = [], skipped = [], failed = [];
    var button = box.querySelector(".device-copy");
    button.disabled = true;
    try {
      for (var i = 0; i < ids.length; i++) {
        say(box, m.copying.replace("%1", i + 1).replace("%2", ids.length));
        var r = await fetch(base + "/api/books/" + encodeURIComponent(ids[i]), { credentials: "same-origin" });
        if (!r.ok) { failed.push("#" + ids[i] + ": " + await errorText(r)); continue; }
        var book = await r.json();
        book.base = base;
        var job = plan(book, dev.kind, canConvert);
        if (!job) { skipped.push(book.title + " (" + (book.formats || [book.format]).join(", ") + ")"); continue; }
        try {
          var resp = await fetch(job.url, { credentials: "same-origin" });
          if (!resp.ok) throw new Error(await errorText(resp));
          var bytes = new Uint8Array(await resp.arrayBuffer());
          var name = fileName(book, job.format);
          var out = await (await dir.getFileHandle(name, { create: true })).createWritable();
          await out.write(bytes);
          await out.close();
          if (dev.kind === "kindle" && (job.format === "azw3" || job.format === "mobi") && dir !== dev.handle) {
            try { await kindleThumbnail(dev.handle, bytes, book.cover_url); } catch (e) { /* cover is optional */ }
          }
          copied.push(name);
        } catch (e) {
          failed.push(book.title + ": " + (e.message || e));
        }
      }
    } finally {
      button.disabled = false;
    }
    var lines = [];
    if (copied.length) lines.push(m.done.replace("%1", dev.handle.name).replace("%2", copied.length));
    if (skipped.length) lines.push(m.skipped.replace("%1", kindName(dev.kind, m)).replace("%2", skipped.join("; ")));
    if (failed.length) lines.push(m.failed.replace("%1", failed.join("; ")));
    say(box, lines.join(" "), copied.length && !failed.length && !skipped.length ? "ok" : "error");
    box.querySelector("output").title = copied.join("\n");
  }

  function init() {
    document.querySelectorAll(".device").forEach(function (box) {
      if (box.getAttribute("data-ready")) return;
      box.setAttribute("data-ready", "1");
      if (!supported) {
        // Book page only: say why the button is missing.
        var hint = box.querySelector(".device-hint");
        if (hint && box.hasAttribute("data-book")) {
          var m = msgs(box);
          hint.textContent = window.isSecureContext ? m.need_browser : m.need_https;
          box.hidden = false;
          box.querySelector(".device-copy").hidden = true;
        }
        return;
      }
      box.hidden = false;
      box.querySelector(".device-copy").addEventListener("click", function () {
        copy(box).catch(function (e) { box.querySelector(".device-copy").disabled = false; fail(box, e); });
      });
      // Dropping the reader's drive (from the file manager) works where the picker refuses a
      // drive's top folder (Windows).
      box.addEventListener("dragover", function (e) { e.preventDefault(); });
      box.addEventListener("drop", function (e) {
        var item = e.dataTransfer && e.dataTransfer.items && e.dataTransfer.items[0];
        if (!item || typeof item.getAsFileSystemHandle !== "function") return;
        e.preventDefault();
        item.getAsFileSystemHandle().then(function (h) {
          if (!h || h.kind !== "directory") return;
          return h.requestPermission({ mode: "readwrite" }).then(function (p) {
            if (p === "granted") return use(h);
          });
        }).catch(function (err) { fail(box, err); });
      });
      showTarget(box);
    });
  }

  if (supported) {
    load().then(function (r) {
      if (r && r.handle) { reader = r; refreshAll(); }
    });
  }
  document.addEventListener("DOMContentLoaded", init);
  document.addEventListener("htmx:afterSwap", init);
})();
