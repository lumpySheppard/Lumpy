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
