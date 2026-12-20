import { initUnits, fuel, fuelToKg } from "./units.js";

const $ = (id) => document.getElementById(id);
let state = null;
let rowKey = "";

// Known units: the back end works in kg, shown in the user's unit. Unknown
// units: raw numbers, no conversion.
const show = (v) => (state.fuelUnitsKnown ? fuel(v).value : v);
const store = (v) => (state.fuelUnitsKnown ? fuelToKg(v) : v);
const unitName = () => (state.fuelUnitsKnown ? fuel(0).unit : "raw");
// Raw values may be fractions: keep 4 significant digits, not 0.1 steps.
const fmt = (v) => String(state.fuelUnitsKnown ? Math.round(show(v) * 10) / 10 : Number(show(v).toPrecision(4)));

function sendPlan(edited) {
  if (!state) return; // back end stopped; nothing to edit against
  // Only the edited row changes; the others keep their unrounded values.
  const planned = [...state.plan];
  while (planned.length <= edited) planned.push(null);
  const v = parseFloat($("rows").querySelectorAll("input")[edited].value);
  planned[edited] = Number.isFinite(v) ? store(v) : null;
  OpenKneeboard.SendToPluginBackend({ type: "plan", planned }).then(onMessage).catch(() => {});
}

function drawSpark() {
  const c = $("spark");
  const ctx = c.getContext("2d");
  ctx.clearRect(0, 0, c.width, c.height);
  const h = state.history;
  if (h.length < 2) return;
  const [t0, t1] = [h[0][0], h[h.length - 1][0]];
  const ys = h.map((p) => p[1]);
  const lo = Math.min(...ys), hi = Math.max(...ys);
  ctx.strokeStyle = "#4af";
  ctx.lineWidth = 2;
  ctx.beginPath();
  h.forEach(([t, f], i) => {
    const x = 4 + ((t - t0) / (t1 - t0)) * (c.width - 8);
    const y = c.height - 4 - (hi === lo ? 0.5 : (f - lo) / (hi - lo)) * (c.height - 8);
    if (i) ctx.lineTo(x, y);
    else ctx.moveTo(x, y);
  });
  ctx.stroke();
}

function render() {
  const hasFuel = state.total !== null;
  $("msg").hidden = hasFuel;
  $("content").hidden = !hasFuel;
  if (!hasFuel) return;
  $("units").hidden = state.fuelUnitsKnown;
  $("units").textContent = `Fuel units unknown for ${state.aircraft ?? "this aircraft"}`;
  $("unit").textContent = unitName();
  $("total").textContent = `Total fuel: ${fmt(state.total)} ${unitName()}`;

  // Rebuild rows only when their shape changes, so pushes never wipe typing.
  const key = `${state.waypointCount}|${state.fuelUnitsKnown}|${unitName()}`;
  const rows = $("rows");
  if (key !== rowKey) {
    rowKey = key;
    rows.replaceChildren();
    for (let i = 0; i < state.waypointCount; i++) {
      const tr = document.createElement("tr");
      const input = document.createElement("input");
      input.type = "number";
      input.onchange = () => sendPlan(i);
      const cells = [document.createElement("td"), document.createElement("td"), document.createElement("td")];
      cells[0].textContent = String(i + 1);
      cells[1].append(input);
      tr.append(...cells);
      rows.append(tr);
    }
  }
  [...rows.children].forEach((tr, i) => {
    tr.className = i === state.current ? "current" : "";
    const input = tr.querySelector("input");
    if (document.activeElement !== input) {
      const p = state.plan[i];
      input.value = p == null ? "" : fmt(p);
    }
    const cell = tr.children[2];
    if (i === state.current && state.delta !== null) {
      const ahead = state.delta >= 0;
      cell.className = ahead ? "ahead" : "behind";
      cell.textContent =
        state.delta === 0
          ? "on plan"
          : `${ahead ? "+" : "-"}${fmt(Math.abs(state.delta))} ${unitName()} ${ahead ? "ahead" : "behind"}`;
    } else {
      cell.className = "";
      cell.textContent = "";
    }
  });
  drawSpark();
}

function onMessage(msg) {
  if (msg?.type !== "status") return;
  state = msg;
  render();
}

const refresh = () =>
  OpenKneeboard.SendToPluginBackend({ type: "get" }).then(onMessage).catch(() => {});

OpenKneeboard.addEventListener("pluginBackendMessage", (ev) => onMessage(ev.detail));
OpenKneeboard.addEventListener("pluginBackendStarted", refresh);
OpenKneeboard.addEventListener("pluginBackendStopped", () => {
  state = null; // back to "waiting", no stale fuel shown as live
  $("msg").hidden = false;
  $("content").hidden = true;
});
initUnits(() => state && render()).then(refresh);
