// Virtual fuse panel: the physical fuse box, on a screen, for development
// and for people without the hardware. It starts a real fuseboxd in its own
// room and drives it only through fbctl, the same tool you'd use on the Pi.
//
//   node panel/server.mjs [--bin build/host/bin] [--port 5730]
import { execFile, spawn } from "node:child_process";
import { createServer } from "node:http";
import { readFile } from "node:fs/promises";
import { mkdirSync } from "node:fs";
import { dirname, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";

const here = dirname(fileURLToPath(import.meta.url));
const args = process.argv.slice(2);
const opt = (name, dflt) => {
  const i = args.indexOf(name);
  return i >= 0 && args[i + 1] ? args[i + 1] : dflt;
};
const bin = resolve(opt("--bin", join(here, "..", "build", "host", "bin")));
const port = Number(opt("--port", process.env.PORT || 5730));
const root = process.env.FB_ROOT || "/tmp/fusebox-panel";
const env = {
  ...process.env,
  FB_ROOT: root,
  FB_POLICY: resolve(here, "..", "policy", "fusebox.secpol"),
};

mkdirSync(root, { recursive: true });
const house = spawn(join(bin, "fuseboxd"), [], { env, stdio: ["ignore", "inherit", "inherit"] });
house.on("exit", (code, sig) => {
  console.error(`fuseboxd exited (${sig || code}); stopping the panel`);
  process.exit(1);
});
const stop = () => { house.kill("SIGTERM"); setTimeout(() => process.exit(0), 400); };
process.on("SIGINT", stop);
process.on("SIGTERM", stop);

const fbctl = (...a) =>
  new Promise((ok) =>
    execFile(join(bin, "fbctl"), a, { env, timeout: 5000 }, (err, stdout, stderr) =>
      ok({ code: err ? err.code ?? 1 : 0, out: stdout.trim(), err: stderr.trim() })));

const FUSES = ["valve", "leak", "lights", "voice", "zigbee", "weather"];
const allowed = (a) => {
  const [cmd, x, y] = a;
  if ((cmd === "pull" || cmd === "insert") && FUSES.includes(x) && a.length === 2) return true;
  if (cmd === "leak" && (x === "wet" || x === "dry") && a.length === 2) return true;
  if (cmd === "fault" && FUSES.includes(x) && ["crash", "hang", "spin"].includes(y)) return true;
  if (cmd === "say" && typeof x === "string" && x.length < 200 && a.length === 2) return true;
  if (cmd === "query" && FUSES.includes(x) && a.length === 2) return true;
  return false;
};

const body = (req) =>
  new Promise((ok, bad) => {
    let s = "";
    req.on("data", (c) => { s += c; if (s.length > 4096) bad(new Error("too big")); });
    req.on("end", () => ok(s));
  });

createServer(async (req, res) => {
  try {
    if (req.method === "GET" && (req.url === "/" || req.url === "/index.html")) {
      res.writeHead(200, { "content-type": "text/html; charset=utf-8" });
      res.end(await readFile(join(here, "index.html")));
      return;
    }
    if (req.method === "GET" && req.url === "/api/state") {
      const [s, e] = await Promise.all([fbctl("status", "--json"), fbctl("events")]);
      res.writeHead(s.code ? 503 : 200, { "content-type": "application/json" });
      res.end(s.code ? JSON.stringify({ error: s.err || "panel not answering" })
                     : JSON.stringify({ ...JSON.parse(s.out), events: e.out.split("\n").filter(Boolean) }));
      return;
    }
    if (req.method === "POST" && req.url === "/api/do") {
      const a = JSON.parse(await body(req));
      if (!Array.isArray(a) || !allowed(a)) {
        res.writeHead(400, { "content-type": "application/json" });
        res.end(JSON.stringify({ error: "not allowed" }));
        return;
      }
      const r = await fbctl(...a);
      res.writeHead(200, { "content-type": "application/json" });
      res.end(JSON.stringify(r));
      return;
    }
    res.writeHead(404).end();
  } catch (e) {
    res.writeHead(500, { "content-type": "application/json" });
    res.end(JSON.stringify({ error: String(e.message || e) }));
  }
}).listen(port, "127.0.0.1", () => console.log(`fuse panel on http://localhost:${port}`));
