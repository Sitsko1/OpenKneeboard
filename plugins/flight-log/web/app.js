import { initUnits, distance } from "./units.js";

const $ = (id) => document.getElementById(id);
let sorties = [];
let selected = null; // list index of the selected sortie
let track = []; // its full track
let loaded = false; // a list has arrived from the back end

const mmss = (s) => {
  const t = Math.max(0, Math.round(s));
  return `${Math.floor(t / 60)}:${String(t % 60).padStart(2, "0")}`;
};

function drawTrack() {
  const c = $("map");
  const ctx = c.getContext("2d");
  ctx.clearRect(0, 0, c.width, c.height);
  if (track.length < 2) return;
  const xs = track.map((p) => p[0]), zs = track.map((p) => p[1]);
  const [x0, x1] = [Math.min(...xs), Math.max(...xs)];
  const [z0, z1] = [Math.min(...zs), Math.max(...zs)];
  const pad = 20;
  const scale = Math.min((c.width - 2 * pad) / ((x1 - x0) || 1), (c.height - 2 * pad) / ((z1 - z0) || 1));
  // DCS x is north, z is east: east to the right, north up.
  const px = (p) => pad + (p[1] - z0) * scale;
  const py = (p) => c.height - pad - (p[0] - x0) * scale;
  ctx.strokeStyle = "#4af";
  ctx.lineWidth = 2;
  ctx.beginPath();
  track.forEach((p, i) => (i ? ctx.lineTo(px(p), py(p)) : ctx.moveTo(px(p), py(p))));
  ctx.stroke();
  ctx.fillStyle = "#4d4";
  ctx.fillRect(px(track[0]) - 4, py(track[0]) - 4, 8, 8);
  ctx.fillStyle = "#f55";
  const last = track[track.length - 1];
  ctx.fillRect(px(last) - 4, py(last) - 4, 8, 8);
}

function renderRows() {
  $("msg").textContent = loaded ? "No sorties recorded yet" : "Start a DCS mission to load the log";
  $("msg").hidden = sorties.length > 0;
  $("content").hidden = sorties.length === 0;
  const rows = $("rows");
  rows.replaceChildren();
  for (const s of sorties) {
    const tr = document.createElement("tr");
    tr.className = s.index === selected ? "selected" : "";
    const d = distance(s.distance_m ?? 0);
    const cells = [
      s.mission ?? "-",
      s.aircraft ?? "-",
      mmss(s.end_s - s.start_s),
      `${d.value.toFixed(1)} ${d.unit}`,
    ];
    for (const text of cells) {
      const td = document.createElement("td");
      td.textContent = text;
      tr.append(td);
    }
    tr.onclick = () => select(s.index);
    rows.append(tr);
  }
}

function select(index) {
  selected = index;
  OpenKneeboard.SendToPluginBackend({ type: "get", index })
    .then((s) => {
      if (selected !== index) return; // a newer click won
      track = s.track;
      renderRows();
      drawTrack();
    })
    .catch(() => {});
}

function onMessage(msg) {
  if (msg?.type !== "sorties") return;
  loaded = true;
  sorties = msg.sorties;
  if (!sorties.some((s) => s.index === selected)) {
    selected = null;
    track = [];
  }
  renderRows();
  drawTrack();
}

const refresh = () =>
  OpenKneeboard.SendToPluginBackend({ type: "list" }).then(onMessage).catch(() => renderRows()); // "not running": keep the start hint

OpenKneeboard.addEventListener("pluginBackendMessage", (ev) => onMessage(ev.detail));
OpenKneeboard.addEventListener("pluginBackendStarted", refresh);
OpenKneeboard.addEventListener("pluginBackendStopped", () => {
  if (!loaded) renderRows();
});
initUnits(() => renderRows()).then(refresh);
