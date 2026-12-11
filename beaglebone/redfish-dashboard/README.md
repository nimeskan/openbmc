# Redfish dashboard: watch the BMC's sensors from your PC

A small TypeScript program for **Windows or Linux** that logs in to the
BeagleBone's Redfish service and shows **every sensor** in the browser. For
each sensor you get a card with:
* the live reading and its health;
* a chart of the last 5, 15 or 60 minutes, with the thresholds as dashed lines
  and gaps where the sensor was unavailable;
* minimum, average and maximum over that time;
* a CSV download of its history.

Below the cards, an event list records every health or availability change
it saw, plus connection problems.

It works with any OpenBMC (or other Redfish) BMC. With the
[PMBus](../hook-up-the-am13e230-pmbus-sensor.md) and
[AVSBus](../hook-up-the-am13e230-avsbus-rail.md) guides done, it shows their
three AM13E230 sensors.

![The dashboard watching the BMC in QEMU: one warning, an outage gap and the event list](images/dashboard-real-bmc.png)

> **Status: tested on Linux; not yet run on Windows.**
> * **Against real bmcweb:** our released BeagleBone image in QEMU, with the
>   PMBus and AVSBus drivers in simulate mode. Checked: login, every sensor
>   found, warnings, critical readings and outages, a bmcweb restart, a wrong
>   password, an unreachable address, certificate checking, the session
>   closed on Ctrl-C. The screenshot above comes from that run.
> * **Demo mode, and the browser side:** Chromium in light and dark mode and
>   at phone size, with no errors in the browser console.
> * **Windows:** not tried, as there's no Windows machine here. The code only
>   uses Node.js's built-in modules and builds paths with Node's path
>   functions. No step depends on a Linux shell. The TypeScript compiler
>   ships Windows binaries. If something fails on Windows, tell me what it
>   prints.

## Contents

1. [Install Node.js](#1-install-nodejs)
2. [Get the code and build it](#2-get-the-code-and-build-it)
3. [Try it without a board](#3-try-it-without-a-board)
4. [Watch your BeagleBone](#4-watch-your-beaglebone)
5. [What the page shows](#5-what-the-page-shows)
6. [How it works](#6-how-it-works)
7. [Security notes](#7-security-notes)
8. [Troubleshooting](#8-troubleshooting)
9. [Ideas for later](#9-ideas-for-later)

---

## 1. Install Node.js

It needs **Node.js 20 or newer**. Node.js 22 LTS was used for testing.

**Windows:** install the LTS version from <https://nodejs.org>, or in a
terminal:

```powershell
winget install OpenJS.NodeJS.LTS
```

Then open a **new** terminal (PowerShell or Command Prompt) so it finds
`node`.

**Ubuntu:** the `nodejs` package in Ubuntu's own archive is too old (12 on
22.04, 18 on 24.04). Use NodeSource's package instead:

```sh
curl -fsSL https://deb.nodesource.com/setup_22.x -o nodesource_setup.sh
sudo -E bash nodesource_setup.sh
sudo apt-get install -y nodejs
```

Check, on either system:

```sh
node --version
npm --version
```

`node` must print `v20` or higher.

## 2. Get the code and build it

You need only this folder, not the whole OpenBMC repository. With Git (on
Windows, Git for Windows), this downloads just this folder:

```sh
git clone --depth 1 --filter=blob:none --sparse https://github.com/nimeskan/openbmc.git
cd openbmc
git sparse-checkout set beaglebone/redfish-dashboard
cd beaglebone/redfish-dashboard
```

| Option | Meaning |
| --- | --- |
| `--depth 1` | Only the latest commit, no history |
| `--filter=blob:none --sparse` | Don't download file contents until asked; start with only the top folder |
| `git sparse-checkout set <folder>` | Download and show just this folder |

Then, in `beaglebone/redfish-dashboard`:

```sh
npm install
npm run build
```

| Command | What it does |
| --- | --- |
| `npm install` | Downloads the two build tools in `package.json`: the TypeScript compiler and Node.js's type definitions. The program itself needs no packages when it runs. |
| `npm run build` | Compiles `src/server/*.ts` into `dist/` (the server) and `src/web/*.ts` into `public/js/` (the page) |

The same commands work in PowerShell, Command Prompt and a Linux shell.

## 3. Try it without a board

```sh
npm run demo
```

Then open **<http://127.0.0.1:8080>**. A built-in pretend BMC serves the
three AM13E230 sensors, and every 2 minutes runs through a warning, a
critical reading, a voltage dip and an outage, so you can see each state.
Stop it with **Ctrl-C**.

![Demo mode in dark mode](images/dashboard-demo-dark.png)

## 4. Watch your BeagleBone

```sh
node dist/server/main.js --bmc evb-beaglebone.local
```

Use the board's IP address instead if the name doesn't resolve, e.g.
`--bmc 192.168.1.50`. `https://` is added for you. Expected:

```
redfish-dashboard: not checking the BMC's HTTPS certificate (use --ca <file> to check it)
redfish-dashboard: watching https://evb-beaglebone.local every 2 s
redfish-dashboard: open http://127.0.0.1:8080
```

Open <http://127.0.0.1:8080>. The page goes live within a couple of seconds.
Stop with **Ctrl-C**, which also logs the dashboard out of the BMC.

**Why `node dist/server/main.js` and not `npm start -- …`?** Both work in a
Linux shell. In Windows PowerShell 5.1, the `--` can get lost, and npm then
takes `--bmc` as one of its own settings. Calling `node` directly works the
same everywhere.

All the options:

| Option | Default | Meaning |
| --- | --- | --- |
| `--bmc <address>` | (required) | The BMC: a name, an IP address, or a full `https://…` URL |
| `--user <name>` | `root` | Redfish user |
| `--password <pw>` | `0penBmc` | Redfish password (see [section 7](#7-security-notes) for a safer way) |
| `--interval <s>` | `2` | Seconds between polls |
| `--history <min>` | `60` | Minutes of history to keep, in memory |
| `--port <n>` | `8080` | The dashboard's own port |
| `--host <addr>` | `127.0.0.1` | Address to listen on. The default means only this computer can open it. |
| `--ca <file>` | none | Check the BMC's HTTPS certificate against this file ([section 7](#7-security-notes)) |
| `--cert-name <name>` | none | With `--ca`: the name the certificate must be issued to |
| `--demo` | off | Use the built-in pretend BMC |
| `--help` | | Show the options |

## 5. What the page shows

![The same page at phone size](images/dashboard-phone.png)

* **The top bar:** the BMC's address and what it says about itself (manager
  model, firmware, Redfish version). On the right, the connection: **Live**
  with the time of the last poll and how long it took. If the BMC stops
  answering, the reason appears there in red.
* **The summary chips:** how many sensors are OK, Warning, Critical or
  Unavailable right now.
* **The time window:** 5, 15 or 60 minutes. The browser remembers your
  choice.
* **One section per Redfish chassis, one card per sensor.** Each card shows:
  * the name, the reading type and the Redfish Id;
  * the health: the coloured edge and badge follow Redfish `Status.Health`,
    or show Unavailable when `Status.State` isn't `Enabled`;
  * the latest reading in big type;
  * the chart:
    * the line takes the card's colour (blue when OK, amber for Warning,
      red for Critical);
    * dashed lines are the thresholds: amber for warning, red for critical.
      Only thresholds near the readings are drawn, so a 110 °C limit doesn't
      flatten a line around 30 °C. The text under the chart lists them all;
    * grey bands are times with no reading;
    * hovering shows the exact time and value;
  * min / avg / max over the chosen window;
  * **CSV**: the full history (up to `--history` minutes) as a spreadsheet
    file.
* **Events:** each change the dashboard saw, newest first: `OK → Warning`,
  `OK → UnavailableOffline`, a sensor appearing or disappearing, the
  connection dropping and coming back. These are the dashboard's own
  observations, worked out by comparing successive polls; they're not the
  BMC's event log.

**Everything is kept in memory.** Restarting the dashboard starts the charts
from empty.

## 6. How it works

![Architecture: browser, dashboard server, BMC](images/architecture.svg)

The browser never talks to the BMC itself. The **dashboard server** holds the
password and the Redfish session, polls the BMC, keeps the history, and
serves the page plus a small JSON API.

| File | Job |
| --- | --- |
| [`src/server/main.ts`](src/server/main.ts) | Reads the options; starts the poller and the web server; Ctrl-C closes the Redfish session |
| [`src/server/redfish.ts`](src/server/redfish.ts) | The Redfish client, on Node's own `http`/`https`: session login, GET JSON, log in again on `401`, log out; readable network error messages |
| [`src/server/poller.ts`](src/server/poller.ts) | Finds the sensors, polls them, keeps the history, notices changes |
| [`src/server/http.ts`](src/server/http.ts) | Serves `public/`, `/api/state`, `/api/stream` and the CSV files |
| [`src/server/mock.ts`](src/server/mock.ts) | The pretend BMC for `--demo` (also runs on its own: `npm run mock`) |
| [`src/shared/types.ts`](src/shared/types.ts) | The JSON shapes the server sends and the page reads, used by both sides |
| [`src/web/app.ts`](src/web/app.ts) | The page: first load, live updates, cards, summary, events |
| [`src/web/chart.ts`](src/web/chart.ts) | The charts, drawn as SVG by hand: no chart library, no internet needed |
| [`public/index.html`](public/index.html), [`public/style.css`](public/style.css) | The page layout; light and dark themes follow your system setting |

**Talking to Redfish:**
1. **Log in** with `POST /redfish/v1/SessionService/Sessions` (user name and
   password). bmcweb answers with an **`X-Auth-Token`** header; every later
   request carries it. That's cheaper for the BMC than sending the password
   with each request.
2. **Find the sensors:** `/redfish/v1` → `/Managers/<first>` (model and
   firmware) → `/Chassis` → each chassis → its `Sensors` collection → the
   sensor URIs. This is repeated every 30 seconds, so sensors that appear
   later (a driver started after the dashboard) are picked up.
3. **Poll:** every 2 seconds, `GET` each sensor URI, up to 6 at a time. It's
   one request per sensor because bmcweb's `$expand` (all sensors in one
   reply) is only there when bmcweb is built with an extra option, which our
   image doesn't have. For our 3 sensors a poll took about 60–80 ms.
4. **From each sensor** it keeps `Reading`, `Status.Health`, `Status.State`,
   `ReadingType`, `ReadingUnits`, the range and the four thresholds.
5. **Errors:**
   * a `401` means the session expired: it logs in again;
   * if every sensor fails, it reports the BMC as unreachable and keeps
     trying;
   * after a **refused login** it waits **30 s** between tries instead of
     2 s, because many BMCs lock an account after repeated failed logins.

**The dashboard's own API** (on port 8080):

| Request | Reply |
| --- | --- |
| `GET /api/state` | Everything, as JSON: BMC info, connection status, every sensor with its full history, the events. The page loads this once. |
| `GET /api/stream` | **Server-sent events**: an open HTTP response on which the server writes one `update` message after every poll (the new readings, current thresholds, new events). The browser's built-in `EventSource` reads it and reconnects by itself if the server restarts. |
| `GET /api/sensors/<id>.csv` | One sensor's history: `time_iso,time_ms,value` |

The two TypeScript configurations build the two halves differently:
`tsconfig.server.json` for Node.js (`module: nodenext`, output in `dist/`),
`tsconfig.web.json` for the browser (`lib: dom`, output in `public/js/`).
Both share `src/shared/types.ts`, so the server and the page agree on the
API's shapes at compile time.

## 7. Security notes

* **The dashboard has no login of its own.** By default it listens on
  `127.0.0.1`, so only your computer can open it. `--host 0.0.0.0` lets
  others on your network see the sensors without a password; use it only on
  a network you trust.
* **Keep the password off the command line.** A password given with
  `--password` is visible to other users of the computer (in the process
  list). Set it in the environment instead:

  | Shell | Command |
  | --- | --- |
  | Linux | `BMC_PASSWORD='…' node dist/server/main.js --bmc evb-beaglebone.local` |
  | PowerShell | `$env:BMC_PASSWORD='…'; node dist/server/main.js --bmc evb-beaglebone.local` |
  | Command Prompt | `set BMC_PASSWORD=…` then `node dist/server/main.js --bmc evb-beaglebone.local` |

  `BMC_USER` and `BMC_URL` work the same way.
* **The BMC's certificate isn't checked by default.** OpenBMC makes a
  self-signed certificate at first boot, which no computer trusts, so
  checking it would always fail. The dashboard says so when it starts. To
  check it, save the BMC's certificate once and pin it:

  ```sh
  openssl s_client -connect evb-beaglebone.local:443 </dev/null 2>/dev/null | openssl x509 > bmc.pem
  node dist/server/main.js --bmc evb-beaglebone.local --ca bmc.pem --cert-name testhost
  ```

  * **Why `--cert-name testhost`:** OpenBMC's own certificate is issued to
    the name `testhost`, not to the board's address. Without it, the check
    fails with `the certificate is issued to DNS:testhost, not to this
    address`.
  * **After pinning,** a different certificate (another device answering
    at that address) is refused.
  * **On Windows,** `openssl` comes with Git for Windows (in Git Bash).

## 8. Troubleshooting

| Symptom | Cause | What to do |
| --- | --- | --- |
| `node: command not found`, or `'node' is not recognized` | Node.js isn't installed, or the terminal was opened before installing | Section 1; open a new terminal |
| `npm install` warns `EBADENGINE … required: { node: '>=20' }` | Node.js older than 20 | `node --version`; section 1 |
| Top bar: `connection refused (is bmcweb running?)` | Nothing answers HTTPS at that address | Check the address; `systemctl status bmcweb` on the board |
| `unknown host name` | The name doesn't resolve on this PC | Use the board's IP address |
| `login refused: wrong user name or password` | As it says | Check `--user`/`--password`. It retries every 30 s, not every 2 s. |
| `the certificate is issued to …, not to this address` | `--ca` given, and the name in the certificate differs | Add `--cert-name <that name>` |
| `the certificate doesn't match the --ca file` | The BMC's certificate changed, e.g. after a reflash | Save it again (section 7) |
| `port 8080 is in use` | Another program uses that port | `--port 8090`, then open that port |
| The page says "Dashboard server unreachable, reconnecting…" | The dashboard server was stopped | Start it again; the page reconnects by itself |
| No sensors, connection Live | The BMC has no chassis with sensors | Check `/redfish/v1/Chassis` (in the PMBus guide, section 6 creates the chassis) |

## 9. Ideas for later

* **Use the BMC's own telemetry.** Redfish's TelemetryService can compute
  averages, minimums and maximums over fixed intervals on the BMC. It runs
  on our image, and adding its reports here would be one more `GET`.
* **Get pushed instead of polling.** bmcweb's EventService can push events
  over its own server-sent events stream.
* **Keep history across restarts:** write the samples to a file (CSV or
  SQLite).
* **Show the AVSBus rail's controls.** They'd need a Redfish resource first.
  The rail's target voltage is on D-Bus only, and the browser can only reach
  what bmcweb offers.
