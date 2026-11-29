// libkeeper-web: selection counter and "select all". No inline scripts (CSP: script-src 'self').
(function () {
  "use strict";
  function boxes() { return document.querySelectorAll('#rows input[name="ids"]'); }
  function update() {
    var label = document.getElementById("selcount");
    var btn = document.getElementById("dlsel");
    if (!label) return;
    var n = 0;
    boxes().forEach(function (b) { if (b.checked) n++; });
    var max = parseInt(label.getAttribute("data-max") || "100", 10);
    label.textContent = n > max ? label.getAttribute("data-too-many")
                                : label.getAttribute("data-template").replace("%1", String(n));
    label.classList.toggle("error", n > max);
    if (btn) btn.disabled = n === 0 || n > max;
    var add = document.getElementById("addexp");
    if (add) add.disabled = n === 0;
  }
  document.addEventListener("change", function (e) {
    var t = e.target;
    if (t && t.id === "selall") {
      boxes().forEach(function (b) { b.checked = t.checked; });
      update();
    } else if (t && t.name === "ids") {
      update();
    }
  });
  // Book page cover: hide the image when the book has none (404). Capture phase: error
  // events do not bubble.
  document.addEventListener("error", function (e) {
    var t = e.target;
    if (t && t.tagName === "IMG" && t.classList.contains("cover")) t.classList.add("missing");
  }, true);
  document.addEventListener("DOMContentLoaded", function () {
    document.querySelectorAll("img.cover").forEach(function (img) {
      if (img.complete && img.naturalWidth === 0) img.classList.add("missing");
    });
  });
  // Slow filters (no index: annotation, keywords, text inside books) search on Enter only, like
  // the desktop app: typing in them must not trigger the form's live search.
  ["input", "change"].forEach(function (type) {
    document.addEventListener(type, function (e) {
      if (e.target && e.target.hasAttribute && e.target.hasAttribute("data-slow")) e.stopPropagation();
    }, true);
  });
  // Book page: "Add to export list" says it is done (the header link shows the new count).
  document.addEventListener("htmx:afterRequest", function (e) {
    var form = e.detail.elt && e.detail.elt.closest && e.detail.elt.closest("form.export-add");
    if (form && e.detail.successful) {
      var b = form.querySelector("button");
      if (b) { b.textContent = form.getAttribute("data-added") || b.textContent; b.disabled = true; }
    }
  });
  // Export page: one zip is a plain form post; separate files are downloaded one after another
  // from each book's link for the chosen format.
  document.addEventListener("submit", function (e) {
    var form = e.target;
    if (!form || form.id !== "export") return;
    var out = form.querySelector("output");
    var zip = form.querySelector('input[name="zip"]');
    if (zip && zip.checked) {
      if (out) {
        out.textContent = form.getAttribute("data-preparing");
        // The page cannot tell when the browser has the file; the note goes after a while.
        setTimeout(function () { out.textContent = ""; }, 20000);
      }
      return;
    }
    e.preventDefault();
    var checked = form.querySelector('input[name="format"]:checked');
    var format = checked ? checked.value : "";
    var urls = [];
    document.querySelectorAll("tr.export-book").forEach(function (tr) {
      try {
        var map = JSON.parse(tr.getAttribute("data-urls") || "{}");
        if (map[format]) urls.push(map[format]);
      } catch (err) { /* skip the row */ }
    });
    var button = form.querySelector('button[type="submit"]');
    if (button) button.disabled = true;
    var i = 0;
    (function next() {
      if (i >= urls.length) {
        if (out) out.textContent = form.getAttribute("data-done").replace("%1", String(urls.length));
        if (button) button.disabled = false;
        return;
      }
      if (out) out.textContent = form.getAttribute("data-progress").replace("%1", String(i + 1)).replace("%2", String(urls.length));
      var a = document.createElement("a");
      a.href = urls[i];
      a.setAttribute("download", "");
      a.style.display = "none";
      document.body.appendChild(a);
      a.click();
      a.remove();
      i++;
      // Spaced out: browsers drop downloads started at the same moment.
      setTimeout(next, 1500);
    })();
  });
  // Selection lives inside #results; filter changes must not submit it.
  document.addEventListener("htmx:afterSwap", update);
  document.addEventListener("DOMContentLoaded", update);
})();
