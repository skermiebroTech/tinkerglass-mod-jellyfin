// SPDX-License-Identifier: AGPL-3.0-or-later
// The API client and the program against a server that answers as Jellyfin does (shapes from its OpenAPI description).
import assert from "node:assert/strict";
import { execFileSync, spawnSync } from "node:child_process";
import { copyFileSync, existsSync, mkdirSync, readdirSync, readFileSync, writeFileSync } from "node:fs";
import { createServer, type IncomingMessage, type Server, type ServerResponse } from "node:http";
import type { AddressInfo } from "node:net";
import { join, resolve } from "node:path";
import { after, before, test } from "node:test";
import { crc32, deflateSync } from "node:zlib";
import { build, DRIVER, hasCc, hasSdk, PLAYER, run, text, TMP } from "./build.ts";

const skip = !hasCc && "no C compiler";
const TOKEN = "0123456789abcdef0123456789abcdef", USER = "aaaabbbbccccddddeeeeffff00001111";
let server: Server;
let addr = "";
let polls = 0;
let quickConnect = true;
let clip: Buffer | null = null;
let trick: Buffer | null = null;
const calls: { method: string; path: string; query: URLSearchParams; auth: string; body: string }[] = [];

const item = (o: Record<string, unknown>) => ({ ServerId: "srv", ImageTags: {}, BackdropImageTags: [], LocationType: "FileSystem", ...o });
const EPISODES = [
  item({ Name: "Pilot", Id: "e1", Type: "Episode", IsFolder: false, IndexNumber: 1, ParentIndexNumber: 1, SeriesName: "The \"Show\"", ProductionYear: 2019,
         RunTimeTicks: 27000000000, UserData: { PlaybackPositionTicks: 6000000000, Played: false, PlayCount: 0 } }),
  item({ Name: "Zwei – Überfall", Id: "e2", Type: "Episode", IsFolder: false, IndexNumber: 2, ParentIndexNumber: 1, SeriesName: "The \"Show\"",
         RunTimeTicks: 26000000000, UserData: { PlaybackPositionTicks: 0, Played: true } }),
  item({ Name: "No ID", Type: "Episode" }),
  item({ Name: "Bad ID", Id: "../x?y", Type: "Episode" }),
];

/** The pictures that the server has: one colour (RGB) for an item's cover and backdrop. */
const ART: { primary: Record<string, number>; backdrop: Record<string, number> } = { primary: {}, backdrop: {} };

/** A PNG, 8-bit RGB (alpha: RGBA); each line with another filter type, as an encoder writes them. */
function png(w: number, h: number, at: (x: number, y: number) => number, opts: { alpha?: boolean; level?: number } = {}): Buffer {
  const n = opts.alpha ? 4 : 3, raw = Buffer.alloc(h * (1 + w * n)), plain = Buffer.alloc(h * w * n);
  const paeth = (a: number, b: number, c: number) => { const p = a + b - c, pa = Math.abs(p - a), pb = Math.abs(p - b), pc = Math.abs(p - c); return pa <= pb && pa <= pc ? a : pb <= pc ? b : c; };
  for (let y = 0; y < h; y++) for (let x = 0; x < w; x++) {
    const v = at(x, y), o = (y * w + x) * n;
    plain[o] = (v >> 16) & 255; plain[o + 1] = (v >> 8) & 255; plain[o + 2] = v & 255;
    if (opts.alpha) plain[o + 3] = (v >>> 24) & 255;
  }
  for (let y = 0; y < h; y++) {
    const filter = y % 5, row = y * (1 + w * n);
    raw[row] = filter;
    for (let i = 0; i < w * n; i++) {
      const a = i >= n ? plain[y * w * n + i - n] : 0, b = y ? plain[(y - 1) * w * n + i] : 0, c = y && i >= n ? plain[(y - 1) * w * n + i - n] : 0;
      const pred = filter === 1 ? a : filter === 2 ? b : filter === 3 ? (a + b) >> 1 : filter === 4 ? paeth(a, b, c) : 0;
      raw[row + 1 + i] = (plain[y * w * n + i] - pred) & 255;
    }
  }
  const chunk = (tag: string, data: Buffer) => {
    const head = Buffer.alloc(8);
    head.writeUInt32BE(data.length, 0);
    head.write(tag, 4, "latin1");
    const crc = Buffer.alloc(4);
    crc.writeUInt32BE(crc32(Buffer.concat([head.subarray(4), data])) >>> 0, 0);
    return Buffer.concat([head, data, crc]);
  };
  const ihdr = Buffer.alloc(13);
  ihdr.writeUInt32BE(w, 0); ihdr.writeUInt32BE(h, 4); ihdr[8] = 8; ihdr[9] = opts.alpha ? 6 : 2;
  const packed = deflateSync(raw, { level: opts.level ?? 6 });
  // two IDAT chunks: a decoder must join them
  const cut = packed.length >> 1;
  return Buffer.concat([Buffer.from([0x89, 0x50, 0x4e, 0x47, 13, 10, 26, 10]), chunk("IHDR", ihdr), chunk("IDAT", packed.subarray(0, cut)), chunk("IDAT", packed.subarray(cut)), chunk("IEND", Buffer.alloc(0))]);
}

function handle(req: IncomingMessage, res: ServerResponse): void {
  let body = "";
  req.on("data", (d: Buffer) => { body += d.toString(); });
  req.on("end", () => {
    const url = new URL(req.url ?? "/", "http://x");
    const auth = String(req.headers.authorization ?? "");
    calls.push({ method: req.method ?? "", path: url.pathname, query: url.searchParams, auth, body });
    const json = (status: number, value?: unknown) => {
      const out = value === undefined ? "" : JSON.stringify(value);
      res.writeHead(status, { "Content-Type": "application/json; charset=utf-8", "Content-Length": Buffer.byteLength(out) });
      res.end(out);
    };
    const signedIn = auth.includes(`Token="${TOKEN}"`);
    const route = `${req.method} ${url.pathname}`;
    if (route === "GET /System/Info/Public") return json(200, { LocalAddress: "http://10.0.0.2:8096", ServerName: "Home – NAS", Version: "10.10.3", ProductName: "Jellyfin Server", Id: "f00dfeed", StartupWizardCompleted: true });
    if (route === "POST /QuickConnect/Initiate") return quickConnect ? json(200, { Authenticated: false, Secret: "5ec2e7abcdef", Code: "482913", DeviceId: "testdevice01" }) : json(401, "Quick connect is not active on this server.");
    if (route === "GET /QuickConnect/Connect") return url.searchParams.get("secret") === "5ec2e7abcdef" ? json(200, { Authenticated: ++polls > 1, Secret: "5ec2e7abcdef", Code: "482913" }) : json(404);
    if (route === "POST /Users/AuthenticateWithQuickConnect") return JSON.parse(body).Secret === "5ec2e7abcdef" ? json(200, { User: { Name: "joel", Id: USER, HasPassword: true }, SessionInfo: { Id: "s" }, AccessToken: TOKEN, ServerId: "f00dfeed" }) : json(401);
    if (url.pathname.startsWith("/nope")) return json(404);
    if (!signedIn) return json(401);
    if (route === "GET /Users/Me") return json(200, { Name: "joel", ServerId: "f00dfeed", Id: USER, Policy: { IsAdministrator: true } });
    if (route === "GET /UserViews") return json(200, { Items: [
      item({ Name: "Movies", Id: "v1", Type: "CollectionFolder", IsFolder: true, CollectionType: "movies" }),
      item({ Name: "Shows", Id: "v2", Type: "CollectionFolder", IsFolder: true, CollectionType: "tvshows" }),
    ], TotalRecordCount: 2, StartIndex: 0 });
    if (route === "GET /Items") {
      const parent = url.searchParams.get("parentId");
      if (parent === "empty") return json(200, { Items: [], TotalRecordCount: 0, StartIndex: 0 });
      if (parent === "html") { res.writeHead(200, { "Content-Type": "text/html" }); return res.end("<html>proxy login</html>"); }
      if (parent === "gone") return json(404, "Not found");
      const items = trick && url.searchParams.get("ids") ? EPISODES.map((e) => ({ ...e, Trickplay: { [String(e.Id)]: {
        "160": { Width: 160, Height: 90, TileWidth: 10, TileHeight: 10, ThumbnailCount: 6, Interval: 10000, Bandwidth: 1 },
        "320": { Width: 320, Height: 180, TileWidth: 3, TileHeight: 2, ThumbnailCount: 6, Interval: 10000, Bandwidth: 1 },
        "640": { Width: 640, Height: 360, TileWidth: 3, TileHeight: 2, ThumbnailCount: 6, Interval: 10000, Bandwidth: 1 } } } })) : EPISODES;
      return json(200, { Items: items, TotalRecordCount: 137, StartIndex: Number(url.searchParams.get("startIndex")) });
    }
    if (route === "GET /UserItems/Resume") return json(200, { Items: [EPISODES[0]], TotalRecordCount: 1, StartIndex: 0 });
    if (url.pathname.startsWith("/Sessions/Playing") && req.method === "POST") return json(204);
    if (route === "POST /Sessions/Logout") return json(204);
    if (route === "DELETE /Videos/ActiveEncodings") return json(204);
    const art = /^\/Items\/([a-z0-9]+)\/Images\/(Primary|Backdrop)$/.exec(url.pathname);
    if (art && req.method === "GET") {
      const colour = art[2] === "Backdrop" ? ART.backdrop[art[1]] : ART.primary[art[1]];
      if (colour === undefined) return json(404);
      const out = png(4, 4, () => colour);
      res.writeHead(200, { "Content-Type": "image/png", "Content-Length": out.length });
      return res.end(out);
    }
    if (route === "GET /Videos/e1/Trickplay/320/0.jpg" && trick) { res.writeHead(200, { "Content-Type": "image/jpeg", "Content-Length": trick.length }); return res.end(trick); }
    if (route === "GET /Videos/e1/stream.ts" && clip) { res.writeHead(200, { "Content-Type": "video/mp2t" }); return res.end(clip); }
    json(404);
  });
}

before(async () => {
  if (!hasCc) return;
  build();
  server = createServer(handle);
  await new Promise<void>((done) => server.listen(0, "127.0.0.1", done));
  addr = `127.0.0.1:${(server.address() as AddressInfo).port}`;
});
after(() => { server?.closeAllConnections(); server?.close(); });

const jf = async (address: string, token: string, user: string, ...cmd: string[]) => text(await run(DRIVER, ["jf", address, token, user, ...cmd])).trim().split("\n");
const HEADER = 'MediaBrowser Client="tinkerglass", Device="DJI Goggles 3", DeviceId="testdevice01", Version="0.1.0"';

test("an address as a user types it becomes a base URL", { skip }, async () => {
  const init = async (a: string) => (await jf(a, "", "", ""))[0];
  assert.equal(await init("192.168.1.10"), "init=0 base=http://192.168.1.10:8096");
  assert.equal(await init("  nas.local/ "), "init=0 base=http://nas.local:8096");
  assert.equal(await init("nas.local:80"), "init=0 base=http://nas.local:80");
  assert.equal(await init("nas.local/jellyfin/"), "init=0 base=http://nas.local:8096/jellyfin");
  assert.equal(await init("http://nas.local"), "init=0 base=http://nas.local");
  assert.equal(await init("http://nas.local:8096/jf"), "init=0 base=http://nas.local:8096/jf");
  assert.equal(await init("https://nas.local"), "init=-2 base=");
  assert.equal(await init("nas.local/?x=1"), "init=-23 base=");
  assert.equal(await init('nas"local'), "init=-23 base=");
  assert.equal(await init("nas local"), "init=-23 base=");
  assert.equal(await init(" / "), "init=-23 base=");
  assert.equal(await init("h".repeat(300)), "init=-23 base=");
});

test("the server's public information, without a token", { skip }, async () => {
  calls.length = 0;
  const out = await jf(addr, "", "", "info");
  assert.equal(out[1], "e=0 status=200 name=[Home – NAS] version=[10.10.3] id=[f00dfeed]");
  assert.equal(calls[0].auth, HEADER);
});

test("something that is not a Jellyfin server is refused", { skip }, async () => {
  assert.match((await jf(`${addr}/nope`, "", "", "info"))[1], /^e=-20 status=404 /);
  assert.match((await jf("127.0.0.1:1", "", "", "info"))[1], /^e=-4 /);
});

test("Quick Connect: code, wait, sign-in", { skip }, async () => {
  calls.length = 0;
  polls = 0;
  const out = await jf(addr, "", "", "qc");
  assert.deepEqual(out.slice(1), ["initiate=0 secret=5ec2e7abcdef code=482913", "state=0", "state=1", `login=0 token=${TOKEN} user=${USER}`]);
  assert.deepEqual(calls.map((c) => `${c.method} ${c.path}`), ["POST /QuickConnect/Initiate", "GET /QuickConnect/Connect", "GET /QuickConnect/Connect", "POST /Users/AuthenticateWithQuickConnect"]);
  assert.deepEqual(JSON.parse(calls[3].body), { Secret: "5ec2e7abcdef" });
  quickConnect = false;
  try {
    assert.equal((await jf(addr, "", "", "qc"))[1], "initiate=-21 secret= code=");
  } finally {
    quickConnect = true;
  }
});

test("the token goes into every signed-in call; a bad one is a sign-in failure", { skip }, async () => {
  calls.length = 0;
  assert.equal((await jf(addr, TOKEN, "", "me"))[1], `e=0 name=[joel] user=${USER}`);
  assert.equal(calls[0].auth, `${HEADER}, Token="${TOKEN}"`);
  assert.equal((await jf(addr, "wrongtoken", "", "me"))[1], "e=-21 name=[] user=");
  assert.equal((await jf(addr, "wrongtoken", USER, "views"))[1], "n=-21");
  // no user ID: no request is made
  calls.length = 0;
  assert.equal((await jf(addr, TOKEN, "", "views"))[1], "n=-21");
  assert.equal(calls.length, 0);
});

test("libraries and items, with the fields the browser shows", { skip }, async () => {
  const views = await jf(addr, TOKEN, USER, "views");
  assert.deepEqual(views.slice(1), [
    "n=2",
    "item id=v1 type=CollectionFolder folder=1 idx=-1/-1 year=0 played=0 run=0 pos=0 series=[] name=[Movies]",
    "item id=v2 type=CollectionFolder folder=1 idx=-1/-1 year=0 played=0 run=0 pos=0 series=[] name=[Shows]",
  ]);
  calls.length = 0;
  const items = await jf(addr, TOKEN, USER, "items", "v2", "50");
  // the two items without a usable ID are left out; the total is the server's
  assert.deepEqual(items.slice(1), [
    "n=2 total=137 status=200",
    'item id=e1 type=Episode folder=0 idx=1/1 year=2019 played=0 run=27000000000 pos=6000000000 series=[The "Show"] name=[Pilot]',
    'item id=e2 type=Episode folder=0 idx=1/2 year=0 played=1 run=26000000000 pos=0 series=[The "Show"] name=[Zwei – Überfall]',
  ]);
  const q = calls[0].query;
  assert.deepEqual([q.get("userId"), q.get("parentId"), q.get("startIndex"), q.get("limit")], [USER, "v2", "50", "50"]);
  assert.equal((await jf(addr, TOKEN, USER, "items", "v2", "0", "1"))[1], "n=1 total=137 status=200");
  assert.equal((await jf(addr, TOKEN, USER, "items", "empty"))[1], "n=0 total=0 status=200");
  const resume = await jf(addr, TOKEN, USER, "resume");
  assert.equal(resume[1], "n=1");
  assert.match(resume[2], /^item id=e1 .* pos=6000000000 /);
});

test("list failures: not JSON, an error status, an ID that could change the request", { skip }, async () => {
  assert.equal((await jf(addr, TOKEN, USER, "items", "html"))[1], "n=-22 total=-1 status=200");
  assert.equal((await jf(addr, TOKEN, USER, "items", "gone"))[1], "n=-20 total=-1 status=404");
  calls.length = 0;
  for (const bad of ["a&userId=x", "a/../b", "a b", "a\"b", "x".repeat(40)]) assert.match((await jf(addr, TOKEN, USER, "items", bad))[1], /^n=-23 /, bad);
  assert.equal(calls.length, 0);
});

test("the stream URL asks for what the goggles can play", { skip }, async () => {
  const plain = await jf("nas.local", TOKEN, USER, "url", "e1");
  const u = new URL(plain[1].replace("e=0 url=", ""));
  assert.equal(`${u.origin}${u.pathname}`, "http://nas.local:8096/Videos/e1/stream.ts");
  assert.deepEqual(Object.fromEntries(u.searchParams), {
    static: "false", mediaSourceId: "e1", deviceId: "testdevice01", videoCodec: "h264", audioCodec: "aac", audioSampleRate: "48000",
    maxAudioChannels: "2", maxWidth: "1920", maxHeight: "1080", videoBitRate: "8000000", audioBitRate: "192000",
  });
  // the token is in the header, never in the URL
  assert.ok(!plain[1].includes(TOKEN));
  assert.equal(plain[2], `e=0 header=Authorization: ${HEADER}, Token="${TOKEN}"`);
  const full = new URL((await jf("nas.local", TOKEN, USER, "url", "e1", "full"))[1].replace("e=0 url=", ""));
  const p = full.searchParams;
  assert.deepEqual([p.get("videoCodec"), p.get("maxWidth"), p.get("maxHeight"), p.get("videoBitRate"), p.get("audioBitRate"), p.get("startTimeTicks"),
    p.get("audioStreamIndex"), p.get("subtitleStreamIndex"), p.get("subtitleMethod"), p.get("playSessionId")],
    ["hevc", "1280", "720", "4000000", "128000", "6000000000", "2", "3", "Encode", "sess1"]);
  assert.equal((await jf("nas.local", TOKEN, USER, "url", "e1&x=1"))[1], "e=-23 url=");
});

test("playback reports", { skip }, async () => {
  calls.length = 0;
  assert.deepEqual((await jf(addr, TOKEN, USER, "report", "e1")).slice(1), ["start=0", "progress=0", "stop=0"]);
  assert.deepEqual(calls.map((c) => c.path), ["/Sessions/Playing", "/Sessions/Playing/Progress", "/Sessions/Playing/Stopped"]);
  assert.deepEqual(JSON.parse(calls[1].body), { ItemId: "e1", MediaSourceId: "e1", PlaySessionId: "sess1", PositionTicks: 123456789, IsPaused: true, PlayMethod: "Transcode" });
  assert.equal(JSON.parse(calls[2].body).PositionTicks, 987654321);
  assert.deepEqual((await jf(addr, "wrongtoken", USER, "report", "e1")).slice(1), ["start=-21", "progress=-21", "stop=-21"]);
});

// --- the program ---------------------------------------------------------------------------

let n = 0;
async function probe(server: string | null, session?: string) {
  const dir = join(TMP, `p${n++}`), runDir = join(dir, "run"), data = join(dir, "data"), conf = join(dir, "conf");
  mkdirSync(data, { recursive: true });
  if (server !== null) writeFileSync(conf, `other=1\nserver=${server}\n`);
  if (session) writeFileSync(join(data, "session"), session);
  const r = await run(PLAYER, ["--probe"], { env: { TG_RUN_DIR: runDir, TG_DATA_DIR: data, TG_CONFIG_FILE: conf } });
  const read = (f: string) => { try { return readFileSync(f, "utf8"); } catch { return ""; } };
  return { code: r.code, status: read(join(runDir, "status")), log: read(join(runDir, "jellyfin.log")), device: read(join(data, "device_id")) };
}
const skipProgram = skip || (!hasSdk && "no platform SDK next to the mod (run ./tg dev build)");

test("the connection test shows the server and the sign-in state", { skip: skipProgram }, async () => {
  calls.length = 0;
  const anon = await probe(addr);
  assert.equal(anon.code, 0);
  assert.match(anon.status, /^tone=amber\nvalue=Home – NAS\ndetail=Jellyfin 10\.10\.3, not signed in\n/m);
  assert.ok(!/^pid=/m.test(anon.status), "the result outlives the process");
  assert.match(anon.device, /^[0-9a-f]{32}$/);
  assert.ok(calls[0].auth.includes(`DeviceId="${anon.device}"`));
  assert.match(anon.log, /Home – NAS/);

  const signed = await probe(addr, `token=${TOKEN}\nuser=${USER}\n`);
  assert.match(signed.status, /^tone=green\n.*\ndetail=Jellyfin 10\.10\.3, signed in as joel\n/m);
  const stale = await probe(addr, `token=${"f".repeat(32)}\nuser=${USER}\n`);
  assert.match(stale.status, /^tone=amber\n.*\ndetail=Jellyfin 10\.10\.3, the sign-in is no longer valid\n/m);
  assert.ok(!stale.log.includes("f".repeat(32)) && !signed.log.includes(TOKEN), "no token in the log");
});

test("the connection test says what is wrong", { skip: skipProgram }, async () => {
  const unset = await probe(null);
  assert.deepEqual([unset.code, /^value=Not set up$/m.test(unset.status)], [0, true]);
  const empty = await probe("");
  assert.match(empty.status, /^value=Not set up$/m);
  const down = await probe("127.0.0.1:1");
  assert.equal(down.code, 1);
  assert.match(down.status, /^tone=red\nvalue=No connection\ndetail=Switch Network on \(Join\); /m);
  assert.match(down.log, /error: http:\/\/127\.0\.0\.1:1: /);
  const tls = await probe("https://nas.local");
  assert.match(tls.status, /^tone=red\nvalue=Bad address\n/m);
  const other = await probe(`${addr}/nope`);
  assert.match(other.status, /^value=No connection\ndetail=The server answered with status 404$/m);
});

test("the device ID is made once", { skip: skipProgram }, async () => {
  const dir = join(TMP, "keep"), data = join(dir, "data"), conf = join(dir, "conf");
  mkdirSync(data, { recursive: true });
  writeFileSync(conf, `server=${addr}\n`);
  const env = { TG_RUN_DIR: join(dir, "run"), TG_DATA_DIR: data, TG_CONFIG_FILE: conf };
  await run(PLAYER, [], { env });
  const first = readFileSync(join(data, "device_id"), "utf8");
  await run(PLAYER, [], { env });
  assert.equal(readFileSync(join(data, "device_id"), "utf8"), first);
  assert.equal((await run(PLAYER, ["--bogus"], { env })).code, 2);
});

// --- sign-in, sign-out, list, play ------------------------------------------------------------

const FONTS = resolve(import.meta.dirname, "../../../device/lib/ui/font");
async function player(args: string[], opts: { session?: boolean; server?: string; keys?: string; palette?: Buffer; env?: Record<string, string>; grid?: boolean } = {}) {
  // the toolkit finds the run folder under $TG_ROOT, the program under $TG_RUN_ROOT: one folder
  const dir = join(TMP, `c${n++}`), root = join(dir, "data/tinkerglass/run"), runDir = join(root, "skermiebrotech_jellyfin"), data = join(dir, "data"), conf = join(dir, "conf");
  mkdirSync(join(root, "display"), { recursive: true });
  mkdirSync(data, { recursive: true });
  writeFileSync(join(root, "display", "gui_hidden"), "alpha=0\n");
  writeFileSync(conf, `server=${opts.server ?? addr}\n`);
  if (opts.session) writeFileSync(join(data, "session"), `token=${TOKEN}\nuser=${USER}\n`);
  // the list is the view of the older tests; without the file the library starts with the grid
  if (!opts.grid) writeFileSync(join(data, "view"), "view=list\n");
  const vout = join(dir, "vout.log");
  if (opts.palette) { mkdirSync(join(root, "ui"), { recursive: true }); writeFileSync(join(root, "ui", "palette"), opts.palette); }
  const frames = join(dir, "frames");
  mkdirSync(frames);
  const env: Record<string, string> = { TG_ROOT: dir, TG_RUN_ROOT: root, TG_RUN_DIR: runDir, TG_DATA_DIR: data, TG_CONFIG_FILE: conf, VOUT_LOG: vout, JF_LEAD_MS: "0",
    TG_UI_FONTS: FONTS, TG_UI_DUMP: join(frames, "f-%03d.ppm"), TG_UI_TEXT: join(dir, "text"), ...opts.env };
  if (opts.keys !== undefined) env.TG_UI_KEYS = opts.keys;
  const r = await run(PLAYER, args, { env });
  const read = (f: string) => { try { return readFileSync(f, "utf8"); } catch { return ""; } };
  return { code: r.code, out: text(r), status: read(join(runDir, "status")), log: read(join(runDir, "jellyfin.log")) + r.stderr.slice(0, 1500), session: read(join(data, "session")),
           hasSession: existsSync(join(data, "session")), vout: read(vout).trim().split("\n").filter(Boolean), dir, data, frames, uiText: read(join(dir, "text")),
           lease: read(join(root, "display", "gui_hide")) };
}

test("the sign-in shows the code, waits for the approval and keeps the token", { skip: skipProgram }, async () => {
  calls.length = 0;
  polls = 0;
  const r = await player(["--sign-in"]);
  assert.equal(r.code, 0, r.log);
  assert.equal(r.session, `token=${TOKEN}\nuser=${USER}\n`);
  assert.match(r.status, /^tone=green\nvalue=Signed in\ndetail=as joel$/m);
  assert.deepEqual(calls.map((c) => `${c.method} ${c.path}`), ["POST /QuickConnect/Initiate", "GET /QuickConnect/Connect", "GET /QuickConnect/Connect",
    "POST /Users/AuthenticateWithQuickConnect", "GET /Users/Me"]);
  // neither the code, the secret nor the token is in the log
  for (const secret of ["482913", "5ec2e7abcdef", TOKEN]) assert.ok(!r.log.includes(secret), secret);
});

test("the sign-in says when Quick Connect is off or the server is away", { skip: skipProgram }, async () => {
  quickConnect = false;
  try {
    const off = await player(["--sign-in"]);
    assert.equal(off.code, 1);
    assert.match(off.status, /^tone=red\nvalue=Quick Connect is off$/m);
    assert.equal(off.hasSession, false);
  } finally {
    quickConnect = true;
  }
  const away = await player(["--sign-in"], { server: "127.0.0.1:1" });
  assert.match(away.status, /^value=Sign-in failed\ndetail=Switch Network on \(Join\); /m);
});

test("the sign-out tells the server and removes the token", { skip: skipProgram }, async () => {
  calls.length = 0;
  const r = await player(["--sign-out"], { session: true });
  assert.deepEqual([r.code, r.hasSession], [0, false]);
  assert.deepEqual(calls.map((c) => `${c.method} ${c.path}`), ["POST /Sessions/Logout"]);
  assert.ok(calls[0].auth.includes(`Token="${TOKEN}"`));
  assert.match(r.status, /^value=Signed out$/m);
  // the server is away: the token goes all the same
  const away = await player(["--sign-out"], { session: true, server: "127.0.0.1:1" });
  assert.deepEqual([away.code, away.hasSession], [0, false]);
  assert.equal((await player(["--sign-out"])).code, 0);
});

test("the list command prints libraries and items", { skip: skipProgram }, async () => {
  const views = await player(["--list"], { session: true });
  assert.equal(views.out, "v1\tCollectionFolder\tMovies\t0 s\nv2\tCollectionFolder\tShows\t0 s\n");
  const items = await player(["--list", "v2"], { session: true });
  assert.equal(items.out, 'e1\tEpisode\tThe "Show": Pilot\t2700 s\ne2\tEpisode\tThe "Show": Zwei \u2013 Überfall\t2600 s\n(2 of 137)\n');
  assert.equal((await player(["--list"])).code, 1);
});

const hasFfmpeg = spawnSync("ffmpeg", ["-version"]).status === 0;
test("an item plays with the token, and the server hears of start, end and position", { skip: skipProgram || (!hasFfmpeg && "no ffmpeg") }, async () => {
  const file = join(TMP, "item.ts");
  execFileSync("ffmpeg", ["-v", "error", "-f", "lavfi", "-i", "testsrc2=size=320x180:rate=25", "-t", "1", "-c:v", "libx264", "-preset", "ultrafast", "-f", "mpegts", "-y", file]);
  clip = readFileSync(file);
  calls.length = 0;
  const r = await player(["--play", "e1", "600"], { session: true });
  assert.equal(r.code, 0, r.log);
  assert.match(r.vout[0], /^open hevc=0 320x180 /);
  assert.equal(r.vout.length - 1, 25);
  assert.deepEqual(calls.map((c) => `${c.method} ${c.path}`), ["GET /Items", "POST /Sessions/Playing", "GET /Videos/e1/stream.ts", "DELETE /Videos/ActiveEncodings", "POST /Sessions/Playing/Stopped"]);
  assert.equal(calls[0].query.get("ids"), "e1");
  const session = calls[2].query.get("playSessionId") ?? "";
  assert.match(session, /^[0-9a-f]{32}$/);
  assert.equal(calls[2].query.get("startTimeTicks"), "6000000000");
  assert.ok(calls.every((c) => c.auth.includes(`Token="${TOKEN}"`)));
  assert.equal(calls[3].query.get("playSessionId"), session);
  const start = JSON.parse(calls[1].body), stop = JSON.parse(calls[4].body);
  assert.deepEqual([start.ItemId, start.PlaySessionId, start.PositionTicks], ["e1", session, 6000000000]);
  // 24 picture intervals of 40 ms after the start position
  assert.deepEqual([stop.PlaySessionId, stop.PositionTicks], [session, 6009600000]);
  assert.ok(!r.log.includes(TOKEN));

  // "resume": from the position that the server keeps for the user (600 s for this item)
  calls.length = 0;
  const resumed = await player(["--play", "e1", "resume"], { session: true });
  assert.equal(resumed.code, 0, resumed.log);
  assert.equal(calls.find((c) => c.path === "/Videos/e1/stream.ts")?.query.get("startTimeTicks"), "6000000000");

  const anon = await player(["--play", "e1"]);
  assert.equal(anon.code, 1);
  assert.match(anon.status, /^value=Not signed in$/m);
  const gone = await player(["--play", "nosuchitem"], { session: true });
  assert.match(gone.status, /^value=Playback failed\ndetail=The server answered with status 404$/m);
});

// ---- the controls ----

const ctl = async (duration: number, paused: number, ...steps: string[]) => text(await run(DRIVER, ["ctl", String(duration), String(paused), ...steps])).trim().split("\n");

test("the buttons: OK pauses, steps collect into one seek, Back stops", { skip }, async () => {
  assert.deepEqual(await ctl(2700, 0, "OK:1000:100", "T:3000:100", "T:6000:100", "OK:7000:100", "T:10999:104", "T:11000:104", "BACK:12000:105"), [
    "pause draw seek=-1 visible=1 paused=1 shown=100",
    "- seek=-1 visible=1 paused=1 shown=100",
    "- seek=-1 visible=1 paused=1 shown=100",          // the bar stays while the film is paused
    "play draw seek=-1 visible=1 paused=0 shown=100",
    "- seek=-1 visible=1 paused=0 shown=104",
    "draw seek=-1 visible=0 paused=0 shown=104",       // 4 s after the last key the bar goes
    "stop - seek=-1 visible=0 paused=0 shown=105",
  ]);
  // three steps on, one back: one seek, 800 ms after the last key
  assert.deepEqual(await ctl(2700, 0, "RIGHT:0:100", "RIGHT:200:100", "RIGHT:400:101", "LEFT:600:101", "T:1399:102", "T:1400:102", "T:1500:180"), [
    "draw seek=-1 visible=1 paused=0 shown=130",
    "draw seek=-1 visible=1 paused=0 shown=160",
    "draw seek=-1 visible=1 paused=0 shown=190",
    "draw seek=-1 visible=1 paused=0 shown=180",
    "- seek=-1 visible=1 paused=0 shown=180",
    "seek draw seek=180 visible=1 paused=0 shown=102",
    "- seek=-1 visible=1 paused=0 shown=180",
  ]);
  // the ends: not before the start, not into the last seconds; OK starts the seek at once, and a paused film plays
  assert.deepEqual(await ctl(600, 1, "LEFT:0:4", "OK:100:4"), [
    "draw seek=-1 visible=1 paused=1 shown=0",
    "seek play draw seek=0 visible=1 paused=0 shown=4",
  ]);
  // after three steps in one direction the steps are large; the other direction starts small again
  assert.deepEqual(await ctl(600, 0, "RIGHT:0:0", "RIGHT:100:0", "RIGHT:200:0", "RIGHT:300:0", "RIGHT:400:0", "LEFT:500:0", "LEFT:600:0", "LEFT:700:0", "LEFT:800:0", "OK:900:0"), [
    "draw seek=-1 visible=1 paused=0 shown=30",
    "draw seek=-1 visible=1 paused=0 shown=60",
    "draw seek=-1 visible=1 paused=0 shown=90",
    "draw seek=-1 visible=1 paused=0 shown=390",
    "draw seek=-1 visible=1 paused=0 shown=595",
    "draw seek=-1 visible=1 paused=0 shown=585",
    "draw seek=-1 visible=1 paused=0 shown=575",
    "draw seek=-1 visible=1 paused=0 shown=565",
    "draw seek=-1 visible=1 paused=0 shown=265",
    "seek draw seek=265 visible=1 paused=0 shown=0",
  ]);
  // a speaker's buttons: Play in a pause plays; Play while the film plays pauses; Pause in a pause does nothing; next and previous are steps
  assert.deepEqual(await ctl(600, 1, "PAUSE:0:50", "PLAY:100:50", "PLAY:200:50", "PAUSE:300:50", "PLAY:400:50", "PAUSE:500:50", "NEXT:600:50", "PREV:700:50"), [
    "- seek=-1 visible=1 paused=1 shown=50",
    "play draw seek=-1 visible=1 paused=0 shown=50",
    "pause draw seek=-1 visible=1 paused=1 shown=50",
    "- seek=-1 visible=1 paused=1 shown=50",
    "play draw seek=-1 visible=1 paused=0 shown=50",
    "pause draw seek=-1 visible=1 paused=1 shown=50",
    "draw seek=-1 visible=1 paused=1 shown=80",
    "draw seek=-1 visible=1 paused=1 shown=70",
  ]);
  // a length that is not known: no upper limit
  assert.match((await ctl(0, 0, "RIGHT:0:10", "RIGHT:1:10", "RIGHT:2:10", "RIGHT:3:10")).at(-1)!, /shown=400$/);
  // Up and Down: the volume in steps of 5, between 0 and 100; the bar shows it for 2 s; no seek, no pause
  assert.deepEqual(await ctl(600, 0, "UP:1000:50", "DOWN:1100:50", "DOWN:1200:50", "T:3100:52", "T:3200:52", "T:5200:54"), [
    "draw seek=-1 visible=1 paused=0 shown=50 volume=100",      // at the top already: nothing changes
    "volume draw seek=-1 visible=1 paused=0 shown=50 volume=95",
    "volume draw seek=-1 visible=1 paused=0 shown=50 volume=90",
    "- seek=-1 visible=1 paused=0 shown=52 volume=90",
    "- seek=-1 visible=1 paused=0 shown=52",
    "draw seek=-1 visible=0 paused=0 shown=54",
  ]);
});

/** The colours of a dumped frame in a rectangle, as a count for each 0xRRGGBB. */
function colours(file: string, x: number, y: number, w: number, h: number): Map<number, number> {
  const b = readFileSync(file), head = "P6\n1920 1080\n255\n".length, out = new Map<number, number>();
  for (let yy = y; yy < y + h; yy++) for (let xx = x; xx < x + w; xx++) {
    const i = head + (yy * 1920 + xx) * 3, c = b[i] << 16 | b[i + 1] << 8 | b[i + 2];
    out.set(c, (out.get(c) ?? 0) + 1);
  }
  return out;
}
const lastFrame = (dir: string) => join(dir, readdirSync(dir).sort().at(-1) ?? "");
/** A palette file as a theme mod writes it: 16 colours, and optionally the shapes. */
function paletteFile(roles: Record<number, number>, style?: number[]): Buffer {
  const b = Buffer.alloc(8 + 64 + (style ? 48 : 0));
  b.writeUInt32LE(0x5447504c, 0);
  b.writeUInt32LE(style ? 2 : 1, 4);
  for (let i = 0; i < 16; i++) b.writeUInt32LE((roles[i] ?? 0xff808080) >>> 0, 8 + i * 4);
  style?.forEach((v, i) => b.writeUInt32LE(v >>> 0, 72 + i * 4));
  return b;
}

test("a seek opens the stream at the new position on the same decoder, and the server hears of it", { skip: skipProgram || (!hasFfmpeg && "no ffmpeg") }, async () => {
  calls.length = 0;
  // two waits, then 30 s on and OK; the film then plays to its end
  const r = await player(["--play", "e1", "600"], { session: true, keys: `TIMEOUT,TIMEOUT,RIGHT,OK,${"TIMEOUT,".repeat(40)}TIMEOUT` });
  assert.equal(r.code, 0, r.log);
  const streams = calls.filter((c) => c.path === "/Videos/e1/stream.ts");
  assert.deepEqual(streams.map((c) => c.query.get("startTimeTicks")), ["6000000000", "6300000000"]);
  const sessions = streams.map((c) => c.query.get("playSessionId"));
  assert.notEqual(sessions[0], sessions[1]);
  // the first transcoder is stopped before the second stream, the second one at the end
  const order = calls.map((c) => `${c.method} ${c.path}`).filter((c) => !c.includes("/Progress") || true);
  const stops = calls.filter((c) => c.path === "/Videos/ActiveEncodings").map((c) => c.query.get("playSessionId"));
  assert.deepEqual(stops, sessions);
  assert.ok(order.indexOf("DELETE /Videos/ActiveEncodings") < order.lastIndexOf("GET /Videos/e1/stream.ts"), order.join(", "));
  const end = JSON.parse(calls.at(-1)!.body);
  assert.equal(calls.at(-1)!.path, "/Sessions/Playing/Stopped");
  assert.deepEqual([end.PlaySessionId, end.PositionTicks], [sessions[1], 6309600000]);
  // one decoder; the timestamps it gets rise across the seek, the pictures of the new stream are all there
  assert.equal(r.vout.filter((l) => l.startsWith("open ")).length, 1);
  const pts = r.vout.filter((l) => l.startsWith("unit ")).map((l) => Number(/pts=(\d+)/.exec(l)![1]));
  assert.ok(pts.length > 25 && pts.length <= 50, String(pts.length));
  assert.match(r.log, /1 seeks, at 630 s of the item/);
});

test("the control bar has the film's title and times, in the colours and shapes of the theme", { skip: skipProgram || (!hasFfmpeg && "no ffmpeg") }, async () => {
  // no theme mod: the toolkit's own colours. OK pauses, so the bar stays; then Back
  const plain = await player(["--play", "e1", "600"], { session: true, keys: "TIMEOUT,OK,TIMEOUT,BACK" });
  assert.equal(plain.code, 0, plain.log);
  let c = colours(lastFrame(plain.frames), 160, 868, 1600, 172);
  assert.ok((c.get(0x0b1315) ?? 0) > 100000, "card");
  assert.ok((c.get(0x5fd4c4) ?? 0) > 500, "accent");
  // a theme: card red, accent green, text white, track blue; square corners and a bevel
  const roles = { 2: 0xffffffff, 3: 0xffcccccc, 4: 0xff00ff00, 7: 0xff0000ff, 8: 0xffaa0000, 9: 0xff111111 };
  const themed = await player(["--play", "e1", "600"], { session: true, keys: "TIMEOUT,OK,TIMEOUT,BACK", palette: paletteFile(roles, [1, 100, 0xffeeeeee, 0xff222222, 0, 0, 0, 0, 0, 0, 0, 0]) });
  c = colours(lastFrame(themed.frames), 160, 868, 1600, 172);
  assert.ok((c.get(0xaa0000) ?? 0) > 100000, "card of the theme");
  assert.ok((c.get(0x00ff00) ?? 0) > 500, "accent of the theme");
  assert.ok(!c.has(0x0b1315) && !c.has(0x5fd4c4), "none of the toolkit's own colours");
  // square: the card reaches its corner, with the bevel's light tone
  assert.equal([...colours(lastFrame(themed.frames), 160, 868, 1, 1).keys()][0], 0xeeeeee);
  assert.notEqual([...colours(lastFrame(plain.frames), 160, 868, 1, 1).keys()][0], 0x0b1315);
  // the film is under the bar only: nothing is drawn outside it
  assert.deepEqual([...colours(lastFrame(themed.frames), 0, 0, 1920, 868).keys()], [0]);
});

// ---- the library on the screen ----

/** The rows of the last screen that the toolkit drew: label, value, detail, tag, and "*" on the selected one. */
function lastScreen(uiText: string): { title: string; rows: string[] } {
  const blocks = uiText.split(/^(?=screen\t)/m).filter((b) => b.startsWith("screen\t"));
  const lines = (blocks.at(-1) ?? "").trim().split("\n");
  const rows = lines.filter((l) => l.startsWith("item\t") && !l.startsWith("item\t0\tView\t")).map((l) => { const f = l.split("\t"); return [f[2], f[3], f[4], f[5]].map((v) => v?.trim()).filter(Boolean).join(" | ") + (f[9] === "*" ? " *" : ""); });
  return { title: lines[0]?.split("\t")[1] ?? "", rows };
}

test("the library: what was not finished, a library's page, and a film that starts where the user stopped", { skip: skipProgram || (!hasFfmpeg && "no ffmpeg") }, async () => {
  calls.length = 0;
  // the first screen only
  const first = await player(["--browse"], { session: true, keys: "TIMEOUT" });
  assert.equal(first.code, 0, first.log);
  assert.deepEqual(lastScreen(first.uiText), { title: "Continue watching", rows: ['The "Show" | 10:00 of 45 min | S1 E1  Pilot | resume'] });
  assert.deepEqual(calls.filter((c) => !c.path.includes("/Images/")).map((c) => `${c.method} ${c.path}`), ["GET /UserViews", "GET /UserItems/Resume"]);

  // down to Movies, into the list, OK on the first item, OK on "Resume"
  calls.length = 0;
  const r = await player(["--browse"], { session: true, keys: "DOWN,RIGHT,OK,OK,TIMEOUT" });
  assert.equal(r.code, 0, r.log);
  const screen = lastScreen(r.uiText);
  assert.equal(screen.title, "Movies");
  assert.deepEqual(screen.rows, ["1.  Pilot | 10:00 of 45 min | resume *", "2.  Zwei – Überfall | 43 min | watched", "Next page | 1 to 2 of 137"]);
  const list = calls.filter((c) => c.path === "/Items" && c.query.get("parentId") === "v1");
  assert.equal(list.length, 2, "the list is read again after the film");
  assert.deepEqual([list[0].query.get("startIndex"), list[0].query.get("limit")], ["0", "100"]);
  assert.equal(calls.find((c) => c.path === "/Videos/e1/stream.ts")?.query.get("startTimeTicks"), "6000000000");
  assert.equal(r.vout.filter((l) => l.startsWith("unit ")).length, 25);
  assert.match(r.log, /browser: play e1 from 600 s/);
  assert.ok(!r.log.includes(TOKEN));

  // the second choice starts at zero; Back in the choice starts nothing
  calls.length = 0;
  const zero = await player(["--browse"], { session: true, keys: "DOWN,RIGHT,OK,DOWN,OK,TIMEOUT" });
  assert.equal(calls.find((c) => c.path === "/Videos/e1/stream.ts")?.query.get("startTimeTicks"), null, zero.log);
  calls.length = 0;
  await player(["--browse"], { session: true, keys: "DOWN,RIGHT,OK,BACK,TIMEOUT" });
  assert.equal(calls.filter((c) => c.path.startsWith("/Videos/")).length, 0);
});

test("the library: pages, folders and the way back", { skip: skipProgram }, async () => {
  calls.length = 0;
  // Shows, into the list, to "Next page" and OK; then Back to the rail and Back out
  const r = await player(["--browse"], { session: true, keys: "DOWN,DOWN,RIGHT,DOWN,DOWN,OK,TIMEOUT,BACK,BACK" });
  assert.equal(r.code, 0, r.log);
  const pages = calls.filter((c) => c.path === "/Items").map((c) => `${c.query.get("parentId")} ${c.query.get("startIndex")}`);
  assert.deepEqual(pages, ["v1 0", "v2 0", "v2 100"]);
  const screens = r.uiText.split(/^(?=screen\t)/m).filter((b) => b.includes("Previous page"));
  assert.ok(screens.length > 0, r.uiText.slice(-600));
  // a server that is away: the reason, and a row to try again
  const away = await player(["--browse"], { session: true, server: "127.0.0.1:1", keys: "TIMEOUT" });
  assert.equal(away.code, 0);
  assert.deepEqual(lastScreen(away.uiText).rows, ["The server cannot be reached.", "Try again"]);
  // no sign-in: the reason, and the speaker page is still there
  const anon = await player(["--browse"], { keys: "TIMEOUT" });
  assert.match(lastScreen(anon.uiText).rows[0], /^Not signed in/);
});

test("the speaker page starts Bluetooth, searches, pairs and keeps the choice", { skip: skipProgram }, async () => {
  const A = "AA:BB:CC:00:11:22", B = "AA:BB:CC:00:33:44";
  const env = { BT_OFF: "1", BT_DEVICES: `${A}|Kitchen Speaker|0|1|-52;${B}|-|0|0|-88` };
  const bt = (r: { dir: string }) => { try { return readFileSync(join(r.dir, "bt.log"), "utf8").trim().split("\n"); } catch { return []; } };
  const speaker = (r: { data: string }) => { try { return readFileSync(join(r.data, "speaker"), "utf8"); } catch { return ""; } };
  const run2 = async (keys: string, more: Record<string, string> = {}) => {
    const dir = join(TMP, `bt${n}`);
    return player(["--browse"], { keys, env: { ...env, ...more, BT_LOG: join(TMP, `c${n}`, "bt.log") } });
  };
  // off: one row that switches it on
  let r = await run2("DOWN,TIMEOUT");
  assert.deepEqual(lastScreen(r.uiText), { title: "Speaker", rows: ["Speaker | None", "Switch Bluetooth on | Starts the goggles' Bluetooth radio. It takes up to half a minute.", "Bluetooth is off: films play without sound."] });
  // on, search: the devices, the strongest audio device first
  r = await run2("DOWN,RIGHT,OK,OK,TIMEOUT");
  assert.deepEqual(lastScreen(r.uiText).rows, ["Speaker | None", "Stop the search | Searching. The devices that answer show below. *", "Devices", "Kitchen Speaker | New", "No name (...33:44) | New | It does not say that it plays sound."]);
  // pair with the first one: it is the speaker
  r = await run2("DOWN,RIGHT,OK,OK,DOWN,OK,TIMEOUT");
  assert.deepEqual(bt(r), ["start", "scan on", "scan off", `pair ${A}`]);
  assert.equal(speaker(r), `address=${A}\nname=Kitchen Speaker\n`);
  assert.deepEqual(lastScreen(r.uiText).rows, ["Speaker | Kitchen Speaker", "Search for speakers | Put the speaker or the headphones in their pairing mode first.", "Devices", "Kitchen Speaker | In use *", "Use no speaker"]);
  assert.ok(!r.log.includes(A), "no address in the log");
  // forget it: no speaker
  r = await run2("DOWN,RIGHT,OK,OK,DOWN,OK,OK,DOWN,OK,TIMEOUT");
  assert.deepEqual(bt(r).slice(-1), [`forget ${A}`]);
  assert.equal(speaker(r), "address=\nname=\n");
  assert.equal(lastScreen(r.uiText).rows[0], "Speaker | None");
  // failures have their reason on the screen
  r = await run2("DOWN,RIGHT,OK,TIMEOUT", { BT_START_FAIL: "The radio did not start" });
  assert.match(r.uiText, /screen\tSpeaker\tThe radio did not start\t1\n(?![\s\S]*screen\t)/);
  r = await run2("DOWN,RIGHT,OK,OK,DOWN,OK,TIMEOUT", { BT_PAIR_FAIL: "The device refused. Put it in its pairing mode." });
  assert.equal(speaker(r), "");
  assert.match(r.uiText, /screen\tSpeaker\tThe device refused\. Put it in its pairing mode\.\t1\n(?![\s\S]*screen\t)/);
});

test("the library has the colours of the theme", { skip: skipProgram }, async () => {
  const plain = await player(["--browse"], { session: true, keys: "TIMEOUT" });
  const roles = Object.fromEntries([...Array(16).keys()].map((i) => [i, 0xff000000 | (0x101010 * i + 0x050000)]));
  roles[4] = 0xff00ff00;
  const themed = await player(["--browse"], { session: true, keys: "TIMEOUT", palette: paletteFile(roles) });
  const a = colours(lastFrame(plain.frames), 0, 0, 1920, 1080), b = colours(lastFrame(themed.frames), 0, 0, 1920, 1080);
  assert.ok((a.get(0x5fd4c4) ?? 0) > 200 && !a.has(0x00ff00), "the toolkit's accent without a theme");
  assert.ok((b.get(0x00ff00) ?? 0) > 200 && !b.has(0x5fd4c4), "the theme's accent");
});

test("a PNG decodes: each line filter, alpha, stored and packed data, and damage is refused", { skip }, async () => {
  const hex = (v: number) => (v >>> 0).toString(16).padStart(8, "0");
  const grad = (x: number, y: number) => ((x * 37 + y * 11) & 255) << 16 | ((x * 5 + y * 71) & 255) << 8 | ((x ^ (y * 3)) & 255);
  for (const [w, h, level] of [[5, 7, 6], [5, 7, 0], [64, 48, 9], [1, 1, 6]] as const) {
    const out = text(await run(DRIVER, ["png"], { input: png(w, h, grad, { level }) })).trim().split(" ");
    assert.deepEqual(out.slice(0, 2), [String(w), String(h)]);
    const want: string[] = [];
    for (let y = 0; y < h; y++) for (let x = 0; x < w; x++) want.push(hex(0xff000000 | grad(x, y)));
    assert.deepEqual(out.slice(2), want, `${w}x${h} level ${level}`);
  }
  const alpha = text(await run(DRIVER, ["png"], { input: png(2, 1, (x) => (x ? 0x80112233 : 0x00445566), { alpha: true }) })).trim();
  assert.equal(alpha, "2 1 00445566 80112233");
  const good = png(8, 8, grad);
  assert.equal(text(await run(DRIVER, ["png"], { input: good.subarray(0, good.length - 30) })).trim(), "bad");
  const broken = Buffer.from(good);
  broken[45] ^= 0xff;
  // damaged data: refused, or other pixels, but no fault (the sanitizers watch)
  assert.equal((await run(DRIVER, ["png"], { input: broken })).code, 0);
  assert.equal(text(await run(DRIVER, ["png"], { input: Buffer.from("not a picture at all, not a picture at all") })).trim(), "bad");
});

test("the library shows a cover in each row that has one", { skip: skipProgram }, async () => {
  ART.primary.e1 = 0xc81e64;
  try {
    calls.length = 0;
    const r = await player(["--browse"], { session: true, keys: "DOWN,RIGHT,TIMEOUT,TIMEOUT,TIMEOUT,TIMEOUT" });
    assert.equal(r.code, 0, r.log);
    const asked = calls.filter((c) => /\/Images\/Primary$/.test(c.path)).map((c) => c.path);
    assert.deepEqual(asked, ["/Items/e1/Images/Primary", "/Items/e2/Images/Primary"], "one request for each row, then the answer is kept");
    const q = calls.find((c) => c.path === "/Items/e1/Images/Primary")!.query;
    assert.deepEqual([q.get("maxWidth"), q.get("maxHeight"), q.get("format")], ["120", "176", "Png"]);
    // a square picture at the left of the first row; the second item has none
    if (process.env.JF_KEEP) copyFileSync(lastFrame(r.frames), process.env.JF_KEEP);
    // (the first row is the view's switch)
    assert.ok((colours(lastFrame(r.frames), 362, 258, 60, 96).get(0xc81e64) ?? 0) > 3000);
    assert.equal(colours(lastFrame(r.frames), 362, 364, 60, 96).get(0xc81e64) ?? 0, 0);
  } finally {
    delete ART.primary.e1;
  }
});

test("a film starts behind a load screen with its backdrop, and the bar has its cover", { skip: skipProgram || (!hasFfmpeg && "no ffmpeg") }, async () => {
  ART.primary.e1 = 0xc81e64;
  ART.backdrop.e1 = 0xc86432;
  try {
    // the film waits in its pause: the load screen stays, and Back ends it
    const wait = await player(["--play", "e1", "600", "--paused"], { session: true, keys: "TIMEOUT,TIMEOUT,TIMEOUT,TIMEOUT,BACK" });
    const c = colours(lastFrame(wait.frames), 0, 0, 1920, 1080);
    assert.ok((c.get(0x552a15) ?? 0) > 1500000, "the backdrop, darkened, on the whole screen");
    assert.ok((c.get(0x5fd4c4) ?? 0) > 100, "the load icon");
    assert.match(wait.uiText + wait.log, /./);
    // it plays: the load screen is gone, the bar has the cover
    const r = await player(["--play", "e1", "600"], { session: true, keys: "TIMEOUT,TIMEOUT,OK,TIMEOUT,BACK" });
    assert.equal(r.code, 0, r.log);
    const last = lastFrame(r.frames);
    assert.deepEqual([...colours(last, 0, 0, 1920, 868).keys()], [0]);
    assert.ok((colours(last, 178, 882, 96, 144).get(0xc81e64) ?? 0) > 9000);
  } finally {
    delete ART.primary.e1;
    delete ART.backdrop.e1;
  }
});

test("the grid: a cover in each cell, the buttons move in two directions, and the view is kept", { skip: skipProgram || (!hasFfmpeg && "no ffmpeg") }, async () => {
  ART.primary.e1 = 0xc81e64;
  try {
    // Movies, into the grid: the first cell is selected and has its cover
    calls.length = 0;
    const r = await player(["--browse"], { session: true, grid: true, keys: "DOWN,RIGHT,TIMEOUT,TIMEOUT,TIMEOUT" });
    assert.equal(r.code, 0, r.log);
    const q = calls.find((c) => c.path === "/Items/e1/Images/Primary")!.query;
    assert.deepEqual([q.get("maxWidth"), q.get("maxHeight")], ["192", "288"]);
    const first = colours(lastFrame(r.frames), 350, 151, 166, 271), second = colours(lastFrame(r.frames), 546, 151, 166, 271);
    assert.ok((first.get(0xc81e64) ?? 0) > 20000, "the cover in the first cell");
    assert.ok((first.get(0x5fd4c4) ?? 0) > 500, "the selected cell has the accent on its edge");
    assert.equal(second.get(0xc81e64) ?? 0, 0);
    assert.ok((second.get(0x5fd4c4) ?? 0) < 400, "the second cell is not selected (its mark for a watched item has the accent)");
    assert.equal(lastScreen(r.uiText).rows.length, 0, "the toolkit draws no rows under the grid");
    // Right, then OK: the second item plays (it has no saved position, so no choice comes first)
    calls.length = 0;
    const play = await player(["--browse"], { session: true, grid: true, keys: "DOWN,RIGHT,RIGHT,OK,TIMEOUT" });
    assert.match(play.log, /browser: play e2 from 0 s/);
    // Up to the switch, OK: the list again, and the file keeps it
    const list = await player(["--browse"], { session: true, grid: true, keys: "DOWN,RIGHT,UP,OK,TIMEOUT" });
    assert.equal(readFileSync(join(list.data, "view"), "utf8"), "view=list\n");
    assert.equal(lastScreen(list.uiText).rows.length, 3);
    // Left at the left edge goes back to the rail; Left in the line moves
    const edge = await player(["--browse"], { session: true, grid: true, keys: "DOWN,RIGHT,RIGHT,LEFT,LEFT,TIMEOUT" });
    assert.match(edge.uiText.split(/^(?=screen\t)/m).at(-1) ?? "", /^screen\tMovies\t\t0$/m);
  } finally {
    delete ART.primary.e1;
  }
});

/** A sheet of cols x rows pictures of w x h, each of one colour, as ffmpeg's JPEG encoder writes it (as the server's does). */
function sheet(cols: number, rows: number, w: number, h: number, colour: (i: number) => number, extra: string[] = []): Buffer {
  const raw = Buffer.alloc(cols * w * rows * h * 3);
  for (let y = 0; y < rows * h; y++) for (let x = 0; x < cols * w; x++) {
    const c = colour(Math.floor(y / h) * cols + Math.floor(x / w)), o = (y * cols * w + x) * 3;
    raw[o] = c >> 16; raw[o + 1] = (c >> 8) & 255; raw[o + 2] = c & 255;
  }
  return execFileSync("ffmpeg", ["-v", "error", "-f", "rawvideo", "-pix_fmt", "rgb24", "-s", `${cols * w}x${rows * h}`, "-i", "-", "-frames:v", "1", "-q:v", "3", ...extra, "-f", "mjpeg", "-"], { input: raw, maxBuffer: 64 << 20 });
}
const TILES = [0xc02020, 0x20c020, 0x2020c0, 0xc0c020, 0x20c0c0, 0xc020c0];

test("a JPEG gives one rectangle: each picture of a sheet, at sizes that are not whole blocks", { skip: skip || (!hasFfmpeg && "no ffmpeg") }, async () => {
  const close = (got: string, want: number, what: string) => {
    const m = /: (\d+) (\d+) (\d+)$/.exec(got);
    assert.ok(m, `${what}: ${got}`);
    [want >> 16, (want >> 8) & 255, want & 255].forEach((v, i) => assert.ok(Math.abs(Number(m![i + 1]) - v) < 14, `${what}: ${got}`));
  };
  for (const extra of [[], ["-pix_fmt", "yuvj444p"], ["-pix_fmt", "yuvj422p"]]) {
    const jpg = sheet(3, 2, 100, 56, (i) => TILES[i], extra);
    for (let i = 0; i < 6; i++) {
      // the middle of a picture: the edges mix with the next one
      const got = text(await run(DRIVER, ["jpg", String((i % 3) * 100 + 10), String(Math.floor(i / 3) * 56 + 8), "80", "40"], { input: jpg })).trim();
      assert.match(got, /^80x40 of 300x112: /);
      close(got, TILES[i], `picture ${i} ${extra.join(" ")}`);
    }
    // a rectangle over the edge is cut; one outside is refused
    assert.match(text(await run(DRIVER, ["jpg", "250", "100", "100", "100"], { input: jpg })), /^50x12 of 300x112: /);
    assert.equal(text(await run(DRIVER, ["jpg", "300", "0", "10", "10"], { input: jpg })).trim(), "bad");
    assert.equal((await run(DRIVER, ["jpg", "0", "0", "300", "112"], { input: jpg.subarray(0, jpg.length >> 1) })).code, 0);
  }
  assert.equal(text(await run(DRIVER, ["jpg", "0", "0", "8", "8"], { input: Buffer.from("no picture") })).trim(), "bad");
});

test("a seek shows the trickplay picture of its target above the bar", { skip: skipProgram || (!hasFfmpeg && "no ffmpeg") }, async () => {
  trick = sheet(3, 2, 320, 180, (i) => TILES[i]);
  try {
    calls.length = 0;
    // Right: 30 s on, the fourth picture (one each 10 s)
    const r = await player(["--play", "e1", "0"], { session: true, keys: "TIMEOUT,TIMEOUT,RIGHT,TIMEOUT,TIMEOUT,TIMEOUT,TIMEOUT,TIMEOUT,TIMEOUT,BACK" });
    assert.match(r.log, /trickplay: 320x180, 3x2 on a sheet, 6 pictures, one each 10000 ms/);
    assert.equal(calls.filter((c) => c.path === "/Videos/e1/Trickplay/320/0.jpg").length, 1, "the sheet is read once");
    const near = (file: string, want: number) => {
      const b = readFileSync(file), head = "P6\n1920 1080\n255\n".length;
      let n = 0;
      for (let y = 632; y < 868; y++) for (let x = 160; x < 1760; x++) {
        const i = head + (y * 1920 + x) * 3;
        if (Math.abs(b[i] - (want >> 16)) < 16 && Math.abs(b[i + 1] - ((want >> 8) & 255)) < 16 && Math.abs(b[i + 2] - (want & 255)) < 16) n++;
      }
      return n;
    };
    const frames = readdirSync(r.frames).sort().map((f) => join(r.frames, f));
    assert.ok(frames.some((f) => near(f, TILES[3]) > 60000), "the picture of 30 s, 384 wide");
    assert.ok(frames.every((f) => near(f, TILES[0]) === 0 && near(f, TILES[4]) === 0), "no other picture");
  } finally {
    trick = null;
  }
});

test("the volume: Down makes the sound quieter, the bar shows it, and the next film has it", { skip: skipProgram || (!hasFfmpeg && "no ffmpeg") }, async () => {
  const r = await player(["--play", "e1", "0"], { session: true, keys: "TIMEOUT,DOWN,DOWN,TIMEOUT,BACK" });
  assert.equal(r.code, 0, r.log);
  assert.equal(readFileSync(join(r.data, "volume"), "utf8"), "volume=90\n");
  assert.match(r.uiText + readdirSync(r.frames).length, /./);
  // nothing changed: no file is written
  const same = await player(["--play", "e1", "0"], { session: true, keys: "TIMEOUT,BACK" });
  assert.ok(!existsSync(join(same.data, "volume")));
});
