// Polls the BMC's Redfish sensors and keeps their recent history.
//
//   discover():  /redfish/v1 → /Managers/<first> → /Chassis → each chassis's
//                Sensors collection → the list of sensor URIs.
//   poll():      GET every sensor URI, record a sample, notice changes.
//
// bmcweb (at the version in our image) doesn't offer $expand unless built
// with an extra option, so each sensor is one GET. That's fine for tens of
// sensors at a 2 s interval.

import { EventEmitter } from 'node:events';
import { RedfishClient, RedfishError } from './redfish.js';
import type {
  BmcInfo, ConnectionStatus, DashboardEvent, EventSeverity, Health, Sample, SensorInfo, SensorState,
  StateResponse, UpdateMessage,
} from '../shared/types.js';

type Json = Record<string, unknown>;

export interface PollerOptions {
  intervalMs: number;
  historyMs: number;
  rediscoverMs: number;
}

interface Tracked {
  info: SensorInfo;
  latest: Sample | null;
  history: Array<[number, number | null]>;
}

const MAX_EVENTS = 300;
const PARALLEL = 6;

export class Poller extends EventEmitter {
  private bmc: BmcInfo | null = null;
  private sensors = new Map<string, Tracked>();  // by URI
  private events: DashboardEvent[] = [];
  private status: ConnectionStatus = { connected: false, lastPoll: null, lastError: null, pollMs: null };
  private lastDiscovery = 0;
  private timer: NodeJS.Timeout | null = null;
  private stopped = false;
  private loginRefused = false;

  constructor(private readonly client: RedfishClient, private readonly opts: PollerOptions) {
    super();
  }

  start(): void {
    void this.loop();
  }

  async stop(): Promise<void> {
    this.stopped = true;
    if (this.timer) clearTimeout(this.timer);
    await this.client.logout();
  }

  /** Everything the browser needs on page load. */
  snapshot(): StateResponse {
    return {
      bmc: this.bmc,
      status: this.status,
      intervalMs: this.opts.intervalMs,
      historyMs: this.opts.historyMs,
      sensors: [...this.sensors.values()].map(
        (s): SensorState => ({ info: s.info, latest: s.latest, history: s.history }),
      ),
      events: this.events,
    };
  }

  /** One sensor's history as CSV, or null if there's no such sensor. */
  csv(id: string): string | null {
    const s = [...this.sensors.values()].find((x) => x.info.id === id);
    if (!s) return null;
    const lines = ['time_iso,time_ms,value'];
    for (const [t, v] of s.history) lines.push(`${new Date(t).toISOString()},${t},${v ?? ''}`);
    return lines.join('\r\n') + '\r\n';
  }

  // ---------------------------------------------------------------------

  private async loop(): Promise<void> {
    while (!this.stopped) {
      const started = Date.now();
      const newEvents: DashboardEvent[] = [];
      const samples: Record<string, Sample> = {};
      try {
        if (!this.status.connected || started - this.lastDiscovery > this.opts.rediscoverMs) {
          await this.discover(newEvents);
        }
        await this.pollAll(samples, newEvents);
        if (!this.status.connected) {
          newEvents.unshift(this.event(null, 'BMC', `Connected to ${this.client.origin} (${this.client.security})`, 'info'));
        }
        this.status = { connected: true, lastPoll: Date.now(), lastError: null, pollMs: Date.now() - started };
        this.loginRefused = false;
      } catch (e) {
        const msg = e instanceof Error ? e.message : String(e);
        this.loginRefused = e instanceof RedfishError && e.loginRefused;
        if (this.status.connected || this.status.lastError !== msg) {
          newEvents.push(this.event(null, 'BMC', `Connection problem: ${msg}`, 'warning'));
          console.log(`redfish-dashboard: ${msg}`);
        }
        this.status = { ...this.status, connected: false, lastError: msg };
      }
      this.pushEvents(newEvents);
      const update: UpdateMessage = {
        status: this.status,
        infos: [...this.sensors.values()].map((s) => s.info),
        samples,
        events: newEvents,
      };
      this.emit('update', update);
      // After a refused login, wait longer: many BMCs lock an account after
      // repeated failed logins.
      const pause = this.loginRefused ? Math.max(30_000, this.opts.intervalMs) : this.opts.intervalMs;
      const wait = Math.max(200, pause - (Date.now() - started));
      await new Promise<void>((resolve) => { this.timer = setTimeout(resolve, wait); });
    }
  }

  private async discover(newEvents: DashboardEvent[]): Promise<void> {
    const root = await this.client.get<Json>('/redfish/v1');
    let managerModel: string | null = null;
    let firmwareVersion: string | null = null;
    try {
      const managers = await this.client.get<Json>(odataId(root['Managers']) ?? '/redfish/v1/Managers');
      const first = members(managers)[0];
      if (first) {
        const m = await this.client.get<Json>(first);
        managerModel = str(m['Model']);
        firmwareVersion = str(m['FirmwareVersion']);
      }
    } catch {
      // optional information
    }
    this.bmc = {
      url: this.client.origin,
      redfishVersion: str(root['RedfishVersion']),
      managerModel,
      firmwareVersion,
    };

    const found = new Map<string, { chassisId: string; chassisName: string }>();
    const chassisCollection = await this.client.get<Json>(odataId(root['Chassis']) ?? '/redfish/v1/Chassis');
    for (const chassisUri of members(chassisCollection)) {
      const chassis = await this.client.get<Json>(chassisUri);
      const sensorsUri = odataId(chassis['Sensors']);
      if (!sensorsUri) continue;
      const collection = await this.client.get<Json>(sensorsUri);
      for (const uri of members(collection)) {
        found.set(uri, { chassisId: str(chassis['Id']) ?? chassisUri, chassisName: str(chassis['Name']) ?? chassisUri });
      }
    }
    for (const [uri, t] of this.sensors) {
      if (!found.has(uri)) {
        newEvents.push(this.event(t.info.id, t.info.name, 'Sensor disappeared from Redfish', 'warning'));
        this.sensors.delete(uri);
      }
    }
    for (const [uri, c] of found) {
      if (!this.sensors.has(uri)) {
        const id = uri.split('/').pop() ?? uri;
        this.sensors.set(uri, {
          info: {
            id, uri, chassisId: c.chassisId, chassisName: c.chassisName, name: id, readingType: null, units: null,
            rangeMin: null, rangeMax: null,
            thresholds: { lowerCritical: null, lowerCaution: null, upperCaution: null, upperCritical: null },
          },
          latest: null,
          history: [],
        });
        if (this.lastDiscovery !== 0) newEvents.push(this.event(id, id, 'New sensor found', 'info'));
      }
    }
    this.lastDiscovery = Date.now();
  }

  private async pollAll(samples: Record<string, Sample>, newEvents: DashboardEvent[]): Promise<void> {
    const list = [...this.sensors.values()];
    let failures = 0;
    let lastFailure: unknown = null;
    for (let i = 0; i < list.length; i += PARALLEL) {
      await Promise.all(
        list.slice(i, i + PARALLEL).map(async (s) => {
          try {
            const json = await this.client.get<Json>(s.info.uri);
            this.record(s, json, samples, newEvents);
          } catch (e) {
            failures++;
            lastFailure = e;
            if (e instanceof RedfishError && e.status === 404) this.lastDiscovery = 0;  // look again next time
          }
        }),
      );
    }
    // If every sensor failed, the BMC itself is the problem.
    if (list.length > 0 && failures === list.length) throw lastFailure;
    this.trim();
  }

  private record(s: Tracked, j: Json, samples: Record<string, Sample>, newEvents: DashboardEvent[]): void {
    const status = (j['Status'] ?? {}) as Json;
    const th = (j['Thresholds'] ?? {}) as Json;
    s.info = {
      ...s.info,
      id: str(j['Id']) ?? s.info.id,
      name: str(j['Name']) ?? s.info.name,
      readingType: str(j['ReadingType']),
      units: str(j['ReadingUnits']),
      rangeMin: num(j['ReadingRangeMin']),
      rangeMax: num(j['ReadingRangeMax']),
      thresholds: {
        lowerCritical: thresholdReading(th['LowerCritical']),
        lowerCaution: thresholdReading(th['LowerCaution']),
        upperCaution: thresholdReading(th['UpperCaution']),
        upperCritical: thresholdReading(th['UpperCritical']),
      },
    };
    const sample: Sample = {
      t: Date.now(),
      v: num(j['Reading']),
      health: health(status['Health']),
      state: str(status['State']),
    };
    const prev = s.latest;
    if (prev) {
      const before = describe(prev), after = describe(sample);
      if (before !== after) {
        newEvents.push(this.event(s.info.id, s.info.name, `${before} → ${after}`, severityOf(sample)));
      }
    } else if (severityOf(sample) !== 'ok') {
      newEvents.push(this.event(s.info.id, s.info.name, `First reading: ${describe(sample)}`, severityOf(sample)));
    }
    s.latest = sample;
    s.history.push([sample.t, sample.v]);
    samples[s.info.id] = sample;
  }

  private trim(): void {
    const oldest = Date.now() - this.opts.historyMs;
    for (const s of this.sensors.values()) {
      let drop = 0;
      while (drop < s.history.length && s.history[drop]![0] < oldest) drop++;
      if (drop) s.history.splice(0, drop);
    }
  }

  private event(sensorId: string | null, sensorName: string, text: string, severity: EventSeverity): DashboardEvent {
    return { t: Date.now(), sensorId, sensorName, text, severity };
  }

  private pushEvents(list: DashboardEvent[]): void {
    if (!list.length) return;
    this.events.push(...list);
    if (this.events.length > MAX_EVENTS) this.events.splice(0, this.events.length - MAX_EVENTS);
  }
}

// ---- small helpers for loosely typed Redfish JSON ----

function str(v: unknown): string | null {
  return typeof v === 'string' ? v : null;
}
function num(v: unknown): number | null {
  return typeof v === 'number' && Number.isFinite(v) ? v : null;
}
function odataId(v: unknown): string | null {
  return v && typeof v === 'object' ? str((v as Json)['@odata.id']) : null;
}
function members(collection: Json): string[] {
  const m = collection['Members'];
  return Array.isArray(m) ? m.map(odataId).filter((x): x is string => x !== null) : [];
}
function thresholdReading(v: unknown): number | null {
  return v && typeof v === 'object' ? num((v as Json)['Reading']) : null;
}
function health(v: unknown): Health {
  return v === 'OK' || v === 'Warning' || v === 'Critical' ? v : null;
}
/** "OK", "Warning", "Critical", or the state when it isn't Enabled. */
function describe(s: Sample): string {
  if (s.state && s.state !== 'Enabled') return s.state;
  return s.health ?? 'Unknown';
}
function severityOf(s: Sample): EventSeverity {
  if (s.state && s.state !== 'Enabled') return 'warning';
  if (s.health === 'Critical') return 'critical';
  if (s.health === 'Warning') return 'warning';
  return 'ok';
}
