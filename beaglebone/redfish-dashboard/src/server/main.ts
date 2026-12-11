// redfish-dashboard: watch a BMC's Redfish sensors in the browser.
//
//   node dist/server/main.js --bmc https://192.168.7.2
//   node dist/server/main.js --demo          (a built-in pretend BMC)
//
// Then open http://127.0.0.1:8080

import path from 'node:path';
import { fileURLToPath } from 'node:url';
import { parseArgs } from 'node:util';
import { RedfishClient } from './redfish.js';
import { Poller } from './poller.js';
import { startHttpServer } from './http.js';
import { startMockBmc } from './mock.js';

const HELP = `Usage: node dist/server/main.js --bmc <address> [options]
       npm run demo           (or: node dist/server/main.js --demo)

  --bmc <address>     the BMC, e.g. https://192.168.7.2 or evb-beaglebone.local
                      (https:// is added when missing; env BMC_URL)
  --user <name>       Redfish user; default root (env BMC_USER)
  --password <pw>     Redfish password; default 0penBmc (env BMC_PASSWORD)
  --ca <file>         check the BMC's HTTPS certificate against this CA file.
                      Without it the certificate is not checked (OpenBMC's is self-signed).
  --cert-name <name>  with --ca: the name the certificate must be issued to, when that
                      isn't the address in --bmc (OpenBMC's own certificate says testhost)
  --interval <s>      seconds between polls; default 2
  --history <min>     minutes of history to keep; default 60
  --port <n>          port for the dashboard; default 8080
  --host <addr>       address to listen on; default 127.0.0.1 (this computer only)
  --demo              use a built-in pretend BMC instead of --bmc
  --help              this text
`;

function fail(msg: string): never {
  console.error(`redfish-dashboard: ${msg}\n\n${HELP}`);
  process.exit(2);
}

function positive(name: string, raw: string | undefined, fallback: number): number {
  if (raw === undefined) return fallback;
  const n = Number(raw);
  if (!Number.isFinite(n) || n <= 0) fail(`--${name} must be a positive number, not "${raw}"`);
  return n;
}

async function main(): Promise<void> {
  let args;
  try {
    args = parseArgs({
      options: {
        bmc: { type: 'string' },
        user: { type: 'string' },
        password: { type: 'string' },
        ca: { type: 'string' },
        'cert-name': { type: 'string' },
        interval: { type: 'string' },
        history: { type: 'string' },
        port: { type: 'string' },
        host: { type: 'string' },
        demo: { type: 'boolean' },
        help: { type: 'boolean' },
      },
      strict: true,
    }).values;
  } catch (e) {
    fail(e instanceof Error ? e.message : String(e));
  }
  if (args.help) {
    console.log(HELP);
    return;
  }

  const intervalMs = positive('interval', args.interval, 2) * 1000;
  const historyMs = positive('history', args.history, 60) * 60_000;
  const port = positive('port', args.port, 8080);
  const host = args.host ?? '127.0.0.1';

  let bmcUrl = args.bmc ?? process.env['BMC_URL'];
  let user = args.user ?? process.env['BMC_USER'] ?? 'root';
  let password = args.password ?? process.env['BMC_PASSWORD'] ?? '0penBmc';
  if (args.demo) {
    const mockPort = 9443;
    await startMockBmc('127.0.0.1', mockPort);
    bmcUrl = `http://127.0.0.1:${mockPort}`;
    user = 'root';
    password = '0penBmc';
    console.log(`redfish-dashboard: demo mode, pretend BMC at ${bmcUrl}`);
  }
  if (!bmcUrl) fail('say which BMC to watch with --bmc (or try --demo)');
  if (!/^https?:\/\//i.test(bmcUrl)) bmcUrl = `https://${bmcUrl}`;
  try {
    new URL(bmcUrl);
  } catch {
    fail(`not a valid address: ${bmcUrl}`);
  }

  const client = new RedfishClient({ baseUrl: bmcUrl, username: user, password, caFile: args.ca, certName: args['cert-name'], timeoutMs: 8000 });
  if (args['cert-name'] && !args.ca) fail('--cert-name only makes sense with --ca');
  if (bmcUrl.startsWith('https') && !client.verifiesCertificate) {
    console.log('redfish-dashboard: not checking the BMC\'s HTTPS certificate (use --ca <file> to check it)');
  }
  const poller = new Poller(client, { intervalMs, historyMs, rediscoverMs: 30_000 });

  const publicDir = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..', '..', 'public');
  let server;
  try {
    server = await startHttpServer(poller, publicDir, host, port);
  } catch (e) {
    const code = (e as NodeJS.ErrnoException).code;
    fail(code === 'EADDRINUSE' ? `port ${port} is in use; pick another with --port` : String(e));
  }
  poller.start();
  const shown = host === '0.0.0.0' || host === '::' ? 'localhost' : host;
  console.log(`redfish-dashboard: watching ${bmcUrl} every ${intervalMs / 1000} s`);
  console.log(`redfish-dashboard: open http://${shown.includes(':') ? `[${shown}]` : shown}:${port}`);

  let stopping = false;
  const stop = async () => {
    if (stopping) return;
    stopping = true;
    console.log('redfish-dashboard: stopping (closing the Redfish session)');
    server.closeAllConnections();
    server.close();
    await poller.stop();
    process.exit(0);
  };
  process.on('SIGINT', () => void stop());
  process.on('SIGTERM', () => void stop());
}

void main();
