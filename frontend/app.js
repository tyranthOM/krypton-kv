"use strict";
const $ = selector => document.querySelector(selector);
const icons = {
  pulse: "M2 13h5l3-8 4 14 3-8h5",
  clock: "M12 7v5l3 2 M21 12a9 9 0 1 1-18 0 9 9 0 1 1 18 0",
  stack: "m3 7 9-4 9 4-9 4z M3 12l9 4 9-4 M3 17l9 4 9-4",
  terminal: "m4 7 5 5-5 5 M12 17h7",
  pen: "m4 16 11-11 4 4L8 20H4z M13 7l4 4",
  search: "M16 10a6 6 0 1 1-12 0 6 6 0 0 1 12 0 M15 15l6 6",
  history: "M4 10a8 8 0 1 1 1 7 M3 4v6h6 M12 8v5l3 1",
  save: "M4 3h13l4 4v14H3V3z M7 3v6h9V3 M7 21v-8h10v8",
  plug: "M8 3v5m8-5v5 M5 8h14v3a7 7 0 0 1-14 0z M12 18v4",
  alert: "M12 3 2 21h20z M12 9v5m0 3v1"
};

function drawIcon(element, name) {
  const ns = "http://www.w3.org/2000/svg";
  const svg = document.createElementNS(ns, "svg");
  const path = document.createElementNS(ns, "path");
  Object.entries({
    viewBox: "0 0 24 24",
    width: "20",
    height: "20",
    fill: "none",
    stroke: "currentColor",
    "stroke-width": "1.7",
    "stroke-linecap": "round",
    "stroke-linejoin": "round",
    "aria-hidden": "true"
  }).forEach(([k, v]) => svg.setAttribute(k, v));
  path.setAttribute("d", icons[name]);
  svg.append(path);
  element.replaceChildren(svg);
}
document.querySelectorAll("[data-icon]").forEach(el => drawIcon(el, el.dataset.icon));

const params = new URLSearchParams(location.search);
const customApi = (params.get("api") || window.KRYPTON_API_URL || "").replace(/\/+$/, "");
let apiBase = customApi;
let liveEngine = ["127.0.0.1", "localhost"].includes(location.hostname) && window.KRYPTON_DEMO !== true;
const environment = $("#environment");

function syncEnvironmentUI() {
  const isLocal = ["127.0.0.1", "localhost"].includes(location.hostname);
  environment.textContent = liveEngine ? (isLocal ? "Local engine" : "Live C++20 engine") : "Browser demo";
  environment.classList.toggle("demo", !liveEngine);
  $("#activity-note").textContent = liveEngine
    ? (isLocal ? "Writes use the local C++ engine." : "Writes use the remote C++20 engine.")
    : "Demo records stay in this browser.";
}
syncEnvironmentUI();

const engineProbe = (async () => {
  if (liveEngine || window.KRYPTON_DEMO === true) return liveEngine;
  const probeUrl = (apiBase || "") + "/api/health";
  const controller = new AbortController();
  const timer = setTimeout(() => controller.abort(), 1800);
  try {
    const res = await fetch(probeUrl, { signal: controller.signal });
    if (res.ok && res.headers.get("content-type")?.includes("application/json")) {
      const data = await res.json();
      if (data && data.status === "ok") {
        liveEngine = true;
        syncEnvironmentUI();
        addEvent("Engine connected", apiBase ? apiBase : "Same-origin C++20 backend", "plug");
      }
    }
  } catch (_) {
    // Static demo fallback remains active when no C++ backend is attached.
  } finally {
    clearTimeout(timer);
  }
  return liveEngine;
})();

let mode = "write", total = 0, busy = false;
function addEvent(title, detail, icon) {
  const li = document.createElement("li");
  li.className = "event";
  const glyph = document.createElement("i");
  drawIcon(glyph, icon);
  const body = document.createElement("div");
  const name = document.createElement("strong");
  const sub = document.createElement("small");
  const time = document.createElement("time");
  name.textContent = title;
  sub.textContent = detail;
  body.append(name, sub);
  time.textContent = new Date().toLocaleTimeString([], { hour: "2-digit", minute: "2-digit", hour12: false });
  li.append(glyph, body, time);
  $("#events").prepend(li);
  if ($("#events").children.length > 50) $("#events").lastElementChild.remove();
  $("#count").textContent = String(++total).padStart(2, "0");
}
addEvent("Workspace opened", liveEngine ? "Local engine selected" : "Browser storage selected", "plug");

function playFullAudio(videoEl, stageEl) {
  if (!videoEl) return;
  videoEl.muted = false;
  videoEl.volume = 1.0;
  videoEl.currentTime = 0;
  if (stageEl) stageEl.classList.add("is-playing");
  videoEl.play().catch(() => {});
}

const demoVideo = $("#demo-video");
const introFrame = $("#intro-frame");
const heroStage = $("#hero-stage");
const walkthroughVideo = $("#walkthrough-video");

if ($("#live-demo-btn") && demoVideo) {
  $("#live-demo-btn").addEventListener("click", () => {
    if (introFrame) introFrame.hidden = true;
    demoVideo.hidden = false;
    playFullAudio(demoVideo, heroStage);
    demoVideo.scrollIntoView({ behavior: "smooth", block: "nearest" });
  });
  demoVideo.addEventListener("play", () => heroStage && heroStage.classList.add("is-playing"));
  demoVideo.addEventListener("ended", () => {
    if (heroStage) heroStage.classList.remove("is-playing");
    demoVideo.hidden = true;
    if (introFrame) introFrame.hidden = false;
  });
  demoVideo.addEventListener("pause", () => heroStage && heroStage.classList.remove("is-playing"));
}

if ($("#walkthrough-play-btn") && walkthroughVideo) {
  $("#walkthrough-play-btn").addEventListener("click", () => {
    playFullAudio(walkthroughVideo, null);
  });
}

function showPage() {
  const route = location.hash.slice(1);
  const current = ["workspace", "benchmarks", "walkthrough"].includes(route) ? route : "workspace";
  document.querySelectorAll(".page").forEach(el => { el.hidden = el.id !== current; });
  document.querySelectorAll("nav a").forEach(el =>
    el.dataset.page === current ? el.setAttribute("aria-current", "page") : el.removeAttribute("aria-current")
  );
  if (current !== "workspace" && demoVideo) demoVideo.pause();
  if (current !== "walkthrough" && walkthroughVideo) walkthroughVideo.pause();
  window.scrollTo(0, 0);
}
window.addEventListener("hashchange", showPage);
showPage();

document.querySelectorAll("[data-mode]").forEach(button => button.addEventListener("click", () => {
  if (busy) return;
  mode = button.dataset.mode;
  document.querySelectorAll("[data-mode]").forEach(b => b.setAttribute("aria-pressed", String(b === button)));
  $("#value-field").hidden = mode === "read";
  $("#feedback").hidden = true;
  $("#submit span").textContent = mode === "read" ? "Look up record" : "Save record";
  drawIcon($("#submit i"), mode === "read" ? "search" : "save");
}));

async function operate(key, value) {
  await engineProbe;
  if (!liveEngine) {
    const name = "krypton-record-room/v1/" + key;
    if (mode === "write") localStorage.setItem(name, value);
    const stored = localStorage.getItem(name);
    if (stored === null) throw Error("Record not found");
    return stored;
  }
  const options = mode === "read" ? {} : {
    method: "POST",
    headers: { "Content-Type": "application/json" },
    body: JSON.stringify({ key, value })
  };
  const endpoint = (apiBase || "") + (mode === "read" ? "/api/record?key=" + encodeURIComponent(key) : "/api/record");
  const response = await fetch(endpoint, options);
  if (!response.headers.get("content-type")?.includes("application/json")) {
    throw Error("The C++ storage engine is unavailable. Start serve.py or connect a backend.");
  }
  const record = await response.json();
  if (!response.ok) throw Error(record.error || "The operation failed.");
  return record.value;
}

$("#record-form").addEventListener("submit", async event => {
  event.preventDefault();
  if (busy) return;
  const key = $("#key").value, value = $("#value").value;
  busy = true;
  $("#submit").disabled = true;
  const feedback = $("#feedback");
  feedback.hidden = true;
  try {
    if (new TextEncoder().encode(key).length > 1024 || (mode === "write" && new TextEncoder().encode(value).length > 65536)) {
      throw Error("Use a key up to 1 KiB and a value up to 64 KiB.");
    }
    const result = await operate(key, value);
    feedback.textContent = mode === "write"
      ? 'Saved "' + key + '".'
      : 'Value for "' + key + '"\n' + (result === "" ? "(empty string)" : result);
    feedback.classList.remove("bad");
    addEvent(mode === "write" ? "Record saved" : "Record retrieved", key, mode === "write" ? "save" : "search");
  } catch (error) {
    feedback.textContent = error.message;
    feedback.classList.add("bad");
    addEvent("Operation failed", error.message, "alert");
  } finally {
    feedback.hidden = false;
    $("#submit").disabled = false;
    busy = false;
  }
});
