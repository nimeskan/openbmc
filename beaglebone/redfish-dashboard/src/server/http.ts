// The dashboard's own web server: the page, its files, and a small JSON API.
//
//   GET /                       public/index.html
//   GET /css/…, /js/…           files under public/
//   GET /api/state              everything: BMC info, sensors with history, events
//   GET /api/stream             server-sent events: one "update" after every poll
//   GET /api/sensors/<id>.csv   one sensor's history as CSV

import http from 'node:http';
import fs from 'node:fs';
import path from 'node:path';
import type { Poller } from './poller.js';
import type { UpdateMessage } from '../shared/types.js';

const TYPES: Record<string, string> = {
  '.html': 'text/html; charset=utf-8',
  '.css': 'text/css; charset=utf-8',
  '.js': 'text/javascript; charset=utf-8',
  '.svg': 'image/svg+xml',
  '.png': 'image/png',
  '.ico': 'image/x-icon',
};

export function startHttpServer(poller: Poller, publicDir: string, host: string, port: number): Promise<http.Server> {
  const streams = new Set<http.ServerResponse>();

  poller.on('update', (u: UpdateMessage) => {
    const data = `event: update\ndata: ${JSON.stringify(u)}\n\n`;
    for (const res of streams) res.write(data);
  });

  // A comment line every 15 s keeps idle connections (and proxies) open.
  setInterval(() => {
    for (const res of streams) res.write(': keep-alive\n\n');
  }, 15000).unref();

  const server = http.createServer((req, res) => {
    const url = new URL(req.url ?? '/', 'http://localhost');
    if (req.method !== 'GET' && req.method !== 'HEAD') {
      return send(res, 405, 'text/plain; charset=utf-8', 'Method not allowed');
    }
    if (url.pathname === '/api/state') {
      return send(res, 200, 'application/json', JSON.stringify(poller.snapshot()));
    }
    if (url.pathname === '/api/stream') {
      res.writeHead(200, {
        'Content-Type': 'text/event-stream',
        'Cache-Control': 'no-cache',
        Connection: 'keep-alive',
      });
      res.write(': connected\n\n');
      streams.add(res);
      req.on('close', () => streams.delete(res));
      return;
    }
    const csv = /^\/api\/sensors\/([^/]+)\.csv$/.exec(url.pathname);
    if (csv) {
      const id = decodeURIComponent(csv[1]!);
      const body = poller.csv(id);
      if (body === null) return send(res, 404, 'text/plain; charset=utf-8', 'No such sensor');
      res.setHeader('Content-Disposition', `attachment; filename="${id.replace(/[^\w.-]/g, '_')}.csv"`);
      return send(res, 200, 'text/csv; charset=utf-8', body);
    }
    serveFile(res, publicDir, url.pathname === '/' ? '/index.html' : url.pathname);
  });

  return new Promise((resolve, reject) => {
    server.once('error', reject);
    server.listen(port, host, () => resolve(server));
  });
}

function send(res: http.ServerResponse, status: number, type: string, body: string): void {
  res.writeHead(status, { 'Content-Type': type, 'Cache-Control': 'no-store' });
  res.end(body);
}

function serveFile(res: http.ServerResponse, publicDir: string, urlPath: string): void {
  // Resolve inside public/ only: "/../secret" must not escape it.
  let file: string;
  try {
    file = path.resolve(publicDir, '.' + decodeURIComponent(urlPath));
  } catch {
    return send(res, 400, 'text/plain; charset=utf-8', 'Bad path');
  }
  if (file !== publicDir && !file.startsWith(publicDir + path.sep)) {
    return send(res, 403, 'text/plain; charset=utf-8', 'Forbidden');
  }
  fs.readFile(file, (err, data) => {
    if (err) return send(res, 404, 'text/plain; charset=utf-8', 'Not found');
    res.writeHead(200, { 'Content-Type': TYPES[path.extname(file)] ?? 'application/octet-stream', 'Cache-Control': 'no-cache' });
    res.end(data);
  });
}
