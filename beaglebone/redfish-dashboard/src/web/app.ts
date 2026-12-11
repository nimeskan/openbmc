// The dashboard page: loads /api/state once, then follows /api/stream.

import { clock, drawChart, esc, nearest, type ChartGeometry } from './chart.js';
import type {
  DashboardEvent, Sample, SensorInfo, StateResponse, UpdateMessage, ConnectionStatus, BmcInfo,
} from '../shared/types.js';

interface Sensor {
  info: SensorInfo;
  latest: Sample | null;
  history: Array<[number, number | null]>;
  card?: HTMLElement;
  geometry?: ChartGeometry;
}

const sensors = new Map<string, Sensor>();
let events: DashboardEvent[] = [];
let status: ConnectionStatus = { connected: false, lastPoll: null, lastError: null, pollMs: null };
let bmc: BmcInfo | null = null;
let historyMs = 60 * 60_000;
let windowMs = load('windowMs', 15 * 60_000);
let streamOk = false;

const $ = <T extends HTMLElement>(id: string) => document.getElementById(id) as T;

// ---------------------------------------------------------------- formatting

const UNIT_TEXT: Record<string, string> = { Cel: '°C', V: 'V', A: 'A', W: 'W', RPM: 'RPM', '%': '%', Pa: 'Pa', J: 'J' };

function unitText(u: string | null): string {
  return u ? (UNIT_TEXT[u] ?? u) : '';
}

function formatter(info: SensorInfo): (v: number) => string {
  if (info.units === 'V' || info.units === 'A') return (v) => v.toFixed(3);
  return (v) => {
    const r = Math.round(v * 100) / 100;
    return Math.abs(r) >= 1000 ? r.toFixed(0) : String(r);
  };
}

type Level = 'ok' | 'warning' | 'critical' | 'unavailable' | 'unknown';

function level(s: Sample | null): Level {
  if (!s) return 'unknown';
  if (s.state && s.state !== 'Enabled') return 'unavailable';
  if (s.health === 'Critical') return 'critical';
  if (s.health === 'Warning') return 'warning';
  return s.health === 'OK' ? 'ok' : 'unknown';
}

const LEVEL_TEXT: Record<Level, string> = {
  ok: 'OK', warning: 'Warning', critical: 'Critical', unavailable: 'Unavailable', unknown: '—',
};

// ---------------------------------------------------------------- loading

async function loadState(): Promise<void> {
  const res = await fetch('/api/state', { cache: 'no-store' });
  const st = (await res.json()) as StateResponse;
  bmc = st.bmc;
  status = st.status;
  historyMs = st.historyMs;
  events = st.events;
  const seen = new Set<string>();
  for (const s of st.sensors) {
    seen.add(s.info.id);
    const existing = sensors.get(s.info.id);
    if (existing) Object.assign(existing, { info: s.info, latest: s.latest, history: s.history });
    else sensors.set(s.info.id, { info: s.info, latest: s.latest, history: s.history });
  }
  for (const id of [...sensors.keys()]) if (!seen.has(id)) sensors.delete(id);
  renderAll();
}

function follow(): void {
  const es = new EventSource('/api/stream');
  es.addEventListener('open', () => {
    if (!streamOk) {
      streamOk = true;
      void loadState();  // fill in whatever was missed while disconnected
    }
  });
  es.addEventListener('error', () => {
    streamOk = false;
    renderHeader();
  });
  es.addEventListener('update', (e) => {
    const u = JSON.parse((e as MessageEvent<string>).data) as UpdateMessage;
    applyUpdate(u);
  });
}

function applyUpdate(u: UpdateMessage): void {
  status = u.status;
  let structural = false;
  const ids = new Set(u.infos.map((i) => i.id));
  for (const info of u.infos) {
    const s = sensors.get(info.id);
    if (s) s.info = info;
    else {
      sensors.set(info.id, { info, latest: null, history: [] });
      structural = true;
    }
  }
  for (const id of [...sensors.keys()]) {
    if (!ids.has(id) && u.infos.length) {
      sensors.delete(id);
      structural = true;
    }
  }
  const oldest = Date.now() - historyMs;
  for (const [id, sample] of Object.entries(u.samples)) {
    const s = sensors.get(id);
    if (!s) continue;
    s.latest = sample;
    s.history.push([sample.t, sample.v]);
    while (s.history.length && s.history[0]![0] < oldest) s.history.shift();
  }
  if (u.events.length) events = events.concat(u.events).slice(-300);
  if (structural) renderAll();
  else {
    renderHeader();
    renderSummary();
    for (const s of sensors.values()) updateCard(s);
    if (u.events.length) renderEvents();
  }
}

// ---------------------------------------------------------------- rendering

function renderAll(): void {
  renderHeader();
  renderSummary();
  renderCards();
  renderEvents();
}

function renderHeader(): void {
  const parts = [];
  if (bmc) {
    parts.push(esc(bmc.url));
    if (bmc.managerModel) parts.push(`Manager ${esc(bmc.managerModel)}`);
    if (bmc.firmwareVersion) parts.push(`firmware ${esc(bmc.firmwareVersion)}`);
    if (bmc.redfishVersion) parts.push(`Redfish ${esc(bmc.redfishVersion)}`);
  }
  $('bmc').innerHTML = parts.join('<span class="sep">·</span>') || 'Connecting…';

  let cls = 'live', text = 'Live';
  if (!streamOk) {
    cls = 'down';
    text = 'Dashboard server unreachable, reconnecting…';
  } else if (!status.connected) {
    cls = 'down';
    text = status.lastError ? `BMC: ${status.lastError}` : 'Connecting to the BMC…';
  } else if (status.lastPoll) {
    text = `Live · ${clock(status.lastPoll)}` + (status.pollMs !== null ? ` · poll ${status.pollMs} ms` : '');
  }
  const conn = $('conn');
  conn.className = `conn ${cls}`;
  conn.innerHTML = `<span class="dot"></span><span>${esc(text)}</span>`;
}

function renderSummary(): void {
  const counts: Record<Level, number> = { ok: 0, warning: 0, critical: 0, unavailable: 0, unknown: 0 };
  for (const s of sensors.values()) counts[level(s.latest)]++;
  const chips = [`<span class="chip">${sensors.size} sensor${sensors.size === 1 ? '' : 's'}</span>`];
  for (const l of ['ok', 'warning', 'critical', 'unavailable'] as Level[]) {
    chips.push(`<span class="chip ${l}${counts[l] ? '' : ' zero'}">${counts[l]} ${LEVEL_TEXT[l]}</span>`);
  }
  $('summary').innerHTML = chips.join('');
  for (const b of document.querySelectorAll<HTMLButtonElement>('#window button')) {
    b.classList.toggle('active', Number(b.dataset['ms']) === windowMs);
  }
}

function renderCards(): void {
  const root = $('chassis');
  root.innerHTML = '';
  if (!sensors.size) {
    root.innerHTML = `<p class="placeholder">${status.connected ? 'The BMC reports no sensors.' : 'Waiting for the BMC…'}</p>`;
    return;
  }
  // group by chassis, then by reading type, then by name
  const groups = new Map<string, Sensor[]>();
  for (const s of sensors.values()) {
    const key = `${s.info.chassisName}\u0000${s.info.chassisId}`;
    if (!groups.has(key)) groups.set(key, []);
    groups.get(key)!.push(s);
  }
  for (const [key, list] of groups) {
    const [name, id] = key.split('\u0000');
    list.sort((a, b) => (a.info.readingType ?? '').localeCompare(b.info.readingType ?? '') || a.info.name.localeCompare(b.info.name));
    const section = document.createElement('section');
    section.className = 'chassis';
    section.innerHTML = `<h2>${esc(name!)} <span class="muted small">/redfish/v1/Chassis/${esc(id!)}</span></h2><div class="grid"></div>`;
    const grid = section.querySelector('.grid')!;
    for (const s of list) {
      s.card = makeCard(s);
      grid.appendChild(s.card);
    }
    root.appendChild(section);
  }
  for (const s of sensors.values()) updateCard(s);
}

function makeCard(s: Sensor): HTMLElement {
  const el = document.createElement('article');
  el.className = 'card';
  el.innerHTML = `
    <div class="card-head">
      <div>
        <h3>${esc(s.info.name)}</h3>
        <div class="muted small">${esc(s.info.readingType ?? 'Sensor')} · ${esc(s.info.id)}</div>
      </div>
      <span class="pill"></span>
    </div>
    <div class="reading"><span class="value">—</span><span class="unit"></span></div>
    <div class="chart"></div>
    <div class="tooltip" hidden></div>
    <div class="stats"></div>
    <div class="card-foot">
      <span class="thresholds muted small"></span>
      <a class="small" href="/api/sensors/${encodeURIComponent(s.info.id)}.csv" download>CSV</a>
    </div>`;
  const chart = el.querySelector<HTMLElement>('.chart')!;
  const tip = el.querySelector<HTMLElement>('.tooltip')!;
  chart.addEventListener('mousemove', (e) => {
    if (!s.geometry) return;
    const svg = chart.querySelector('svg');
    if (!svg) return;
    const box = svg.getBoundingClientRect();
    const x = e.clientX - box.left;
    const p = x >= s.geometry.x0 && x <= s.geometry.x1 ? nearest(s.geometry, x) : null;
    const line = svg.querySelector<SVGLineElement>('.hover-line');
    if (!p || !line) {
      tip.hidden = true;
      line?.setAttribute('visibility', 'hidden');
      return;
    }
    const px = s.geometry.x0 + ((p[0] - s.geometry.from) / (s.geometry.to - s.geometry.from)) * (s.geometry.x1 - s.geometry.x0);
    line.setAttribute('x1', String(px));
    line.setAttribute('x2', String(px));
    line.setAttribute('visibility', 'visible');
    const fmt = formatter(s.info);
    tip.textContent = `${clock(p[0])}  ${p[1] === null ? 'no reading' : `${fmt(p[1])} ${unitText(s.info.units)}`}`;
    tip.hidden = false;
    tip.style.left = `${Math.min(px + 8, box.width - tip.offsetWidth - 4)}px`;
  });
  chart.addEventListener('mouseleave', () => {
    tip.hidden = true;
    chart.querySelector('.hover-line')?.setAttribute('visibility', 'hidden');
  });
  return el;
}

function updateCard(s: Sensor): void {
  const el = s.card;
  if (!el) return;
  const lv = level(s.latest);
  el.className = `card ${lv}`;
  const pill = el.querySelector<HTMLElement>('.pill')!;
  pill.className = `pill ${lv}`;
  pill.textContent = LEVEL_TEXT[lv];

  const fmt = formatter(s.info);
  const v = s.latest?.v ?? null;
  el.querySelector('.value')!.textContent = v === null ? '—' : fmt(v);
  el.querySelector('.unit')!.textContent = v === null ? (s.latest?.state ?? '') : unitText(s.info.units);

  const to = Date.now(), from = to - windowMs;
  s.geometry = drawChart(el.querySelector<HTMLElement>('.chart')!, s.history, {
    from, to, thresholds: s.info.thresholds, format: fmt,
  });

  const vals = s.history.filter(([t, x]) => t >= from && x !== null).map(([, x]) => x as number);
  const stats = el.querySelector<HTMLElement>('.stats')!;
  if (vals.length) {
    const min = Math.min(...vals), max = Math.max(...vals);
    const avg = vals.reduce((a, b) => a + b, 0) / vals.length;
    const u = unitText(s.info.units);
    stats.innerHTML = [['Min', min], ['Avg', avg], ['Max', max]]
      .map(([k, x]) => `<div><span class="muted small">${k}</span><b>${fmt(x as number)}</b> <span class="muted small">${u}</span></div>`)
      .join('');
  } else {
    stats.innerHTML = '<div class="muted small">No readings in this window</div>';
  }

  const th = s.info.thresholds;
  const parts: string[] = [];
  if (th.lowerCritical !== null) parts.push(`LC ${fmt(th.lowerCritical)}`);
  if (th.lowerCaution !== null) parts.push(`LW ${fmt(th.lowerCaution)}`);
  if (th.upperCaution !== null) parts.push(`UW ${fmt(th.upperCaution)}`);
  if (th.upperCritical !== null) parts.push(`UC ${fmt(th.upperCritical)}`);
  const t = el.querySelector<HTMLElement>('.thresholds')!;
  t.textContent = parts.length ? `Thresholds ${parts.join(' · ')}` : 'No thresholds';
  t.title = 'LC lower critical, LW lower warning, UW upper warning, UC upper critical';
}

function renderEvents(): void {
  const body = $('events');
  if (!events.length) {
    body.innerHTML = '<tr><td colspan="3" class="muted">No events yet</td></tr>';
    return;
  }
  body.innerHTML = events
    .slice(-100)
    .reverse()
    .map((e) => `<tr class="${e.severity}"><td class="nowrap">${clock(e.t)}</td><td>${esc(e.sensorName)}</td><td><span class="mark"></span>${esc(e.text)}</td></tr>`)
    .join('');
}

// ---------------------------------------------------------------- settings

function load<T>(key: string, fallback: T): T {
  try {
    const raw = localStorage.getItem(`redfish-dashboard.${key}`);
    return raw === null ? fallback : (JSON.parse(raw) as T);
  } catch {
    return fallback;
  }
}

function save(key: string, value: unknown): void {
  try {
    localStorage.setItem(`redfish-dashboard.${key}`, JSON.stringify(value));
  } catch {
    // private mode etc.: the setting just isn't remembered
  }
}

for (const b of document.querySelectorAll<HTMLButtonElement>('#window button')) {
  b.addEventListener('click', () => {
    windowMs = Number(b.dataset['ms']);
    save('windowMs', windowMs);
    renderSummary();
    for (const s of sensors.values()) updateCard(s);
  });
}

let resizeTimer = 0;
window.addEventListener('resize', () => {
  clearTimeout(resizeTimer);
  resizeTimer = window.setTimeout(() => { for (const s of sensors.values()) updateCard(s); }, 150);
});

void loadState().catch(() => renderAll());
follow();
