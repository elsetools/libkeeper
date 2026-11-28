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
  // Selection lives inside #results; filter changes must not submit it.
  document.addEventListener("htmx:afterSwap", update);
  document.addEventListener("DOMContentLoaded", update);
})();
