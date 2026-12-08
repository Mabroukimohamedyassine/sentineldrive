// SentinelDrive dashboard — pure MQTT-over-WebSocket client (contract: docs/mqtt-contract.md)
const $ = (id) => document.getElementById(id);
const qs = new URLSearchParams(location.search);
// served by the cloud stack (Caddy) → same-origin secure WebSocket; locally → ws://localhost:9001
if (location.protocol === "https:") $("brokerUrl").value = `wss://${location.host}/mqtt`;
if (qs.get("broker")) $("brokerUrl").value = qs.get("broker");
if (qs.get("user")) $("userIn").value = qs.get("user");
if (qs.get("device")) $("deviceIn").value = qs.get("device");

let client = null, root = "", lastTelem = null, histRows = [], histCols = [], isWokwi = false;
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
  isWokwi = /wokwi/.test(dev);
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
    flowTelemetry(d);
    if (d.lat) { car.setLatLng([d.lat, d.lon]); trail.addLatLng([d.lat, d.lon]); if (trail.getLatLngs().length > 400) trail.getLatLngs().shift(); }
  },
  event(d) {
    const li = document.createElement("li"); li.className = "s" + Math.min(3, Math.max(1, parseInt(d.severity) || 1));
    li.innerHTML = `<b>${esc(d.type)}</b> — ${esc(d.msg)}<small>${t2s(d.ts)} · ${esc(d.source || "device")}</small>`;
    $("events").prepend(li); while ($("events").children.length > 60) $("events").lastChild.remove();
    flowEvent(d);
  },
  risk(d) {
    const s = Math.round(Number(d.score) || 0); $("riskScore").textContent = s; $("riskLevel").textContent = d.level;
    const col = s >= 70 ? "var(--bad)" : s >= 40 ? "var(--warn)" : "var(--ok)";
    const arc = $("gaugeArc"); arc.style.strokeDashoffset = 157 * (1 - Math.min(s, 100) / 100); arc.style.stroke = col;
    $("riskAdvice").textContent = d.advice || "";
    $("riskFactors").innerHTML = Object.entries(d.factors || {}).filter(([, v]) => v > 0).map(([k, v]) => `<span>${esc(k)} +${Math.round(v)}</span>`).join("");
    formulaLive(d, s);
  },
  "config/state"(d) { cfg = d; renderCfg(d); flowRender(); },
  ack(d) { $("ack").textContent = `${d.ok ? "✓" : "✗"} ${d.msg || ""}`; $("ack").className = d.ok ? "ok" : "bad"; aiAck(d); },
  cmd(d) { aiCmd(d); },
  scenario(d) { scnShow(d); },
  "ai/files"(d) { $("aiFiles").innerHTML = (d.files || []).map((f) => `<option>${esc(f)}</option>`).join(""); },
  "ai/result"(d) { aiResultShow(d); },

  "history/data"(d) {
    if (d.chunk === 0) histRows = []; histCols = d.cols || histCols; histRows.push(...(d.rows || []));
    if (d.last) renderHist();
  },
  "vision/driver"(d) { showVision();
    $("v_perclos").textContent = fmt(d.perclos * 100, 0) + "%"; $("v_yaw").textContent = fmt(d.yaw, 0) + "°";
    flag("v_drowsy", d.drowsy); flag("v_phone", d.phone); flag("v_distracted", d.distracted); $("v_dfps").textContent = fmt(d.fps, 0);
  },
  "vision/road"(d) { showVision();
    const objs = d.objects || []; const near = objs.filter((o) => o.in_path).sort((a, b) => a.dist_m - b.dist_m)[0];
    $("v_nobj").textContent = objs.length; $("v_near").textContent = near ? `${near.cls} ${fmt(near.dist_m, 1)} m` : "–";
    $("v_ttc").textContent = near && near.ttc_s ? fmt(near.ttc_s, 1) + " s" : "–";
    flag("v_fcw", d.fcw); $("v_lane").textContent = d.lane_offset == null ? "–" : fmt(d.lane_offset, 2); $("v_rfps").textContent = fmt(d.fps, 0);
  },
  "vision/frame"(d) { showVision();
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
// guided scenario: the Wokwi board replays scripted sensor values (cmd "scenario"); the Python twin has its own topic
document.querySelectorAll("[data-scn]").forEach((b) => (b.onclick = () => {
  const n = b.dataset.scn;
  if (isWokwi) cmd("scenario", n); else send("sim/scenario", { name: n === "stop" ? "drive" : n });
}));
$("aiList").onclick = () => send("ai/list", {});
// ---------- decision chain: sensors → firmware rules → actuators (animated from telemetry + events)
// Mirrors the rules in wokwi/sketch.ino and firmware/main/events.c; thresholds come from the live config.
const C = () => ({ crash_g: 3, brake_g: 0.45, co_ppm_max: 35, heat_c: 35, park_cm: 40, auto_lights_lux: 80, ...(cfg || {}) });
const SENSORS = [
  { id: "temp", label: "Température (DHT22)", unit: "°C", key: "temp", max: 50, dec: 1, thr: (c) => c.heat_c, above: true },
  { id: "co", label: "CO (MQ-7)", unit: "ppm", key: "co_ppm", max: 120, dec: 0, thr: (c) => c.co_ppm_max, above: true },
  { id: "g", label: "Accélération (MPU6050)", unit: "g", key: "g", max: 5, dec: 2, thr: (c) => c.crash_g, above: true },
  { id: "speed", label: "Vitesse", unit: "km/h", key: "speed_kmh", max: 80, dec: 0 },
  { id: "dist", label: "Obstacle (HC-SR04)", unit: "cm", key: "dist_cm", max: 300, dec: 0, thr: (c) => c.park_cm, above: false },
  { id: "lux", label: "Luminosité (LDR)", unit: "lux", key: "lux", max: 500, dec: 0, thr: (c) => c.auto_lights_lux, above: false },
  { id: "occ", label: "Présence (PIR)", key: "occupancy", bool: true },
  { id: "engine", label: "Contact moteur", key: "engine", bool: true },
  { id: "armed", label: "Alarme armée", key: "armed", bool: true },
];
const RULES = [
  { id: "crash", ev: "CRASH", label: "Accident", txt: (c) => `g > ${c.crash_g} g`, in: ["g"], out: ["buzzer", "led", "cloud"],
    test: (t, c) => t.g > c.crash_g },
  { id: "brake", ev: "HARSH_BRAKE", label: "Freinage brusque", txt: (c) => `décélération > ${c.brake_g} g`, in: ["speed"], out: ["buzzer", "cloud"] },
  { id: "co", ev: "CO_ALERT", label: "Monoxyde de carbone", txt: (c) => `CO > ${c.co_ppm_max} ppm`, in: ["co"], out: ["fan", "buzzer", "led", "cloud"],
    test: (t, c) => t.co_ppm > c.co_ppm_max },
  { id: "heat", ev: "HEATSTROKE_RISK", label: "Enfant / animal oublié", txt: (c) => `T > ${c.heat_c} °C ∧ présence ∧ moteur OFF`, in: ["temp", "occ", "engine"],
    out: ["fan", "buzzer", "led", "cloud"], test: (t, c) => t.temp > c.heat_c && t.occupancy && !t.engine, watch: (t, c) => t.occupancy && !t.engine },
  { id: "theft", ev: "THEFT", label: "Vol / intrusion", txt: () => "armée ∧ (mouvement ∨ choc), après 10 s", in: ["armed", "occ", "g"],
    out: ["buzzer", "lights", "led", "cloud"], watch: (t) => t.armed },
  { id: "park", ev: "PARK_PROXIMITY", label: "Aide au stationnement", txt: (c) => `moteur ON ∧ v < 8 ∧ d < ${c.park_cm} cm`, in: ["engine", "speed", "dist"],
    out: ["buzzer", "cloud"], test: (t, c) => t.engine && t.speed_kmh < 8 && t.dist_cm < c.park_cm, watch: (t, c) => t.engine && t.dist_cm < 2 * c.park_cm },
  { id: "lights", label: "Feux automatiques", txt: (c) => `moteur ON ∧ lux < ${c.auto_lights_lux}`, in: ["engine", "lux"], out: ["lights"],
    test: (t, c) => t.engine && t.lux < c.auto_lights_lux },
];
const ACTS = [
  { id: "buzzer", ico: "🔔", label: "Buzzer", key: "buzzer", cls: "buz" },
  { id: "led", ico: "●", label: "LED d'état", key: "led" },
  { id: "fan", ico: "✲", label: "Ventilateur (relais)", key: "fan", cls: "fan" },
  { id: "lights", ico: "💡", label: "Feux", key: "lights" },
  { id: "cloud", ico: "📡", label: "Alerte MQTT", sub: "tableau de bord, fusion, Alexa", cls: "cloud" },
];
const LEDC = { red: "#f85149", green: "#2ea043", blue: "#3fb6ff", yellow: "#e3b341" };
const evAt = {}; let flowT = {}, cloudUntil = 0;

function flowBuild() {
  $("fSensors").innerHTML = SENSORS.map((s) => `<div class="sn" id="sn_${s.id}"><label>${s.label}</label><div class="val"><span id="sv_${s.id}">–</span>${s.unit ? `<small>${s.unit}</small>` : ""}</div>` +
    (s.bool ? "" : `<div class="bar"><i id="sb_${s.id}"></i><u id="st_${s.id}" hidden></u></div>`) + `</div>`).join("");
  $("fActs").innerHTML = ACTS.map((a) => `<div class="ac ${a.cls || ""}" id="ac_${a.id}">${a.id === "led" ? `<span class="ledot" id="ledot"></span>` : `<span class="ico">${a.ico}</span>`}` +
    `<div><b>${a.label}</b><small id="as_${a.id}">${a.sub || "off"}</small></div></div>`).join("");
  flowRender();
}
function flowRender() {   // rule texts depend on the config thresholds
  const c = C();
  $("fRules").innerHTML = RULES.map((r) => `<div class="rl" id="rl_${r.id}"><b>${r.label}</b><span>${esc(r.txt(c))}${r.ev ? " → " + r.ev : ""}</span></div>`).join("");
  SENSORS.forEach((s) => { const u = $("st_" + s.id); if (u && s.thr) { u.hidden = false; u.style.left = Math.min(100, (s.thr(c) / s.max) * 100) + "%"; } });
  flowState(); requestAnimationFrame(flowLinks);
}
const tweens = {};
function tween(id, to, dec) {   // count up/down to the new value instead of jumping
  const el = $(id); if (!el) return;
  if (to === null || to === undefined || !isFinite(to)) { el.textContent = "–"; return; }
  const from = tweens[id] ?? to, tok = (tweens[id + "#"] || 0) + 1; tweens[id] = to; tweens[id + "#"] = tok;
  if (Math.abs(from - to) > 1e-9) { el.parentElement.parentElement.classList.remove("flip"); void el.offsetWidth; el.parentElement.parentElement.classList.add("flip"); }
  const t0 = performance.now(), D = 700;
  const step = (now) => { if (tweens[id + "#"] !== tok) return; const p = Math.min(1, (now - t0) / D), e = 1 - Math.pow(1 - p, 3);
    el.textContent = (from + (to - from) * e).toFixed(dec); if (p < 1) requestAnimationFrame(step); };
  requestAnimationFrame(step);
}
function flowTelemetry(d) {
  flowT = d; const c = C();
  for (const s of SENSORS) {
    const v = d[s.key], box = $("sn_" + s.id); if (!box) continue;
    if (s.bool) { $("sv_" + s.id).textContent = v ? "OUI" : "non"; box.classList.toggle("hot", !!v && s.id !== "engine"); continue; }
    tween("sv_" + s.id, Number(v), s.dec);
    $("sb_" + s.id).style.width = Math.max(0, Math.min(100, (Number(v) / s.max) * 100)) + "%";
    box.classList.toggle("hot", !!s.thr && isFinite(v) && (s.above ? v > s.thr(c) : v < s.thr(c)));
  }
  $("injected").hidden = !d.scenario;
  flowState();
}
function flowEvent(d) {
  evAt[d.type] = Date.now(); cloudUntil = Date.now() + 2500; flowState();
  setTimeout(flowState, 6100); setTimeout(flowState, 2600);
}
function flowState() {
  const t = flowT, c = C(), now = Date.now(), on = {};
  for (const r of RULES) {
    const fired = r.ev && evAt[r.ev] && now - evAt[r.ev] < 6000;
    const st = fired || (r.test && r.test(t, c)) ? "on" : r.watch && r.watch(t, c) ? "watch" : "";
    const el = $("rl_" + r.id); if (el) el.className = "rl " + st;
    on[r.id] = st;
  }
  const act = { buzzer: t.buzzer, fan: t.fan, lights: t.lights, led: t.led && t.led !== "off", cloud: now < cloudUntil };
  for (const a of ACTS) {
    const el = $("ac_" + a.id); if (!el) continue; el.classList.toggle("on", !!act[a.id]);
    if (a.id === "led") { $("as_led").textContent = t.led || "off"; $("ledot").style.background = LEDC[t.led] || "#30363d"; $("ledot").style.boxShadow = LEDC[t.led] ? `0 0 12px ${LEDC[t.led]}` : "none"; }
    else if (!a.sub) $("as_" + a.id).textContent = act[a.id] ? "ON" : "off";
  }
  flowOn = on; flowActs = act; flowLinksClass();
}
let flowOn = {}, flowActs = {};
function flowLinks() {   // draw the wires once per layout; their colour/animation follows the state
  const svg = $("flowSvg"), g = $("flowGrid"); if (!svg || !g.offsetWidth) return;
  const R = g.getBoundingClientRect(), pt = (el, side) => { const b = el.getBoundingClientRect(); return [side ? b.right - R.left : b.left - R.left, b.top + b.height / 2 - R.top]; };
  const path = (a, b) => { const mx = (a[0] + b[0]) / 2; return `M${a[0]},${a[1]} C${mx},${a[1]} ${mx},${b[1]} ${b[0]},${b[1]}`; };
  let h = "";
  for (const r of RULES) {
    const rl = $("rl_" + r.id); if (!rl) continue;
    for (const i of r.in) h += `<path class="link" data-r="${r.id}" d="${path(pt($("sn_" + i), 1), pt(rl, 0))}"/>`;
    for (const o of r.out) h += `<path class="link" data-r="${r.id}" data-a="${o}" d="${path(pt(rl, 1), pt($("ac_" + o), 0))}"/>`;
  }
  svg.innerHTML = h; flowLinksClass();
}
function flowLinksClass() {
  document.querySelectorAll("#flowSvg .link").forEach((p) => {
    const r = flowOn[p.dataset.r] === "on", a = p.dataset.a;
    p.classList.toggle("on", r && (!a || !!flowActs[a] || a === "cloud"));
  });
}
window.addEventListener("resize", () => requestAnimationFrame(flowLinks));

// ---------- guided scenario narration (published by the board)
let scnTimer = null;
function scnShow(d) {
  const steps = Array.isArray(d.steps) ? d.steps : [], cur = Number(d.step);
  $("scnNow").classList.toggle("run", !!d.running);
  $("scnName").textContent = d.running ? `▶ ${d.label || d.name}` : d.name ? `✓ ${d.label || d.name} — terminé` : "Aucun scénario";
  $("scnStep").textContent = d.running && steps[cur] ? steps[cur].text : d.name ? "Les capteurs reprennent les valeurs des pièces Wokwi." : "";
  $("scnSteps").innerHTML = steps.map((x, i) => `<li class="${i < cur || !d.running ? "done" : i === cur ? "cur" : ""}">${esc(x.text)}</li>`).join("");
  const bar = $("scnProg"), dur = Number(d.dur) || 1, t = Math.min(Number(d.t) || 0, dur);
  bar.style.transition = "none"; bar.style.width = (d.running ? (t / dur) * 100 : 100) + "%"; void bar.offsetWidth;
  if (d.running) { bar.style.transition = `width ${Math.max(0, dur - t) * 1.6}s linear`; bar.style.width = "100%"; }   // ×1.6: Wokwi runs slower than real time
}

// ---------- AI: stored or uploaded image → YOLO on the edge node → boxes → command → board
const CMDCOL = { STOP: "#f85149", PEDESTRIAN_ALERT: "#f85149", DRINK_WARNING: "#f85149", VEHICLE_AHEAD: "#e3b341", SLOW: "#e3b341", PHONE_WARNING: "#3fb6ff", PET_IN_CAR: "#3fb6ff" };
let aiReq = "", aiActs = {}, aiImg = null;
function pipe(k, state, text) { const li = document.querySelector(`#aiPipe li[data-k="${k}"]`); li.className = state; if (text !== undefined) li.querySelector("span").textContent = text; }
function aiStart(payload, label) {
  aiReq = rid(); aiActs = {};
  ["yolo", "map", "exec"].forEach((k) => pipe(k, "", "–"));
  pipe("img", "done", label); pipe("yolo", "wait", "inférence en cours");
  $("aiScan").hidden = false; $("aiResult").innerHTML = "";
  send("ai/infer", { req_id: aiReq, ...payload });
}
function drawImage(img, dets, iw, ih) {   // image + animated boxes
  const cv = $("aiCanvas"), k = Math.min(1, 640 / img.naturalWidth);
  cv.width = Math.round(img.naturalWidth * k); cv.height = Math.round(img.naturalHeight * k); cv.classList.add("show"); $("aiDrop").hidden = true;
  const ctx = cv.getContext("2d"), sx = cv.width / (iw || img.naturalWidth), sy = cv.height / (ih || img.naturalHeight), t0 = performance.now();
  const frame = (now) => {
    ctx.drawImage(img, 0, 0, cv.width, cv.height);
    let more = false;
    (dets || []).forEach((x, i) => {
      const p = Math.max(0, Math.min(1, (now - t0 - i * 160) / 450)); if (p < 1) more = true; if (p <= 0) return;
      const [bx, by, bw, bh] = x.box.map(Number), col = CMDCOL[x.command] || "#8b949e";
      const cx = (bx + bw / 2) * sx, cy = (by + bh / 2) * sy, w = bw * sx * p, h = bh * sy * p;
      ctx.globalAlpha = p; ctx.lineWidth = 3; ctx.strokeStyle = col; ctx.strokeRect(cx - w / 2, cy - h / 2, w, h);
      if (p === 1) { const tag = `${x.cls} ${Math.round(x.score * 100)}%`; ctx.font = "bold 14px system-ui"; const tw = ctx.measureText(tag).width + 10;
        ctx.fillStyle = col; ctx.fillRect(bx * sx, Math.max(0, by * sy - 20), tw, 20); ctx.fillStyle = "#0d1117"; ctx.fillText(tag, bx * sx + 5, Math.max(14, by * sy - 5)); }
      ctx.globalAlpha = 1;
    });
    if (more) requestAnimationFrame(frame);
  };
  requestAnimationFrame(frame);
}
function aiResultShow(d) {
  if (d.req_id && aiReq && d.req_id !== aiReq) return;
  $("aiScan").hidden = true;
  const dets = (d.detections || []).filter((x) => Array.isArray(x.box) && x.box.length === 4);
  if (d.error) { pipe("yolo", "", "erreur : " + d.error); return; }
  pipe("yolo", "done", `${dets.length} objet(s) · ${d.latency_ms ?? "?"} ms`);
  const top = dets.find((x) => x.command === d.command);
  pipe("map", "done", top ? `${top.cls} → ${d.command}` : `aucune classe utile → ${d.command}`);
  if (d.where !== "edge") pipe("exec", d.executed ? "done" : "", d.executed ? "exécutée sur l'appareil" : "non exécutée");
  else if (!Object.keys(aiActs).length) pipe("exec", "wait", "envoi des commandes à la carte");
  const rows = dets.map((x) => `<tr><td>${esc(x.cls)}</td><td><span class="sb" style="width:${fmt(x.score * 60, 0)}px"></span>${fmt(x.score * 100, 0)}%</td><td>${esc(x.command || "–")}</td></tr>`).join("");
  const col = CMDCOL[d.command] || "var(--ok)";
  $("aiResult").innerHTML = `<div class="cmd" style="color:${col}">${esc(d.command)}</div>` +
    (rows ? `<table class="dets">${rows}</table>` : `<div class="muted">aucun objet au-dessus du seuil</div>`);
  const show = (img) => drawImage(img, dets, d.img_w, d.img_h);
  if (/^[A-Za-z0-9+/=]+$/.test(d.preview_b64 || "")) { const im = new Image(); im.onload = () => show(im); im.src = "data:image/jpeg;base64," + d.preview_b64; }
  else if (aiImg) show(aiImg);
}
function aiCmd(d) {   // the edge node's commands to the board (req_id "ai-<request>-<n>")
  if (!aiReq || !String(d.req_id || "").startsWith(`ai-${aiReq}-`)) return;
  aiActs[d.req_id] = { txt: `${d.action} ${d.value}`, ok: false }; aiExec();
}
function aiAck(d) { if (aiActs[d.req_id]) { aiActs[d.req_id].ok = !!d.ok; aiExec(); } }
function aiExec() {
  const a = Object.values(aiActs), all = a.length && a.every((x) => x.ok);
  pipe("exec", all ? "done" : "wait", a.map((x) => `${x.txt} ${x.ok ? "✓" : "…"}`).join(" · ") + (all ? " — acquitté par la carte" : ""));
}
$("aiRun").onclick = () => { aiImg = null; aiStart({ file: $("aiFiles").value }, `${$("aiFiles").value} (stockée)`); };
function aiUpload(file) {
  if (!file || !/^image\//.test(file.type)) return;
  const im = new Image(); im.onload = () => {
    const k = Math.min(1, 960 / Math.max(im.naturalWidth, im.naturalHeight)), cv = document.createElement("canvas");
    cv.width = Math.round(im.naturalWidth * k); cv.height = Math.round(im.naturalHeight * k); cv.getContext("2d").drawImage(im, 0, 0, cv.width, cv.height);
    const url = cv.toDataURL("image/jpeg", 0.85), small = new Image();
    small.onload = () => { aiImg = small; drawImage(small, [], cv.width, cv.height); };
    small.src = url;
    $("aiUpName").textContent = file.name;
    aiStart({ file: file.name.replace(/[^\w.-]/g, "_").slice(0, 60), image_b64: url.split(",")[1] }, `${file.name} (importée, ${cv.width}×${cv.height})`);
  };
  im.src = URL.createObjectURL(file);
}
$("aiUpload").onchange = (e) => aiUpload(e.target.files[0]);
const view = $("aiView");
view.ondragover = (e) => { e.preventDefault(); view.classList.add("over"); };
view.ondragleave = () => view.classList.remove("over");
view.ondrop = (e) => { e.preventDefault(); view.classList.remove("over"); aiUpload(e.dataTransfer.files[0]); };
function showVision() { document.querySelectorAll(".vision[hidden]").forEach((e) => (e.hidden = false)); }
flowBuild();

// ---- risk formula card: light up the terms the fusion node is adding right now
function formulaLive(d, s) {
  const f = d.factors || {}, fmt = (v) => (Math.round(v * 10) / 10).toLocaleString("fr-FR");
  document.querySelectorAll(".ftab tr[data-k]").forEach((tr) => {
    const v = Number(f[tr.dataset.k]) || 0;
    tr.classList.toggle("on", v > 0); tr.querySelector(".fv").textContent = v > 0 ? "+" + fmt(v) : "–";
  });
  const terms = Object.entries(f).filter(([, v]) => v > 0).sort((a, b) => b[1] - a[1]);
  const sum = terms.reduce((a, [, v]) => a + v, 0);
  const lvl = d.level || (s >= 70 ? "HIGH" : s >= 40 ? "MEDIUM" : "LOW");
  $("fLive").textContent = terms.length
    ? `R = min(100, ${terms.map(([k, v]) => `${k} ${fmt(v)}`).join(" + ")}) = min(100, ${fmt(sum)}) = ${fmt(Math.min(100, sum))} → ${lvl}`
    : `R = 0 → ${lvl} (aucun terme actif)`;
  $("fLive").parentElement.className = "flive" + (s >= 70 ? " bad" : s >= 40 ? " warn" : "");
}

$("connectBtn").onclick = connect;
connect();
