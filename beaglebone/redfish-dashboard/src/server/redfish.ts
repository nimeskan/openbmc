// A small Redfish client: session login, GET with automatic re-login, logout.
//
// It uses Node's own http/https modules, so it needs no packages and works
// the same on Windows and Linux. OpenBMC serves HTTPS with a self-signed
// certificate, so by default the certificate isn't checked; pass a CA file
// (--ca) to check it.

import http from 'node:http';
import https from 'node:https';
import fs from 'node:fs';
import tls from 'node:tls';

export interface RedfishOptions {
  baseUrl: string;          // e.g. https://192.168.7.2
  username: string;
  password: string;
  caFile?: string;          // check the BMC's certificate against this CA
  certName?: string;        // with caFile: the name the certificate must carry, if not the address
  timeoutMs: number;
}

export class RedfishError extends Error {
  constructor(message: string, readonly status?: number, readonly loginRefused = false) {
    super(message);
  }
}

interface RawResponse {
  status: number;
  headers: http.IncomingHttpHeaders;
  body: string;
}

export class RedfishClient {
  private readonly base: URL;
  private readonly agent: http.Agent;
  private token: string | null = null;
  private sessionUri: string | null = null;
  private loggingIn: Promise<void> | null = null;

  constructor(private readonly opts: RedfishOptions) {
    this.base = new URL(opts.baseUrl);
    if (this.base.protocol === 'https:') {
      this.agent = new https.Agent({
        keepAlive: true,
        maxSockets: 4,
        rejectUnauthorized: Boolean(opts.caFile),
        ca: opts.caFile ? fs.readFileSync(opts.caFile) : undefined,
        // OpenBMC's own certificate is issued to "testhost", not to the
        // board's address: --cert-name lets the check use that name.
        checkServerIdentity: opts.certName
          ? (_host: string, cert: tls.PeerCertificate) => tls.checkServerIdentity(opts.certName!, cert)
          : tls.checkServerIdentity,
      });
    } else {
      this.agent = new http.Agent({ keepAlive: true, maxSockets: 4 });
    }
  }

  /** The BMC's address, e.g. https://192.168.7.2 */
  get origin(): string {
    return this.base.origin;
  }

  /** How the connection is protected, for messages. */
  get security(): string {
    if (this.base.protocol !== 'https:') return 'plain HTTP, not encrypted';
    return this.opts.caFile ? 'HTTPS, certificate checked' : 'HTTPS, certificate not checked';
  }

  get verifiesCertificate(): boolean {
    return this.base.protocol === 'https:' && Boolean(this.opts.caFile);
  }

  /** GET a Redfish resource as JSON. Logs in first if needed, and once more
   *  if the session has expired (401). */
  async get<T = Record<string, unknown>>(path: string): Promise<T> {
    if (!this.token) await this.login();
    let res = await this.request('GET', path);
    if (res.status === 401) {
      this.token = null;
      await this.login();
      res = await this.request('GET', path);
    }
    if (res.status !== 200) throw new RedfishError(`GET ${path}: HTTP ${res.status}`, res.status);
    try {
      return JSON.parse(res.body) as T;
    } catch {
      throw new RedfishError(`GET ${path}: the reply is not JSON`);
    }
  }

  /** POST /redfish/v1/SessionService/Sessions; keep the X-Auth-Token. */
  async login(): Promise<void> {
    // Several requests may notice a missing token at once: log in only once.
    if (!this.loggingIn) {
      this.loggingIn = (async () => {
        const res = await this.request('POST', '/redfish/v1/SessionService/Sessions', {
          UserName: this.opts.username,
          Password: this.opts.password,
        });
        if (res.status !== 200 && res.status !== 201) {
          throw new RedfishError(
            res.status === 401 ? 'login refused: wrong user name or password' : `login: HTTP ${res.status}`,
            res.status,
            res.status === 401,
          );
        }
        const token = res.headers['x-auth-token'];
        if (typeof token !== 'string') throw new RedfishError('login: no X-Auth-Token in the reply');
        this.token = token;
        const location = res.headers['location'];
        this.sessionUri = typeof location === 'string' ? new URL(location, this.base).pathname : null;
      })().finally(() => {
        this.loggingIn = null;
      });
    }
    return this.loggingIn;
  }

  /** DELETE our session, so it doesn't count against the BMC's session limit. */
  async logout(): Promise<void> {
    if (this.token && this.sessionUri) {
      try {
        await this.request('DELETE', this.sessionUri);
      } catch {
        // the BMC may be gone; nothing to do
      }
    }
    this.token = null;
    this.sessionUri = null;
    this.agent.destroy();
  }

  private request(method: string, path: string, body?: unknown): Promise<RawResponse> {
    const url = new URL(path, this.base);
    const payload = body === undefined ? undefined : JSON.stringify(body);
    const headers: Record<string, string> = { Accept: 'application/json' };
    if (this.token) headers['X-Auth-Token'] = this.token;
    if (payload !== undefined) {
      headers['Content-Type'] = 'application/json';
      headers['Content-Length'] = String(Buffer.byteLength(payload));
    }
    const lib = url.protocol === 'https:' ? https : http;
    return new Promise<RawResponse>((resolve, reject) => {
      const req = lib.request(url, { method, headers, agent: this.agent, timeout: this.opts.timeoutMs }, (res) => {
        const chunks: Buffer[] = [];
        res.on('data', (c: Buffer) => chunks.push(c));
        res.on('end', () =>
          resolve({ status: res.statusCode ?? 0, headers: res.headers, body: Buffer.concat(chunks).toString('utf8') }),
        );
        res.on('error', reject);
      });
      req.on('timeout', () => req.destroy(new RedfishError(`${method} ${path}: no reply within ${this.opts.timeoutMs} ms`)));
      req.on('error', (e: NodeJS.ErrnoException) => reject(new RedfishError(describeNetError(e, url))));
      if (payload !== undefined) req.write(payload);
      req.end();
    });
  }
}

function describeNetError(e: NodeJS.ErrnoException, url: URL): string {
  switch (e.code) {
    case 'ECONNREFUSED': return `${url.host}: connection refused (is bmcweb running?)`;
    case 'EHOSTUNREACH': case 'ENETUNREACH': return `${url.host}: not reachable`;
    case 'ENOTFOUND': return `${url.hostname}: unknown host name`;
    case 'ETIMEDOUT': return `${url.host}: connection timed out`;
    case 'ECONNRESET': return `${url.host}: the BMC closed the connection (restarting?)`;
    case 'ERR_TLS_CERT_ALTNAME_INVALID': {
      const cert = (e as { cert?: tls.PeerCertificate }).cert;
      const names = cert?.subjectaltname || cert?.subject?.CN || 'another name';
      return `${url.host}: the certificate is issued to ${names}, not to this address; use --cert-name`;
    }
    case 'DEPTH_ZERO_SELF_SIGNED_CERT': case 'SELF_SIGNED_CERT_IN_CHAIN': case 'UNABLE_TO_VERIFY_LEAF_SIGNATURE':
      return `${url.host}: the certificate doesn't match the --ca file (${e.code})`;
    default: return e.message || String(e);
  }
}
