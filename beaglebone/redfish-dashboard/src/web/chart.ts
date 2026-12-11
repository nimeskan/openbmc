// A small line chart drawn as SVG: one sensor's readings over the chosen
// time window, its thresholds as dashed lines, and shaded gaps where the
// sensor had no reading.

import type { Thresholds } from '../shared/types.js';

export interface ChartOptions {
  from: number;               // window start, ms
  to: number;                 // window end, ms
  thresholds: Thresholds;
  format: (v: number) => string;
}

export interface ChartGeometry {
  // For hover: turn a mouse x into the nearest point.
  x0: number;
  x1: number;
  points: Array<[number, number | null]>;
  from: number;
  to: number;
}

const HEIGHT = 160;
const PAD = { left: 52, right: 12, top: 10, bottom: 22 };

const THRESHOLD_STYLE: Array<[keyof Thresholds, string, string]> = [
  ['upperCritical', 'critical', 'Upper critical'],
  ['upperCaution', 'caution', 'Upper warning'],
  ['lowerCaution', 'caution', 'Lower warning'],
  ['lowerCritical', 'critical', 'Lower critical'],
];

/** Draw into `host` (replacing its content). Returns what hover needs. */
export function drawChart(host: HTMLElement, all: Array<[number, number | null]>, o: ChartOptions): ChartGeometry {
  const width = Math.max(240, Math.floor(host.clientWidth));
  const x0 = PAD.left, x1 = width - PAD.right, y0 = PAD.top, y1 = HEIGHT - PAD.bottom;
  const points = all.filter(([t]) => t >= o.from && t <= o.to);
  const values = points.map(([, v]) => v).filter((v): v is number => v !== null);

  // Vertical range: the data, padded. Thresholds close to the data are
  // included so their lines show; far-away ones would flatten the line, so
  // they're left out (the card lists them in text).
  let lo = values.length ? Math.min(...values) : 0;
  let hi = values.length ? Math.max(...values) : 1;
  const minSpan = Math.max(Math.abs((lo + hi) / 2) * 0.02, 0.01);
  if (hi - lo < minSpan) {
    const mid = (lo + hi) / 2;
    lo = mid - minSpan / 2;
    hi = mid + minSpan / 2;
  }
  const span = hi - lo;
  for (const [key] of THRESHOLD_STYLE) {
    const th = o.thresholds[key];
    if (th !== null && th >= lo - span / 2 && th <= hi + span / 2) {
      lo = Math.min(lo, th);
      hi = Math.max(hi, th);
    }
  }
  // Round the range out to whole steps of 1, 2 or 5 × 10^n, so the axis
  // labels are round numbers.
  const pad = (hi - lo) * 0.08;
  const step = niceStep((hi - lo + 2 * pad) / 3);
  lo = Math.floor((lo - pad) / step) * step;
  hi = Math.ceil((hi + pad) / step) * step;

  const X = (t: number) => x0 + ((t - o.from) / (o.to - o.from)) * (x1 - x0);
  const Y = (v: number) => y1 - ((v - lo) / (hi - lo)) * (y1 - y0);

  const parts: string[] = [];
  parts.push(`<svg class="chart-svg" width="${width}" height="${HEIGHT}" viewBox="0 0 ${width} ${HEIGHT}" role="img">`);

  // grid and value labels
  for (let v = lo; v <= hi + step / 2; v += step) {
    const y = Y(v);
    parts.push(`<line class="grid" x1="${x0}" x2="${x1}" y1="${y}" y2="${y}"/>`);
    parts.push(`<text class="axis" x="${x0 - 6}" y="${y + 4}" text-anchor="end">${esc(o.format(v))}</text>`);
  }
  // time labels: start, middle, end
  for (const f of [0, 0.5, 1]) {
    const t = o.from + (o.to - o.from) * f;
    const anchor = f === 0 ? 'start' : f === 1 ? 'end' : 'middle';
    parts.push(`<text class="axis" x="${X(t)}" y="${HEIGHT - 6}" text-anchor="${anchor}">${clock(t)}</text>`);
  }

  // shaded gaps: runs of points with no reading
  let gapStart: number | null = null;
  for (const [t, v] of points) {
    if (v === null && gapStart === null) gapStart = t;
    if (v !== null && gapStart !== null) {
      parts.push(`<rect class="gap" x="${X(gapStart)}" y="${y0}" width="${Math.max(2, X(t) - X(gapStart))}" height="${y1 - y0}"/>`);
      gapStart = null;
    }
  }
  if (gapStart !== null) {
    const last = points[points.length - 1]![0];
    parts.push(`<rect class="gap" x="${X(gapStart)}" y="${y0}" width="${Math.max(2, X(last) - X(gapStart))}" height="${y1 - y0}"/>`);
  }

  // thresholds
  for (const [key, cls, label] of THRESHOLD_STYLE) {
    const th = o.thresholds[key];
    if (th === null || th < lo || th > hi) continue;
    const y = Y(th);
    parts.push(`<line class="th ${cls}" x1="${x0}" x2="${x1}" y1="${y}" y2="${y}"><title>${label}: ${esc(o.format(th))}</title></line>`);
  }

  // the line, broken where there's no reading, with a soft area under it
  let d = '', area = '', run: Array<[number, number]> = [];
  const flush = () => {
    if (!run.length) return;
    d += run.map(([x, y], i) => `${i ? 'L' : 'M'}${x.toFixed(1)},${y.toFixed(1)}`).join('');
    area += `M${run[0]![0].toFixed(1)},${y1}` + run.map(([x, y]) => `L${x.toFixed(1)},${y.toFixed(1)}`).join('') +
            `L${run[run.length - 1]![0].toFixed(1)},${y1}Z`;
    run = [];
  };
  for (const [t, v] of points) {
    if (v === null) flush();
    else run.push([X(t), Y(v)]);
  }
  flush();
  parts.push(`<path class="area" d="${area}"/>`);
  parts.push(`<path class="line" d="${d}"/>`);
  const lastValid = [...points].reverse().find(([, v]) => v !== null);
  if (lastValid) parts.push(`<circle class="dot" cx="${X(lastValid[0])}" cy="${Y(lastValid[1]!)}" r="3"/>`);

  parts.push(`<line class="hover-line" x1="0" x2="0" y1="${y0}" y2="${y1}" visibility="hidden"/>`);
  if (!points.length) {
    parts.push(`<text class="empty" x="${(x0 + x1) / 2}" y="${(y0 + y1) / 2}" text-anchor="middle">Waiting for readings…</text>`);
  }
  parts.push('</svg>');
  host.innerHTML = parts.join('');
  return { x0, x1, points, from: o.from, to: o.to };
}

function niceStep(raw: number): number {
  const p = Math.pow(10, Math.floor(Math.log10(raw)));
  const f = raw / p;
  return (f <= 1 ? 1 : f <= 2 ? 2 : f <= 5 ? 5 : 10) * p;
}

/** The point nearest to mouse x, for the hover readout. */
export function nearest(g: ChartGeometry, mouseX: number): [number, number | null] | null {
  if (!g.points.length) return null;
  const t = g.from + ((mouseX - g.x0) / (g.x1 - g.x0)) * (g.to - g.from);
  let best = g.points[0]!;
  for (const p of g.points) if (Math.abs(p[0] - t) < Math.abs(best[0] - t)) best = p;
  return best;
}

export function clock(t: number): string {
  return new Date(t).toLocaleTimeString([], { hour: '2-digit', minute: '2-digit', second: '2-digit' });
}

export function esc(s: string): string {
  return s.replace(/[&<>"']/g, (c) => ({ '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39;' })[c]!);
}
