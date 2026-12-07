// SentinelDrive dashboard — pure MQTT-over-WebSocket client (contract: docs/mqtt-contract.md)
const $ = (id) => document.getElementById(id);
const qs = new URLSearchParams(location.search);
// served by the cloud stack (Caddy) → same-origin secure WebSocket; locally → ws://localhost:9001
if (location.protocol === "https:") $("brokerUrl").value = `wss://${location.host}/mqtt`;
if (qs.get("broker")) $("brokerUrl").value = qs.get("broker");
if (qs.get("user")) $("userIn").value = qs.get("user");
if (qs.get("device")) $("deviceIn").value = qs.get("device");

let client = null, root = "", lastTelem = null, histRows = [], histCols = [];
const N = 90; // points in live charts

// ---------- charts
Chart.defaults.color = "#8b949e"; Chart.defaults.borderColor = "#262d37"; Chart.defaults.font.size = 11;
const mkLine = (el, sets, y2) => new Chart(el, {
  type: "line",
  data: { labels: [], datasets: sets.map((s) => ({ label: s[0], borderColor: s[1], data: [], pointRadius: 0, tension: .3, borderWidth: 2, yAxisID: s[2] || "y" })) },
  options: { animation: false, responsive: true, interaction: { mode: "index", intersect: false },
    scales: { x: { ticks: { maxTicksLimit: 6 } }, y: { position: "left" }, ...(y2 ? { y2: { position: "right", grid: { drawOnChartArea: false } } } : {}) } },
});
const chClimate = mkLine($("chClimate"), [["Temp °C", "#f0883e"], ["CO ppm", "#a371f7", "y2"]], true);
const chDyn = mkLine($("chDyn"), [["Vitesse", "#3fb6ff"], ["g", "#f85149", "y2"]], true);
const chHist = mkLine($("chHist"), [["Temp °C", "#f0883e"], ["Vitesse", "#3fb6ff"], ["CO ppm", "#a371f7", "y2"]], true);
function push(ch, label, vals) {
  ch.data.labels.push(label); vals.forEach((v, i) => ch.data.datasets[i].data.push(v));
  if (ch.data.labels.length > N) { ch.data.labels.shift(); ch.data.datasets.forEach((d) => d.data.shift()); }
  ch.update("none");
}

// ---------- map
const map = L.map("map", { zoomControl: false }).setView([36.8065, 10.1815], 14);
L.tileLayer("https://tile.openstreetmap.org/{z}/{x}/{y}.png", { maxZoom: 19, attribution: "© OpenStreetMap" }).addTo(map);
const car = L.circleMarker([36.8065, 10.1815], { radius: 8, color: "#3fb6ff", fillOpacity: .9 }).addTo(map);
const trail = L.polyline([], { color: "#3fb6ff", weight: 3, opacity: .5 }).addTo(map);

// ---------- MQTT
function connect() {
  if (client) client.end(true);
  const dev = $("deviceIn").value.trim(); $("devId").textContent = dev; root = `sentinel/${dev}/`;
  $("twinCtl").hidden = /wokwi/.test(dev);   // scenario buttons only drive the Python twin
  client = mqtt.connect($("brokerUrl").value.trim(), { clientId: "dash-" + Math.random().toString(16).slice(2, 8), reconnectPeriod: 2000,
    ...($("userIn").value.trim() ? { username: $("userIn").value.trim(), password: $("passIn").value } : {}) });
  $("brokerState").textContent = "connexion…";
  client.on("connect", () => {
    $("brokerState").textContent = "broker ✓";
    client.subscribe(root + "#");
    send("config/get", {}); send("ai/list", {});
  });
  client.on("close", () => ($("brokerState").textContent = "broker ✗"));
  client.on("message", (topic, payload) => {
    let d; try { d = JSON.parse(payload.toString()); } catch { return; }
    const h = handlers[topic.slice(root.length)]; if (h) h(d);
  });
}
const rid = () => Math.random().toString(36).slice(2, 9);
function send(sfx, obj) {
  if (!client || !client.connected) { $("ack").textContent = "✗ broker non connecté"; return; }
  client.publish(root + sfx, JSON.stringify(obj), { qos: 1 });
  // a broker with ACLs silently drops writes from anonymous clients (MQTT 3.1.1) → tell the user why nothing happens
  if (!$("userIn").value.trim() && location.protocol === "https:" && !["config/get", "ai/list"].includes(sfx))
    $("ack").textContent = "lecture seule — saisissez user / mot de passe pour commander";
}
function cmd(action, value) { $("ack").textContent = `→ ${action} ${value ?? ""}`; send("cmd", { req_id: rid(), action, value }); }

// every value coming from MQTT is untrusted (any publisher on the broker) → escape before innerHTML
const esc = (v) => String(v ?? "").replace(/[&<>"']/g, (c) => ({ "&": "&amp;", "<": "&lt;", ">": "&gt;", '"': "&quot;", "'": "&#39;" })[c]);
const fmt = (v, d = 1) => (v === undefined || v === null || !isFinite(v) ? "–" : Number(v).toFixed(d));
const t2s = (ts) => (isFinite(ts) && ts > 1e9 ? new Date(ts * 1000).toLocaleTimeString() : new Date().toLocaleTimeString() + "*");   // * = device clock not synced yet (NTP), arrival time shown

const handlers = {
  status(d) {
    $("online").textContent = d.online ? "online" : "offline"; $("online").className = "pill " + (d.online ? "on" : "off");
    if (d.fw) $("fw").textContent = `fw ${d.fw} · RSSI ${d.rssi ?? "?"} dBm`;
    if (d.power_mode) $("mode").textContent = d.power_mode;
  },
  telemetry(d) {
    lastTelem = d;
    const set = (id, v, dec, alert) => { $(id).textContent = fmt(v, dec); $(id).parentElement.classList.toggle("alert", !!alert); };
    const c = cfg || {};
    set("k_speed", d.speed_kmh, 0); set("k_g", d.g, 2, d.g > (c.crash_g || 3)); set("k_temp", d.temp, 1, d.temp > (c.heat_c || 35));
    set("k_hum", d.hum, 0); set("k_co", d.co_ppm, 0, d.co_ppm > (c.co_ppm_max || 35)); set("k_dist", d.dist_cm, 0, d.dist_cm < (c.park_cm || 40));
    set("k_lux", d.lux, 0); set("k_batt", d.batt_v, 2, d.batt_v < 11.6);
    if (d.power_mode) $("mode").textContent = d.power_mode;
    $("flags").innerHTML = ["engine", "occupancy", "armed", "pir", "fan", "lights", "buzzer"].map((k) => `<span class="${d[k] ? "on" : ""}">${esc(k)}</span>`).join("") + `<span>LED: ${esc(d.led || "off")}</span>`;
    const lbl = t2s(d.ts);
    push(chClimate, lbl, [d.temp, d.co_ppm]); push(chDyn, lbl, [d.speed_kmh, d.g]);
    if (d.lat) { car.setLatLng([d.lat, d.lon]); trail.addLatLng([d.lat, d.lon]); if (trail.getLatLngs().length > 400) trail.getLatLngs().shift(); }
  },
  event(d) {
    const li = document.createElement("li"); li.className = "s" + Math.min(3, Math.max(1, parseInt(d.severity) || 1));
    li.innerHTML = `<b>${esc(d.type)}</b> — ${esc(d.msg)}<small>${t2s(d.ts)} · ${esc(d.source || "device")}</small>`;
    $("events").prepend(li); while ($("events").children.length > 60) $("events").lastChild.remove();
  },
  risk(d) {
    const s = Math.round(Number(d.score) || 0); $("riskScore").textContent = s; $("riskLevel").textContent = d.level;
    const col = s >= 70 ? "var(--bad)" : s >= 40 ? "var(--warn)" : "var(--ok)";
    const arc = $("gaugeArc"); arc.style.strokeDashoffset = 157 * (1 - Math.min(s, 100) / 100); arc.style.stroke = col;
    $("riskAdvice").textContent = d.advice || "";
    $("riskFactors").innerHTML = Object.entries(d.factors || {}).filter(([, v]) => v > 0).map(([k, v]) => `<span>${esc(k)} +${Math.round(v)}</span>`).join("");
  },
  "config/state"(d) { cfg = d; renderCfg(d); },
  ack(d) { $("ack").textContent = `${d.ok ? "✓" : "✗"} ${d.msg || ""}`; $("ack").className = d.ok ? "ok" : "bad"; },
  "ai/files"(d) { $("aiFiles").innerHTML = (d.files || []).map((f) => `<option>${esc(f)}</option>`).join(""); },
  "ai/result"(d) {
    const det = (d.detections || []).map((x) => `${esc(x.cls)} ${fmt(x.score * 100, 0)}%`).join(", ") || "aucune détection";
    $("aiResult").innerHTML = `<div class="cmd">${esc(d.command)}</div><div>${esc(d.file)} · ${det}</div><div class="muted">${d.executed ? "commande exécutée" : "non exécutée"}${d.where === "edge" ? " (YOLO sur le nœud edge)" : ""} · ${esc(d.latency_ms ?? "?")} ms${d.error ? " · " + esc(d.error) : ""}</div>`;
  },
  "history/data"(d) {
    if (d.chunk === 0) histRows = []; histCols = d.cols || histCols; histRows.push(...(d.rows || []));
    if (d.last) renderHist();
  },
  "vision/driver"(d) {
    $("v_perclos").textContent = fmt(d.perclos * 100, 0) + "%"; $("v_yaw").textContent = fmt(d.yaw, 0) + "°";
    flag("v_drowsy", d.drowsy); flag("v_phone", d.phone); flag("v_distracted", d.distracted); $("v_dfps").textContent = fmt(d.fps, 0);
  },
  "vision/road"(d) {
    const objs = d.objects || []; const near = objs.filter((o) => o.in_path).sort((a, b) => a.dist_m - b.dist_m)[0];
    $("v_nobj").textContent = objs.length; $("v_near").textContent = near ? `${near.cls} ${fmt(near.dist_m, 1)} m` : "–";
    $("v_ttc").textContent = near && near.ttc_s ? fmt(near.ttc_s, 1) + " s" : "–";
    flag("v_fcw", d.fcw); $("v_lane").textContent = d.lane_offset == null ? "–" : fmt(d.lane_offset, 2); $("v_rfps").textContent = fmt(d.fps, 0);
  },
  "vision/frame"(d) {
    const img = ["road", "driver"].includes(d.src) && $("frame_" + d.src);
    if (img && /^[A-Za-z0-9+/=]+$/.test(d.jpg_b64 || "")) img.src = "data:image/jpeg;base64," + d.jpg_b64;
  },
};
function flag(id, v) { $(id).textContent = v ? "OUI" : "non"; $(id).className = v ? "bad" : "ok"; }

// ---------- config form
let cfg = null;
function renderCfg(c) {
  const f = $("cfgForm"); f.innerHTML = "";
  const fields = { ...c, wifi_pass: "" };
  for (const [k, v] of Object.entries(fields)) {
    const isBool = typeof v === "boolean";
    f.insertAdjacentHTML("beforeend", `<label>${esc(k)}<input name="${esc(k)}" ${isBool ? `type="checkbox" ${v ? "checked" : ""}` : `value="${esc(v)}" ${k === "wifi_pass" ? 'type="password" placeholder="(inchangé)"' : ""}`}></label>`);
  }
}
$("cfgSave").onclick = () => {
  const out = { req_id: rid() };
  for (const el of $("cfgForm").elements) {
    if (el.type === "checkbox") out[el.name] = el.checked;
    else if (el.name === "wifi_pass") { if (el.value) out.wifi_pass = el.value; }
    else out[el.name] = el.value !== "" && !isNaN(el.value) ? Number(el.value) : el.value;
  }
  send("config/set", out);
};
$("cfgGet").onclick = () => send("config/get", {});

// ---------- history
$("histGet").onclick = () => {
  const r = Number($("histRange").value), now = Date.now() / 1000;
  send("history/get", { req_id: rid(), from: r ? now - r : 0, to: now + 60, limit: 2000 });
  $("histInfo").textContent = "requête envoyée…";
};
function renderHist() {
  const i = (n) => histCols.indexOf(n);
  chHist.data.labels = histRows.map((r) => (r[i("ts")] > 1e9 ? t2s(r[i("ts")]) : "–"));
  chHist.data.datasets[0].data = histRows.map((r) => r[i("temp")]);
  chHist.data.datasets[1].data = histRows.map((r) => r[i("speed_kmh")]);
  chHist.data.datasets[2].data = histRows.map((r) => r[i("co_ppm")]);
  chHist.update();
  $("histInfo").textContent = `${histRows.length} enregistrements`;
}
$("histCsv").onclick = () => {
  const csv = [histCols.join(","), ...histRows.map((r) => r.join(","))].join("\n");
  const a = document.createElement("a"); a.href = URL.createObjectURL(new Blob([csv], { type: "text/csv" }));
  a.download = "sentinel_history.csv"; a.click();
};

// ---------- buttons
document.querySelectorAll("[data-cmd]").forEach((b) => (b.onclick = () => {
  let v = b.dataset.val; if (v === "true") v = true; else if (v === "false") v = false; else if (v && !isNaN(v)) v = Number(v);
  cmd(b.dataset.cmd, v);
}));
document.querySelectorAll("[data-scn]").forEach((b) => (b.onclick = () => send("sim/scenario", { name: b.dataset.scn })));
$("aiList").onclick = () => send("ai/list", {});
$("aiRun").onclick = () => { $("aiResult").textContent = "inférence…"; send("ai/infer", { req_id: rid(), file: $("aiFiles").value }); };
$("connectBtn").onclick = connect;
connect();
