import { TileLoading, isLocal, tileUrl } from "./tile-url.js";
import { initUnits, distance, altitude } from "./units.js";

const canvas = document.getElementById("map");
const ctx = canvas.getContext("2d");
const tiles = document.getElementById("tiles");
const waiting = document.getElementById("waiting");
const tileProblem = document.getElementById("tileProblem");

let state = null;
let settings = null; // this app's, from OpenKneeboard; every value is text
let scale = 50; // meters per pixel; starts at the zoom setting
const TILE_ZOOM = 10;

// DCS world: x is north, z is east. Screen is north-up, centered on own ship.
function toScreen(p, ship, scale) {
  return [canvas.width / 2 + (p.z - ship.z) / scale, canvas.height / 2 - (p.x - ship.x) / scale];
}

function drawGrid(ship, scale, grid) {
  const px = grid / scale;
  if (px < 8) return;
  ctx.strokeStyle = "#333";
  ctx.lineWidth = 1;
  // Grid lines sit at multiples of the spacing in world coordinates.
  const offX = (((ship.z % grid) + grid) % grid) / scale; // east lines
  const offY = (((ship.x % grid) + grid) % grid) / scale; // north lines
  for (let x = canvas.width / 2 - offX; x > 0; x -= px) line(x, 0, x, canvas.height);
  for (let x = canvas.width / 2 - offX + px; x < canvas.width; x += px) line(x, 0, x, canvas.height);
  for (let y = canvas.height / 2 + offY; y > 0; y -= px) line(0, y, canvas.width, y);
  for (let y = canvas.height / 2 + offY - px; y < canvas.height; y += px) line(0, y, canvas.width, y);
}

function line(x1, y1, x2, y2) {
  ctx.beginPath();
  ctx.moveTo(x1, y1);
  ctx.lineTo(x2, y2);
  ctx.stroke();
}

function drawRoute(route, ship, scale) {
  const pts = route.waypoints.map((w) => toScreen(w, ship, scale));
  ctx.strokeStyle = "#4af";
  ctx.lineWidth = 2;
  ctx.beginPath();
  pts.forEach(([x, y], i) => (i ? ctx.lineTo(x, y) : ctx.moveTo(x, y)));
  ctx.stroke();
  ctx.font = "14px sans-serif";
  pts.forEach(([x, y], i) => {
    ctx.fillStyle = i === route.current ? "#fc0" : "#4af";
    ctx.beginPath();
    ctx.arc(x, y, i === route.current ? 7 : 4, 0, 2 * Math.PI);
    ctx.fill();
    ctx.fillText(String(i + 1), x + 9, y - 6);
  });
}

function drawBullseye(b, ship, scale) {
  const [x, y] = toScreen(b, ship, scale);
  ctx.strokeStyle = "#f80";
  ctx.lineWidth = 2;
  for (const r of [4, 9]) {
    ctx.beginPath();
    ctx.arc(x, y, r, 0, 2 * Math.PI);
    ctx.stroke();
  }
}

function drawShip(heading) {
  ctx.save();
  ctx.translate(canvas.width / 2, canvas.height / 2);
  ctx.rotate(heading); // heading is clockwise from north, as is canvas rotation
  ctx.fillStyle = "#0f0";
  ctx.beginPath();
  ctx.moveTo(0, -14);
  ctx.lineTo(9, 10);
  ctx.lineTo(-9, 10);
  ctx.closePath();
  ctx.fill();
  ctx.restore();
}

function drawScaleBar(scale) {
  // Longest of 1/2/5 x 10^n display units that fits in about 150 px.
  const perUnit = distance(1).value; // display units per meter
  const target = (150 * scale) * perUnit;
  const mag = 10 ** Math.floor(Math.log10(target));
  const step = [5, 2, 1].map((m) => m * mag).find((v) => v <= target) ?? mag;
  const len = step / perUnit / scale;
  const x = 20, y = canvas.height - 20;
  ctx.strokeStyle = ctx.fillStyle = "#fff";
  ctx.lineWidth = 2;
  line(x, y, x + len, y);
  line(x, y - 5, x, y + 5);
  line(x + len, y - 5, x + len, y + 5);
  ctx.font = "14px sans-serif";
  ctx.fillText(`${step} ${distance(1).unit}`, x, y - 10);
}

// Tiles are a fixed zoom-10 approximate backdrop, not tied to the map scale.
let tileKey = "";
let tileTemplate = "";
const tileLoading = new TileLoading(() => draw());

function drawTiles(ship, template) {
  if (template !== tileTemplate) {
    tileTemplate = template;
    tileLoading.stop();
  }
  if (!template) {
    tileKey = "";
    tiles.replaceChildren();
    return;
  }
  const n = 2 ** TILE_ZOOM;
  const latRad = (ship.lat * Math.PI) / 180;
  const fx = ((ship.lon + 180) / 360) * n;
  const fy = ((1 - Math.asinh(Math.tan(latRad)) / Math.PI) / 2) * n;
  const key = `${template}|${Math.floor(fx)}|${Math.floor(fy)}`;
  const rebuild = key !== tileKey;
  tileKey = key;
  const events = rebuild ? tileLoading.start(25) : null;
  if (rebuild) tiles.replaceChildren();
  let i = 0;
  for (let dx = -2; dx <= 2; dx++) {
    for (let dy = -2; dy <= 2; dy++, i++) {
      let img = tiles.children[i];
      if (!img) {
        img = document.createElement("img");
        img.alt = "";
        // Or a broken image would cover the grid
        img.style.visibility = "hidden";
        img.onload = () => {
          img.style.visibility = "";
          events.onload();
        };
        img.onerror = events.onerror;
        const url = tileUrl(template, TILE_ZOOM, Math.floor(fx) + dx, Math.floor(fy) + dy);
        if (url) img.src = url;
        tiles.append(img);
      }
      img.style.left = `${canvas.width / 2 + (Math.floor(fx) + dx - fx) * 256}px`;
      img.style.top = `${canvas.height / 2 + (Math.floor(fy) + dy - fy) * 256}px`;
    }
  }
}

function draw() {
  canvas.width = innerWidth;
  canvas.height = innerHeight;
  const ship = state?.ownShip;
  waiting.hidden = !!ship;
  if (!settings) return;
  const grid = Number(settings.grid);
  let template = settings.tileUrl.trim();
  let problem = "";
  if (template && !tileUrl(template, TILE_ZOOM, 0, 0)) {
    problem = isLocal(template)
      ? "OpenKneeboard doesn't allow tile servers on this computer or your home network."
      : "Check the tile server URL in this app's settings.";
    template = "";
  }
  drawTiles(ship, ship ? template : "");
  if (tileLoading.failed) {
    problem = "Map tiles aren't loading. Check the tile server URL in this app's settings.";
  }
  // Only on a change, or screen readers would repeat it
  if (tileProblem.textContent !== problem) tileProblem.textContent = problem;
  if (!ship) {
    // Shows what the settings do, also without a mission
    drawGrid({ x: 0, z: 0 }, scale, grid);
    drawScaleBar(scale);
    return;
  }
  drawGrid(ship, scale, grid);
  if (state.route) drawRoute(state.route, ship, scale);
  if (state.bullseye) drawBullseye(state.bullseye, ship, scale);
  drawShip(ship.heading_rad);
  drawScaleBar(scale);
  const alt = altitude(ship.alt_m);
  ctx.fillStyle = "#fff";
  ctx.font = "16px sans-serif";
  ctx.fillText(`ALT ${Math.round(alt.value)} ${alt.unit}`, 20, 50);
}

function onSettings(next) {
  // Another setting mustn't undo the zoom buttons
  if (next.zoom !== settings?.zoom) scale = Number(next.zoom);
  settings = next;
  draw();
}

function onMessage(msg) {
  if (msg?.type !== "state") return;
  state = msg;
  draw();
}

const refresh = () =>
  OpenKneeboard.SendToPluginBackend({ type: "get" }).then(onMessage).catch(() => {});
const zoomTo = (v) => {
  scale = Math.min(1000, Math.max(1, v));
  draw();
};

document.getElementById("zoomIn").onclick = () => zoomTo(scale / 2);
document.getElementById("zoomOut").onclick = () => zoomTo(scale * 2);

// Subscribe first, so that a change during the wait isn't lost
OpenKneeboard.addEventListener("appSettingsChanged", (ev) => onSettings(ev.detail));
OpenKneeboard.GetAppSettings().then((initial) => settings ?? onSettings(initial));
OpenKneeboard.addEventListener("pluginBackendMessage", (ev) => onMessage(ev.detail));
OpenKneeboard.addEventListener("pluginBackendStarted", refresh);
OpenKneeboard.addEventListener("pluginBackendStopped", () => {
  state = null; // don't show stale data as live
  draw();
});
addEventListener("resize", draw);
initUnits(draw).then(refresh);
