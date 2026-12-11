// Types shared by the server (src/server) and the browser code (src/web).
// They describe the dashboard's own small JSON API, not Redfish itself.

/** Redfish Status.Health, or null when the BMC doesn't say. */
export type Health = 'OK' | 'Warning' | 'Critical' | null;

/** The Redfish Sensor thresholds we show. null = the BMC reports none. */
export interface Thresholds {
  lowerCritical: number | null;
  lowerCaution: number | null;
  upperCaution: number | null;
  upperCritical: number | null;
}

/** What changes rarely about a sensor. */
export interface SensorInfo {
  id: string;            // Redfish Id, e.g. "voltage_AM13E230_VOUT"
  uri: string;           // its Redfish URI
  chassisId: string;
  chassisName: string;
  name: string;          // Redfish Name, e.g. "AM13E230 VOUT"
  readingType: string | null;  // Temperature, Voltage, Current, Power, ...
  units: string | null;        // Cel, V, A, W, RPM, % ...
  rangeMin: number | null;
  rangeMax: number | null;
  thresholds: Thresholds;
}

/** One reading. v is null when the sensor has no valid reading. */
export interface Sample {
  t: number;             // milliseconds since 1970 (when the dashboard read it)
  v: number | null;
  health: Health;
  state: string | null;  // Redfish Status.State: Enabled, UnavailableOffline, ...
}

export interface SensorState {
  info: SensorInfo;
  latest: Sample | null;
  history: Array<[number, number | null]>;  // [t, v] pairs, oldest first
}

export interface BmcInfo {
  url: string;
  redfishVersion: string | null;
  managerModel: string | null;
  firmwareVersion: string | null;
}

export interface ConnectionStatus {
  connected: boolean;
  lastPoll: number | null;       // time of the last successful poll
  lastError: string | null;
  pollMs: number | null;         // how long the last poll took
}

export type EventSeverity = 'ok' | 'warning' | 'critical' | 'info';

/** A change the dashboard noticed: a health or state change, a sensor
 *  appearing or disappearing, the BMC connection dropping or coming back. */
export interface DashboardEvent {
  t: number;
  sensorId: string | null;
  sensorName: string;
  text: string;
  severity: EventSeverity;
}

/** GET /api/state */
export interface StateResponse {
  bmc: BmcInfo | null;
  status: ConnectionStatus;
  intervalMs: number;
  historyMs: number;
  sensors: SensorState[];
  events: DashboardEvent[];
}

/** One message on GET /api/stream (server-sent events), after every poll. */
export interface UpdateMessage {
  status: ConnectionStatus;
  infos: SensorInfo[];              // current info for every sensor (thresholds can move)
  samples: Record<string, Sample>;  // the new reading of each sensor, by id
  events: DashboardEvent[];         // only the events new since the last message
}
