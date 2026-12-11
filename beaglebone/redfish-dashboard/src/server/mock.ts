// A pretend BMC for trying the dashboard without a board.
//
// It answers the Redfish requests the dashboard makes, in the same shape as
// bmcweb (OpenBMC's Redfish server), with the three sensors from the AM13E230
// guides. Every 2 minutes it runs through a few episodes, so the charts and
// the event list have something to show:
//   0:20-0:35  PMBus temperature at 112 C: Warning
//   0:45-0:52  PMBus temperature at 127 C: Critical
//   1:00-1:15  VOUT drops to 0.968 V: Warning
//   1:35-1:45  die temperature unavailable
//
// Plain HTTP, user root, password 0penBmc. Run it on its own with
//   node dist/server/mock.js [--port 9443]
// or let `--demo` start it inside the dashboard.

import http from 'node:http';
import crypto from 'node:crypto';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

type Json = Record<string, unknown>;

const USER = 'root';
const PASSWORD = '0penBmc';
const PERIOD_S = 120;

interface MockSensor {
  id: string;
  name: string;
  type: 'Temperature' | 'Voltage';
  units: string;
  min: number;
  max: number;
  thresholds: Record<string, number | null>;
  read(t: number, phase: number): { value: number | null; state: string };
}

function noise(scale: number): number {
  return (Math.random() - 0.5) * 2 * scale;
}

const SENSORS: MockSensor[] = [
  {
    id: 'temperature_AM13E230_Temp', name: 'AM13E230 Temp', type: 'Temperature', units: 'Cel', min: -256, max: 255.75,
    thresholds: { LowerCritical: -40, LowerCaution: -35, UpperCaution: 110, UpperCritical: 125 },
    read(t, phase) {
      if (phase >= 20 && phase < 35) return { value: 112.25, state: 'Enabled' };
      if (phase >= 45 && phase < 52) return { value: 127.5, state: 'Enabled' };
      // LINEAR11 with N = -2: steps of 0.25 C
      return { value: Math.round((30 + 2 * Math.sin(t / 40)) * 4) / 4, state: 'Enabled' };
    },
  },
  {
    id: 'voltage_AM13E230_VOUT', name: 'AM13E230 VOUT', type: 'Voltage', units: 'V', min: 0, max: 3.3,
    thresholds: { LowerCaution: 0.985, UpperCaution: 1.015 },
    read(_t, phase) {
      // whole millivolts, as the device reports them
      const mv = (phase >= 60 && phase < 75 ? 968 : 1002) + Math.round(noise(1));
      return { value: mv / 1000, state: 'Enabled' };
    },
  },
  {
    id: 'temperature_AM13E230_Die', name: 'AM13E230 Die', type: 'Temperature', units: 'Cel', min: -40, max: 150,
    thresholds: { LowerCaution: null, UpperCaution: 110 },
    read(t, phase) {
      if (phase >= 95 && phase < 105) return { value: null, state: 'UnavailableOffline' };
      return { value: Math.round((31.4 + 1.5 * Math.sin(t / 90)) * 10) / 10, state: 'Enabled' };
    },
  },
];

function sensorJson(s: MockSensor): Json {
  const t = Date.now() / 1000;
  const { value, state } = s.read(t, t % PERIOD_S);
  const th = s.thresholds;
  let health = 'OK';
  if (value !== null) {
    if ((th['UpperCritical'] != null && value >= th['UpperCritical']) ||
        (th['LowerCritical'] != null && value <= th['LowerCritical'])) health = 'Critical';
    else if ((th['UpperCaution'] != null && value >= th['UpperCaution']) ||
             (th['LowerCaution'] != null && value <= th['LowerCaution'])) health = 'Warning';
  }
  const thresholds: Json = {};
  for (const [k, v] of Object.entries(th)) thresholds[k] = { Reading: v };
  return {
    '@odata.id': `/redfish/v1/Chassis/chassis/Sensors/${s.id}`,
    '@odata.type': '#Sensor.v1_11_1.Sensor',
    Id: s.id,
    Name: s.name,
    Reading: value,
    ReadingRangeMax: s.max,
    ReadingRangeMin: s.min,
    ReadingType: s.type,
    ReadingUnits: s.units,
    Status: { Health: health, State: state },
    Thresholds: thresholds,
  };
}

function route(path: string): Json | null {
  switch (path) {
    case '/redfish/v1':
      return {
        '@odata.id': '/redfish/v1', '@odata.type': '#ServiceRoot.v1_15_0.ServiceRoot', Id: 'RootService',
        Name: 'Root Service (mock)', RedfishVersion: '1.17.0',
        Chassis: { '@odata.id': '/redfish/v1/Chassis' }, Managers: { '@odata.id': '/redfish/v1/Managers' },
        SessionService: { '@odata.id': '/redfish/v1/SessionService' },
      };
    case '/redfish/v1/Managers':
      return { '@odata.id': path, Members: [{ '@odata.id': '/redfish/v1/Managers/bmc' }], 'Members@odata.count': 1 };
    case '/redfish/v1/Managers/bmc':
      return { '@odata.id': path, Id: 'bmc', Name: 'OpenBMC Manager', Model: 'Mock BMC', FirmwareVersion: 'mock-1.0' };
    case '/redfish/v1/Chassis':
      return { '@odata.id': path, Members: [{ '@odata.id': '/redfish/v1/Chassis/chassis' }], 'Members@odata.count': 1 };
    case '/redfish/v1/Chassis/chassis':
      return {
        '@odata.id': path, Id: 'chassis', Name: 'BeagleBone Black', ChassisType: 'StandAlone',
        Manufacturer: 'BeagleBoard.org', Sensors: { '@odata.id': '/redfish/v1/Chassis/chassis/Sensors' },
      };
    case '/redfish/v1/Chassis/chassis/Sensors':
      return {
        '@odata.id': path,
        Members: SENSORS.map((s) => ({ '@odata.id': `${path}/${s.id}` })),
        'Members@odata.count': SENSORS.length,
      };
  }
  const s = SENSORS.find((x) => path === `/redfish/v1/Chassis/chassis/Sensors/${x.id}`);
  return s ? sensorJson(s) : null;
}

export function startMockBmc(host: string, port: number): Promise<http.Server> {
  const sessions = new Set<string>();
  const server = http.createServer((req, res) => {
    const url = new URL(req.url ?? '/', 'http://localhost');
    const reply = (status: number, body?: Json, headers: Record<string, string> = {}) => {
      res.writeHead(status, { 'Content-Type': 'application/json', ...headers });
      res.end(body ? JSON.stringify(body) : undefined);
    };
    if (req.method === 'POST' && url.pathname === '/redfish/v1/SessionService/Sessions') {
      let raw = '';
      req.on('data', (c: Buffer) => { raw += c.toString(); });
      req.on('end', () => {
        let body: Json = {};
        try { body = JSON.parse(raw) as Json; } catch { /* treated as wrong credentials */ }
        if (body['UserName'] !== USER || body['Password'] !== PASSWORD) return reply(401, { error: 'login refused' });
        const token = crypto.randomBytes(16).toString('hex');
        const id = crypto.randomBytes(5).toString('hex');
        sessions.add(token);
        reply(201, { '@odata.id': `/redfish/v1/SessionService/Sessions/${id}`, Id: id }, {
          'X-Auth-Token': token,
          Location: `/redfish/v1/SessionService/Sessions/${id}`,
        });
      });
      return;
    }
    const token = req.headers['x-auth-token'];
    if (typeof token !== 'string' || !sessions.has(token)) return reply(401, { error: 'no valid session' });
    if (req.method === 'DELETE' && url.pathname.startsWith('/redfish/v1/SessionService/Sessions/')) {
      sessions.delete(token);
      return reply(204);
    }
    if (req.method !== 'GET') return reply(405);
    const body = route(url.pathname.replace(/\/$/, ''));
    return body ? reply(200, body) : reply(404, { error: 'not found' });
  });
  return new Promise((resolve, reject) => {
    server.once('error', reject);
    server.listen(port, host, () => resolve(server));
  });
}

// Run on its own: node dist/server/mock.js [--port N]
// (Compared as resolved paths, ignoring case on Windows, where "c:" and "C:" are the same.)
function isMain(): boolean {
  if (!process.argv[1]) return false;
  const norm = (p: string) => (process.platform === 'win32' ? path.resolve(p).toLowerCase() : path.resolve(p));
  return norm(fileURLToPath(import.meta.url)) === norm(process.argv[1]);
}
if (isMain()) {
  const i = process.argv.indexOf('--port');
  const port = i > 0 ? Number(process.argv[i + 1]) : 9443;
  startMockBmc('127.0.0.1', port).then(() => {
    console.log(`mock BMC: http://127.0.0.1:${port}  (user ${USER}, password ${PASSWORD})`);
  });
}
