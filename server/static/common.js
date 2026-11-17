// Společné pomocné funkce veřejné stránky i administrace
const $ = (id) => document.getElementById(id);
const esc = (s) => String(s ?? "").replace(/[&<>"']/g,
  c => ({"&": "&amp;", "<": "&lt;", ">": "&gt;", '"': "&quot;", "'": "&#39;"}[c]));

// čas dne "hh:mm:ss.mmm" z Unix ms
function clock(ms) {
  if (ms == null) return '<span class="muted">–</span>';
  const d = new Date(ms);
  return d.toLocaleTimeString("cs-CZ", {hour12: false}) + "." + String(d.getMilliseconds()).padStart(3, "0");
}

// doba trvání "h:mm:ss.cc"
function duration(ms) {
  if (ms == null) return "";
  const h = Math.floor(ms / 3600000), m = Math.floor(ms / 60000) % 60,
        s = Math.floor(ms / 1000) % 60, f = Math.floor(ms % 1000 / 10);
  return (h ? h + ":" + String(m).padStart(2, "0") : m) + ":" + String(s).padStart(2, "0") +
         "." + String(f).padStart(2, "0");
}

async function api(path, opts = {}) {
  if (opts.json !== undefined) {
    opts = {...opts, body: JSON.stringify(opts.json), headers: {"Content-Type": "application/json"}};
    delete opts.json;
  }
  const r = await fetch(path, {credentials: "same-origin", ...opts});
  if (!r.ok) {
    let detail = r.status + "";
    try {
      const j = await r.json();
      detail = typeof j.detail === "string" ? j.detail
             : Array.isArray(j.detail) ? j.detail.map(d => d.msg).join(", ") : detail;
    } catch (_) {}
    const err = new Error(detail);
    err.status = r.status;
    throw err;
  }
  return r.json();
}

// výběr závodu – vyplní <select> a vrátí id vybraného (výchozí aktivní)
async function fillRaceSelect(sel, current) {
  const races = await api("/api/races");
  const active = races.find(r => r.active);
  const value = current && races.some(r => r.id == current) ? current : (active ? active.id : "");
  sel.innerHTML = races.map(r =>
    `<option value="${r.id}" ${r.id == value ? "selected" : ""}>${esc(r.name)}${r.date ? " (" + esc(r.date) + ")" : ""}${r.active ? " – aktivní" : ""}</option>`).join("");
  return {races, value: Number(value)};
}
