"use strict";
// The menu bar panel: what is running, what is plugged in, a few
// numbers, and a way into the app. LAM.app shows it in a popover.

const token = new URLSearchParams(location.hash.slice(1)).get("t") || "";
const native = window.webkit && window.webkit.messageHandlers && window.webkit.messageHandlers.lumpy;
const $ = (s) => document.querySelector(s);
const esc = (s) => String(s ?? "").replace(/[&<>"']/g, (c) => ({ "&": "&amp;", "<": "&lt;", ">": "&gt;", '"': "&quot;", "'": "&#39;" }[c]));

const pending = new Map();
let nextReq = 1;
window.lumpyNative = { resolve(id, value) { const p = pending.get(id); if (p) { pending.delete(id); p(value); } } };
function nativeCall(action, args = {}) {
  if (!native) return Promise.resolve(null);
  return new Promise((resolve) => { const id = nextReq++; pending.set(id, resolve); native.postMessage({ action, id, ...args }); });
}

async function api(path, opts = {}) {
  const res = await fetch(path, { ...opts, headers: { "X-Lumpy-Token": token, ...(opts.body ? { "Content-Type": "application/json" } : {}) }, body: opts.body ? JSON.stringify(opts.body) : undefined });
  const text = await res.text();
  let data = null;
  try { data = text ? JSON.parse(text) : null; } catch { data = text; }
  if (!res.ok) throw new Error((data && data.error) || res.statusText);
  return data;
}
function bytes(n) { if (!n) return "0 B"; const u = ["B", "KB", "MB", "GB", "TB", "PB"]; let i = 0; while (n >= 1000 && i < u.length - 1) { n /= 1000; i++; } return (i < 2 ? Math.round(n) : n.toFixed(n < 10 ? 2 : 1)) + " " + u[i]; }
function duration(s) { s = Math.max(0, Math.round(s)); if (s < 60) return s + "s"; if (s < 3600) return Math.floor(s / 60) + "m " + (s % 60) + "s"; return Math.floor(s / 3600) + "h " + Math.floor((s % 3600) / 60) + "m"; }
function clock(ts) { return new Date(ts * 1000).toLocaleTimeString(undefined, { hour: "2-digit", minute: "2-digit" }); }
const STATE = { running: ["info", "Running"], queued: ["", "Queued"], ok: ["ok", "Done"], cancelled: ["warn", "Cancelled"], error: ["bad", "Error"], failed: ["bad", "Problems"] };

const GLYPH = '<img class="brand-glyph" src="data:image/png;base64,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" alt="">';

let state = null, jobs = [], lib = null, settings = null;

// Camera cards (by picture, "no backups here", or camera folders at the
// root) say when they are safe to format: every file checksummed with
// two verified copies elsewhere.
function isCard(d) {
  return (d.labels && (d.labels.icon === "card" || d.labels.noBackups)) || (d.topFolders || []).some((x) => ["DCIM", "PRIVATE", "CLIPS", "XDROOT", "BPAV", "M4ROOT", "AVCHD", "CONTENTS"].includes(x.toUpperCase()));
}
function backupOf(b, d) {
  if (!b || !b.files) return ["", ""];
  const backed = b.enough + b.short, likely = b.likely || 0;
  if (d && isCard(d) && !b.unknown && !likely && !b.none && !d.damaged) {
    if (b.minCopies >= 2) return ["full", "safe to format"];
    if (b.minCopies >= 1) return ["partial", "backed up once"];
  }
  if (backed >= b.files) return ["full", "verified"];
  if (likely && backed + likely >= b.files) return ["likely", "probably"];
  if (!backed && !likely) return ["none", "no backup"];
  return ["partial", `${Math.round((backed / b.files) * 100)}% backed up`];
}

function render() {
  const el = $("#mb");
  if (!state) return;
  const running = jobs.filter((j) => j.state === "running");
  const queued = jobs.filter((j) => j.state === "queued").reverse(); // oldest first: the order they will run
  const recent = jobs.filter((j) => j.state !== "running").slice(0, 1);
  const vols = state.drives.filter((d) => d.connected);
  const low = (d) => d.size > 0 && d.free < d.size * 0.1;
  const aw = state.awake || {}, pf = (settings && settings.prefs) || {}, n = (aw.drives || []).length;
  const typing = document.activeElement && document.activeElement.id === "mb-q";
  if (typing) findQ = document.activeElement.value;
  el.innerHTML = `
    <div class="mb-head">${GLYPH}<b>LAM</b><span class="hint">${esc(state.version || "")}</span></div>
    <div class="mb-sec mb-find"><input type="search" id="mb-q" placeholder="Where is a clip? Type part of its name" value="${esc(findQ)}" autocomplete="off"><div class="mb-hits" id="mb-hits">${findHTML()}</div></div>
    <div class="mb-sec mb-jobs">
      ${running.length ? running.map((j) => { const p = j.progress || {}; const pct = p.total ? Math.min(100, (p.done / p.total) * 100) : 0; const eta = p.rate > 0 && p.total > p.done ? duration((p.total - p.done) / p.rate) + " left" : "";
        return `<div class="mb-job"><div class="t"><span>${esc(j.title)}</span><span class="badge">${p.label ? esc(p.label) : "Running"}</span></div>
          <div class="bar"><i style="width:${pct.toFixed(1)}%"></i></div>
          <div class="s"><span><b>${pct.toFixed(0)}%</b></span><span>${bytes(p.done || 0)} of ${bytes(p.total || 0)}</span><span>${bytes(p.rate || 0)}/s</span><span>${eta}</span><button class="btn small" data-cancel="${j.id}">Cancel</button></div>
          ${p.current ? `<div class="cur">${esc(p.current)}</div>` : ""}</div>`; }).join("")
      : queued.length ? "" : recent.length ? recent.map((j) => { const [cls, label] = STATE[j.state] || ["", j.state]; return `<div class="mb-job"><div class="t"><span>${esc(j.title)}</span><span class="badge ${cls}">${label}${j.failures ? " · " + j.failures : ""}</span></div><div class="s"><span>${clock(j.ended || j.started)}</span>${j.params ? `<button class="btn small" data-again="${j.id}">Run again</button>` : ""}</div></div>`; }).join("")
      : `<div class="mb-empty">Nothing running</div>`}
      ${queued.map((j, i) => { const names = (j.needs || []).map((id) => { const d = state.drives.find((x) => x.id === id); return d ? d.title : id; });
        return `<div class="mb-next"><span class="n">${i ? "Then" : "Up next"}</span><span class="j">${esc(j.title)}<small>when ${esc(names.join(" and ") || "the drive")} is free</small></span><button class="x" data-cancel="${j.id}" title="Cancel">×</button></div>`; }).join("")}
    </div>
    <div class="mb-sec mb-stats"><span><b>${vols.length}</b> plugged in</span><i>·</i><span><b>${state.drives.length}</b> in the library</span><i>·</i><span><b>${lib ? lib.media.toLocaleString() : "…"}</b> clips</span></div>
    ${vols.length ? `<div class="mb-sec mb-drives">${vols.slice(0, 8).map((d) => { const [st, label] = backupOf(d.backups, d); return `<div class="mb-drive"><span class="sdot ${st || "none"}" title="${esc(label)}"></span><span class="n">${esc(d.title)}<small>${esc(label)}</small></span><span class="f ${low(d) ? "low" : ""}">${bytes(d.free)} free</span></div>`; }).join("")}${vols.length > 8 ? `<div class="mb-empty">and ${vols.length - 8} more</div>` : ""}</div>` : ""}
    <div class="mb-sec mb-awake">
      <label class="switch"><span class="w">☕ Keep drives awake${aw.on && n ? `<small>${n} drive${n === 1 ? "" : "s"}</small>` : aw.on ? `<small>none to keep</small>` : ""}</span><input type="checkbox" id="mb-awake" ${aw.on ? "checked" : ""}></label>
      <label class="switch ${aw.on ? "" : "dim"}" title="Runs caffeinate while LAM is open: the Mac won't idle-sleep, though the display still can"><span class="w">Mac too</span><input type="checkbox" id="mb-mac" ${pf.keepMacAwake ? "checked" : ""} ${aw.on ? "" : "disabled"}></label>
    </div>
    <div class="mb-foot">
      <span class="hint">${settings && settings.last && settings.last.ok ? "Status page · " + clock(Math.floor(new Date(settings.last.at).getTime() / 1000)) : state.agent && state.agent.startsWith("installed and running") ? "Auto-logging on" : "Logging while open"}</span>
      <button class="btn small" id="quit">Quit</button>
      <button class="btn small primary" id="open">Open LAM</button>
    </div>`;
  $("#open").onclick = () => nativeCall("openApp");
  const q = $("#mb-q");
  q.oninput = () => { findQ = q.value; clearTimeout(findT); findT = setTimeout(findClips, 250); };
  q.onkeydown = (e) => { if (e.key === "Escape") { q.value = ""; findQ = ""; findHits = []; render(); } };
  for (const b of el.querySelectorAll("[data-reveal]")) b.onclick = () => nativeCall("reveal", { path: b.dataset.reveal });
  if (document.activeElement !== q && findFocus) { q.focus(); q.setSelectionRange(q.value.length, q.value.length); }
  const pref = async (body) => { try { const p = await api("/api/prefs", { method: "PUT", body }); if (settings) settings.prefs = p; refresh(); } catch {} };
  $("#mb-awake").onchange = (e) => pref({ keepAwake: e.target.checked });
  $("#mb-mac").onchange = (e) => pref({ keepMacAwake: e.target.checked });
  $("#quit").onclick = () => nativeCall("quit");
  for (const b of el.querySelectorAll("[data-cancel]")) b.onclick = async () => { try { await api(`/api/jobs/${b.dataset.cancel}/cancel`, { method: "POST" }); } catch {} };
  for (const b of el.querySelectorAll("[data-again]")) b.onclick = () => nativeCall("openApp", { again: +b.dataset.again });
  nativeCall("resize", { height: Math.ceil(el.getBoundingClientRect().height) });
}

// The clip search: a few hits by name, each with the drive it is on
// and, when that drive is plugged in, a way into the Finder.
let findQ = "", findHits = [], findT = null, findFocus = false;
async function findClips() {
  findFocus = true;
  const t = findQ.trim();
  if (t.length < 2) { findHits = []; render(); return; }
  try { const r = await api(`/api/search?q=${encodeURIComponent(t)}`); if (findQ.trim() === t) { findHits = (r.files || []).slice(0, 6); render(); } } catch {}
}
function findHTML() {
  if (findQ.trim().length < 2) return "";
  if (!findHits.length) return `<div class="mb-empty">Nothing by that name in the library.</div>`;
  return findHits.map((h) => { const d = (state.drives || []).find((x) => x.id === h.DriveID); const live = d && d.connected;
    const dir = h.Path.includes("/") ? h.Path.slice(0, h.Path.lastIndexOf("/")) : "";
    return `<div class="mb-hit"><span class="sdot ${live ? "full" : "none"}"></span><span class="n">${esc(h.Path.split("/").pop())}<small>${esc(h.DriveName)}${dir ? " › " + esc(dir) : ""}</small></span>${live && d.mount ? `<button class="btn small" data-reveal="${esc(d.mount + "/" + h.Path)}">Finder</button>` : `<span class="f">${live ? "" : "unplugged"}</span>`}</div>`; }).join("");
}
async function refresh() {
  try {
    [state, jobs] = await Promise.all([api("/api/state"), api("/api/jobs")]);
    render();
  } catch (e) {
    $("#mb").innerHTML = `<div class="mb-empty">Can't reach LAM: ${esc(e.message)}</div>`;
  }
}
async function refreshSlow() {
  try { [lib, settings] = await Promise.all([api("/api/library"), api("/api/settings")]); render(); } catch {}
}
refresh();
refreshSlow();
setInterval(refresh, 2000);
setInterval(refreshSlow, 15000);
