// Panel del brazo — Grupo Matías
// Debe coincidir con brazo_esp32.ino (mismos nombres y límites).
const STEP = 10;
const JOINTS = [
  { key: 'base',     label: 'Base',                 min: 45,  home: 90, max: 135 },
  { key: 'hombro',   label: 'Hombro',               min: -90, home: 0,  max: 90, note: '0 = recto arriba · + frente · − atrás' },
  { key: 'codo',     label: 'Codo',                 min: 60,  home: 90, max: 120 },
  { key: 'rotacion', label: 'Rotación antebrazo',   min: 45,  home: 90, max: 135 },
  { key: 'muneca',   label: 'Muñeca',               min: 45,  home: 90, max: 135 },
  { key: 'pinza',    label: 'Garra',                min: 35,  home: 60, max: 90  },
];
const BROKER_URL = 'wss://broker.hivemq.com:8884/mqtt';
const STALE_MS = 7000;

const $ = id => document.getElementById(id);
let client = null, base = '', lastSeen = 0;
let angles = JOINTS.map(j => j.home);   // lo que confirma el ESP32
let targets = JOINTS.map(j => j.home);  // lo último que pedimos

const alive = () => client && client.connected && Date.now() - lastSeen < STALE_MS;
const clamp = (v, j) => Math.max(j.min, Math.min(j.max, v));

function log(t) {
  const el = $('log');
  el.textContent = new Date().toLocaleTimeString() + '  ' + t + '\n' + el.textContent;
  el.textContent = el.textContent.slice(0, 5000);
}

// ---------- Controles ----------
JOINTS.forEach((j, i) => {
  const d = document.createElement('div');
  d.className = 'joint';
  d.innerHTML = `
    <div><div class="name">${j.label}</div><div class="range">${j.min}° – ${j.max}° · inicio ${j.home}°${j.note ? '<br>' + j.note : ''}</div></div>
    <div class="val"><span id="v${i}">${j.home}°</span><small id="t${i}">objetivo ${j.home}°</small></div>
    <div class="bar"><i id="b${i}"></i></div>
    <div class="btns">
      <button id="m${i}">− ${STEP}°</button>
      <button class="plus" id="p${i}">+ ${STEP}°</button>
    </div>`;
  $('joints').append(d);
  $('m' + i).onclick = () => step(i, -STEP);
  $('p' + i).onclick = () => step(i, +STEP);
});

function step(i, delta) {
  const j = JOINTS[i];
  const next = clamp(targets[i] + delta, j);
  if (next === targets[i]) { log(`${j.label}: ya está en el límite (${next}°)`); return; }
  send(i, next);
}

function send(i, value) {
  if (!alive()) { log('El ESP32 no responde. No se envió.'); return; }
  const j = JOINTS[i];
  targets[i] = value;
  client.publish(`${base}/cmd/${j.key}`, String(value), { qos: 0, retain: false });
  log(`ENVÍO ${j.key} → ${value}°`);
  render();
}

let bailando = false;
$('dance').onclick = () => {
  if (!alive()) { log('El ESP32 no responde. No se envió.'); return; }
  client.publish(`${base}/cmd/baile`, bailando ? '0' : '1', { qos: 0, retain: false });
  log(bailando ? 'ENVÍO detener baile' : 'ENVÍO iniciar baile');
};
function setDance(on) {
  bailando = on;
  $('dance').textContent = on ? '■ Detener baile' : '♪ Modo baile';
  $('dance').classList.toggle('on', on);
  if (!on) targets = [...angles];
}

$('home').onclick = () => {
  if (!alive()) { log('El ESP32 no responde. No se envió.'); return; }
  client.publish(`${base}/cmd/home`, '1', { qos: 0, retain: false });
  targets = JOINTS.map(j => j.home);
  log('ENVÍO home');
  render();
};

// ---------- Dibujo ----------
function render() {
  const ok = alive();
  $('dot').className = 'dot' + (ok ? ' on' : client && client.connected ? ' wait' : '');
  JOINTS.forEach((j, i) => {
    $('v' + i).textContent = angles[i] + '°';
    $('t' + i).textContent = 'objetivo ' + targets[i] + '°';
    $('b' + i).style.width = ((angles[i] - j.min) / (j.max - j.min) * 100) + '%';
    $('m' + i).disabled = !ok || targets[i] <= j.min;
    $('p' + i).disabled = !ok || targets[i] >= j.max;
  });
  $('home').disabled = !ok;
  $('dance').disabled = !ok;

  const [b, h, c, r, m, p] = angles;
  $('base-needle').setAttribute('transform', `rotate(${b - 90})`);
  $('rot-needle').setAttribute('transform', `rotate(${r - 90})`);
  $('g-upper').setAttribute('transform', `translate(200,290) rotate(${h})`);
  $('g-fore').setAttribute('transform', `translate(1,-110) rotate(${c - 90})`);
  $('g-wrist').setAttribute('transform', `translate(0,-92) rotate(${m - 90})`);
  const open = (p - 35) / (90 - 35);           // 0 cerrada · 1 abierta
  const spread = 2 + open * 10, tilt = open * 14;
  $('finger-l').setAttribute('transform', `translate(${-6 - spread},-28) rotate(${-tilt})`);
  $('finger-r').setAttribute('transform', `translate(${6 + spread},-28) rotate(${tilt})`);
}

// ---------- MQTT ----------
$('connect').onclick = () => {
  const g = $('group').value.trim();
  if (!/^[a-zA-Z0-9_-]{3,48}$/.test(g)) { $('status').textContent = 'Identificador inválido.'; return; }
  if (!window.mqtt) { $('status').textContent = 'Falta mqtt.min.js en la carpeta.'; return; }
  if (client) client.end(true);
  base = g + '/brazo';
  lastSeen = 0;
  $('status').textContent = 'Conectando al broker…';
  const c = mqtt.connect(BROKER_URL, { clientId: 'web-' + Math.random().toString(16).slice(2, 10), reconnectPeriod: 3000 });
  client = c;
  c.on('connect', () => {
    if (client !== c) return;
    c.subscribe(base + '/state/#');
    $('status').textContent = 'Broker conectado · Esperando al ESP32…';
    log('Suscrito a ' + base + '/state/#');
    render();
  });
  c.on('message', (topic, msg) => {
    if (client !== c) return;
    const t = msg.toString();
    if (topic === base + '/state/posicion') {
      let d; try { d = JSON.parse(t); } catch { return; }
      const first = !lastSeen;
      JOINTS.forEach((j, i) => { if (Number.isInteger(d[j.key])) angles[i] = d[j.key]; });
      if (first || bailando) targets = [...angles];
      lastSeen = Date.now();
      $('status').textContent = 'ESP32 conectado · ' + new Date().toLocaleTimeString();
      render();
    } else if (topic === base + '/state/conexion') {
      log('ESP32 ' + t);
      if (t === 'offline') { lastSeen = 0; $('status').textContent = 'El ESP32 se desconectó.'; render(); }
    } else if (topic === base + '/state/baile') {
      setDance(t === 'on');
      log('Baile ' + t);
    } else if (topic === base + '/state/aviso') {
      log('ESP32: ' + t);
    }
  });
  c.on('close', () => { if (client === c) { $('status').textContent = 'Reconectando…'; render(); } });
};

setInterval(render, 1000);
render();
