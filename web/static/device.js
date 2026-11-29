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

  // ---- Kindle page numbers: the .apnx file (Apnx::build in the desktop app, same page model):
  // every document starts a page, then a page every 29 lines, a block taking ceil(chars / 68) lines.
  function palmdoc(src, out, at) {
    var i = 0;
    while (i < src.length) {
      var c = src[i++];
      if (c >= 1 && c <= 8) { for (var k = 0; k < c && i < src.length; k++) out[at++] = src[i++]; }
      else if (c < 0x80) out[at++] = c;
      else if (c >= 0xC0) { out[at++] = 32; out[at++] = c ^ 0x80; }
      else if (i < src.length) {
        c = (c << 8) | src[i++];
        var dist = (c >> 3) & 0x7FF, n = (c & 7) + 3;
        for (var j = 0; j < n; j++) { out[at] = out[at - dist]; at++; }
      }
    }
    return at;
  }
  function trailingSize(rec, flags) {
    var size = rec.length;
    for (var f = flags >> 1; f; f >>= 1) {
      if (!(f & 1)) continue;
      var v = 0;
      for (var i = Math.max(0, size - 4); i < size; i++) { if (rec[i] & 0x80) v = 0; v = (v << 7) | (rec[i] & 0x7F); }
      size -= Math.min(size, v);
    }
    if ((flags & 1) && size > 0) size -= Math.min(size, (rec[size - 1] & 3) + 1);
    return rec.length - size;
  }
  var BLOCK = /^(p|h[1-6]|li|div|blockquote|tr|br|dt|dd|pre|aside|section|figcaption|hr)$/;
  function pagePositions(t) {
    var pages = [0], lines = 0, chars = 0, next = 29, pending = false, afterSpace = true, inSpace = false;
    var nav = 0, skip = "", depth = 0, seenBody = false, n = t.length, i = 0;
    var boundary = function () {
      afterSpace = true;
      if (chars > 0) { lines += Math.ceil(chars / 68); chars = 0; if (lines >= next) { pending = true; next += 29; } }
    };
    var add = function (at) { if (pages[pages.length - 1] < at) pages.push(at); };
    while (i < n) {
      var ch = t[i];
      if (ch === 60) {  // <
        var end;
        if (t[i + 1] === 33 && t[i + 2] === 45 && t[i + 3] === 45) {  // <!--
          end = i + 4;
          while (end < n && !(t[end] === 45 && t[end + 1] === 45 && t[end + 2] === 62)) end++;
          end = Math.min(n, end + 3);
        } else {
          end = i + 1;
          var q = 0;
          while (end < n && (q || t[end] !== 62)) {
            if (q && t[end] === q) q = 0; else if (!q && (t[end] === 34 || t[end] === 39)) q = t[end];
            end++;
          }
          end = Math.min(n, end + 1);
        }
        var j = i + 1, closing = t[j] === 47;
        if (closing) j++;
        var from = j;
        while (j < end && ((t[j] >= 48 && t[j] <= 58) || (t[j] >= 65 && t[j] <= 90) || (t[j] >= 97 && t[j] <= 122) || t[j] === 45)) j++;
        var name = String.fromCharCode.apply(null, t.subarray(from, j)).toLowerCase();
        name = name.slice(name.lastIndexOf(":") + 1);
        var selfClosing = end >= 2 && t[end - 2] === 47;
        if (skip) {
          if (name === skip && !selfClosing) { depth += closing ? -1 : 1; if (!depth) skip = ""; }
        } else if (/^(script|style|svg|math)$/.test(name) && !closing && !selfClosing) {
          skip = name; depth = 1;
        } else if (name === "nav" && !selfClosing) {
          nav = Math.max(0, nav + (closing ? -1 : 1));
        } else if (name === "body" && !closing) {
          if (seenBody) { lines = 0; chars = 0; next = 29; pending = false; add(i); }
          seenBody = true; afterSpace = true;
        } else if (BLOCK.test(name)) {
          boundary();
        }
        inSpace = false;
        i = end;
        continue;
      }
      if (skip) { i++; continue; }
      if (ch === 32 || ch === 9 || ch === 13 || ch === 10) {
        if (!inSpace && chars > 0) chars++;
        inSpace = true; afterSpace = true; i++;
        continue;
      }
      var len = 1, soft = false;
      if (ch === 38) {  // &
        var semi = t.indexOf(59, i);
        if (semi > i && semi - i <= 10) {
          len = semi - i + 1;
          var ent = String.fromCharCode.apply(null, t.subarray(i, i + len)).toLowerCase();
          soft = ent === "&shy;" || ent === "&#173;" || ent === "&#xad;";
        }
      } else if (ch >= 0xC0) {
        while (i + len < n && (t[i + len] & 0xC0) === 0x80) len++;
        soft = ch === 0xC2 && len === 2 && t[i + 1] === 0xAD;
      }
      inSpace = false;
      if (!soft) {
        if (lines + Math.floor(chars / 68) >= next) { pending = true; next += 29; }
        if (pending && afterSpace && !nav) { add(i); pending = false; }
        chars++;
        afterSpace = false;
      }
      i += len;
    }
    return pages;
  }
  async function buildApnx(bytes) {
    var v = new DataView(bytes.buffer, bytes.byteOffset, bytes.byteLength);
    var u32 = function (at) { return at + 4 <= bytes.length ? v.getUint32(at) : 0; };
    var u16 = function (at) { return at + 2 <= bytes.length ? v.getUint16(at) : 0; };
    if (bytes.length < 86 || String.fromCharCode.apply(null, bytes.subarray(60, 68)) !== "BOOKMOBI") return null;
    var count = u16(76);
    var rec = function (k) {
      if (k >= count) return null;
      var a = u32(78 + 8 * k), b = k + 1 < count ? u32(78 + 8 * (k + 1)) : bytes.length;
      return a <= b && b <= bytes.length ? bytes.subarray(a, b) : null;
    };
    var r0 = rec(0);
    if (!r0 || r0.length < 24) return null;
    var o = u32(78);
    var compression = u16(o), textLength = u32(o + 4), textRecords = u16(o + 8);
    var headerLength = u32(o + 20), version = u32(o + 36);
    var flags = headerLength >= 0xE4 ? u16(o + 16 + 0xE2) : 0;
    var pages = [];
    if (compression === 1 || compression === 2) {
      var text = new Uint8Array(textLength + 8 * 4096), at = 0;
      for (var k = 1; k <= textRecords; k++) {
        var r = rec(k);
        if (!r) return null;
        r = r.subarray(0, r.length - trailingSize(r, flags));
        if (at + 2 * r.length + 4096 > text.length) { var bigger = new Uint8Array(text.length * 2 + 2 * r.length); bigger.set(text); text = bigger; }
        if (compression === 2) at = palmdoc(r, text, at); else { text.set(r, at); at += r.length; }
      }
      text = text.subarray(0, at);
      if (version >= 8 && headerLength >= 0xC8 && u32(o + 0xC4) > 1) {
        var fdst = rec(u32(o + 0xC0));
        if (fdst && fdst.length >= 20 && String.fromCharCode.apply(null, fdst.subarray(0, 4)) === "FDST") {
          var flowEnd = new DataView(fdst.buffer, fdst.byteOffset, fdst.byteLength).getUint32(16);
          if (flowEnd > 0 && flowEnd < text.length) text = text.subarray(0, flowEnd);
        }
      }
      pages = pagePositions(text);
    } else {
      for (var p = 0; p < textLength; p += 2300) pages.push(p);
    }
    if (!pages.length) return null;
    pages = pages.slice(0, 0xFFFF);
    var asin = exth(bytes, 113) || exth(bytes, 504) || "";
    var cde = exth(bytes, 501) || "EBOK";
    var name0 = bytes.subarray(0, 32), z = name0.indexOf(0);
    var acr = String.fromCharCode.apply(null, z >= 0 ? name0.subarray(0, z) : name0);
    // Strings from the file are bytes as Latin-1 characters: back to the same bytes.
    var latin1 = function (s) { var b = new Uint8Array(s.length); for (var x = 0; x < s.length; x++) b[x] = s.charCodeAt(x) & 0xFF; return b; };
    var json = function (s) { return s.replace(/[\x00-\x1f]/g, "").replace(/["\\]/g, "\\$&"); };
    var seed = latin1(asin + acr + textLength);
    var hash = new Uint8Array(await crypto.subtle.digest("SHA-1", seed));
    var guid = Array.prototype.map.call(hash.subarray(0, 4), function (b) { return (b < 16 ? "0" : "") + b.toString(16); }).join("");
    var content = '{"contentGuid":"' + guid + '","asin":"' + json(asin) + '","cdeType":"' + json(cde) + '",' +
      (version === 8 ? '"format":"MOBI_8","fileRevisionId":"1","acr":"' + json(acr) + '"}' : '"fileRevisionId":"1"}');
    var pageHeader = '{"asin":"' + json(asin) + '","pageMap":"(1,a,1)"}';
    var c = latin1(content), ph = latin1(pageHeader);
    var out = new Uint8Array(12 + c.length + 8 + ph.length + 4 * pages.length);
    var w = new DataView(out.buffer);
    w.setUint32(0, 65537); w.setUint32(4, 12 + c.length); w.setUint32(8, c.length);
    out.set(c, 12);
    var q2 = 12 + c.length;
    w.setUint16(q2, 1); w.setUint16(q2 + 2, ph.length); w.setUint16(q2 + 4, pages.length); w.setUint16(q2 + 6, 32);
    out.set(ph, q2 + 8);
    q2 += 8 + ph.length;
    pages.forEach(function (pos, x) { w.setUint32(q2 + 4 * x, pos); });
    return out;
  }
  // Next to the book, or in "<name>.sdr/" when the Kindle keeps its sidecar folders there.
  async function kindlePages(dir, bookName, bytes) {
    var apnx = await buildApnx(bytes);
    if (!apnx) return;
    var base = bookName.replace(/\.[^.]+$/, "");
    var sidecar = false;
    for await (var entry of dir.values()) {
      if (entry.kind === "directory" && /\.sdr$/i.test(entry.name)) { sidecar = true; break; }
    }
    var target = sidecar ? await dir.getDirectoryHandle(base + ".sdr", { create: true }) : dir;
    try { await target.getFileHandle(base + ".apnx"); return; } catch (e) { /* none yet */ }  // keep Amazon's own
    var out = await (await target.getFileHandle(base + ".apnx", { create: true })).createWritable();
    await out.write(apnx);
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
          if (dev.kind === "kindle" && (job.format === "azw3" || job.format === "mobi")) {
            if (dir !== dev.handle) {
              try { await kindleThumbnail(dev.handle, bytes, book.cover_url); } catch (e) { /* cover is optional */ }
            }
            try { await kindlePages(dir, name, bytes); } catch (e) { /* page numbers are optional */ }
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
