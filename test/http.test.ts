// SPDX-License-Identifier: AGPL-3.0-or-later
import assert from "node:assert/strict";
import { createHash } from "node:crypto";
import { createServer as createHttp, type IncomingMessage, type ServerResponse } from "node:http";
import { createServer as createTcp, type AddressInfo, type Server, type Socket } from "node:net";
import { after, before, test } from "node:test";
import { build, DRIVER, hasCc, run } from "./build.ts";

const skip = !hasCc && "no C compiler";
const servers: Server[] = [];
const sockets = new Set<Socket>();
let base = "";
let rawPort = 0;
let seen: { method?: string; url?: string; headers: IncomingMessage["headers"]; body: string } = { headers: {}, body: "" };

const BIG = Buffer.alloc(1_500_000);
for (let i = 0; i < BIG.length; i++) BIG[i] = (i * 31 + (i >> 8)) & 255;
const md5 = (b: Buffer) => createHash("md5").update(b).digest("hex");

function listen(server: Server): Promise<number> {
  servers.push(server);
  server.on("connection", (s: Socket) => { sockets.add(s); s.on("close", () => sockets.delete(s)); });
  return new Promise((done) => server.listen(0, "127.0.0.1", () => done((server.address() as AddressInfo).port)));
}

function handle(req: IncomingMessage, res: ServerResponse): void {
  let body = "";
  req.on("data", (d: Buffer) => { body += d.toString(); });
  req.on("end", () => {
    seen = { method: req.method, url: req.url, headers: req.headers, body };
    if (req.url === "/length") {
      res.writeHead(200, { "Content-Type": "application/json; charset=utf-8", "Content-Length": 13 });
      res.end('{"ok": true }\n'.slice(0, 13));
    } else if (req.url === "/chunked") {
      res.writeHead(200, { "Content-Type": "text/plain" });
      res.write("first,");
      setTimeout(() => { res.write("second,"); res.end("third"); }, 30);
    } else if (req.url === "/big") {
      res.writeHead(200, { "Content-Type": "video/mp2t" });       // chunked, in uneven pieces
      for (let o = 0, n = 1; o < BIG.length; o += n, n = (n * 7) % 65521 + 1) res.write(BIG.subarray(o, o + n));
      res.end();
    } else if (req.url === "/empty") {
      res.writeHead(204);
      res.end();
    } else if (req.url === "/missing") {
      res.writeHead(404, { "Content-Type": "text/plain", "Content-Length": 9 });
      res.end("not here\n");
    } else {
      res.writeHead(200, { "Content-Length": Buffer.byteLength(body) });
      res.end(body);
    }
  });
}

/** Answers that node's HTTP server cannot produce: raw bytes on a TCP socket. */
function raw(socket: Socket): void {
  socket.once("data", (d: Buffer) => {
    const path = d.toString().split(" ")[1];
    if (path === "/close") socket.end("HTTP/1.0 200 OK\r\nContent-Type: text/plain\r\n\r\nuntil the close");
    else if (path === "/short") socket.end("HTTP/1.1 200 OK\r\nContent-Length: 100\r\n\r\nonly this");
    else if (path === "/garbage") socket.end("SSH-2.0-OpenSSH_9.6\r\n\r\n");
    else if (path === "/split") {
      // the head and a chunk size arrive in pieces
      const parts = ["HTTP/1.1 200 OK\r\nTransfer-Enc", "oding: chunked\r\n\r", "\n5\r", "\nhello\r\n", "0\r\n\r\n"];
      const next = () => { const p = parts.shift(); if (p) { socket.write(p); setTimeout(next, 15); } else socket.end(); };
      next();
    } else if (path === "/badchunk") socket.end("HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\nzz\r\nhello\r\n0\r\n\r\n");
    // "/silent": no answer at all
  });
}

before(async () => {
  if (!hasCc) return;
  build();
  base = `http://127.0.0.1:${await listen(createHttp(handle))}`;
  rawPort = await listen(createTcp(raw));
});
after(() => {
  for (const s of sockets) s.destroy();
  for (const s of servers) s.close();
});

const http = async (url: string, method = "", body = "", headers = "", env: Record<string, string> = {}) => {
  const r = await run(DRIVER, ["http", url, method, body, headers], { env });
  const m = /err=(-?\d+) status=(\d+) length=(-?\d+) type=(.*) bytes=(\d+)/.exec(r.stderr);
  assert.ok(m, r.stderr);
  return { err: Number(m[1]), status: Number(m[2]), length: Number(m[3]), type: m[4], bytes: Number(m[5]), body: r.stdout };
};

test("a body with Content-Length", { skip }, async () => {
  const r = await http(`${base}/length`);
  assert.deepEqual({ err: r.err, status: r.status, length: r.length, type: r.type }, { err: 0, status: 200, length: 13, type: "application/json; charset=utf-8" });
  assert.equal(r.body.toString(), '{"ok": true }');
  assert.equal(seen.method, "GET");
  assert.equal(seen.headers.connection, "close");
  assert.match(String(seen.headers.host), /^127\.0\.0\.1:\d+$/);
});

test("a chunked body, also in pieces and large", { skip }, async () => {
  const r = await http(`${base}/chunked`);
  assert.deepEqual([r.err, r.status, r.length, r.body.toString()], [0, 200, -1, "first,second,third"]);
  const big = await http(`${base}/big`);
  assert.deepEqual([big.err, big.bytes, md5(big.body)], [0, BIG.length, md5(BIG)]);
  const split = await http(`http://127.0.0.1:${rawPort}/split`);
  assert.deepEqual([split.err, split.body.toString()], [0, "hello"]);
});

test("a body that ends with the connection", { skip }, async () => {
  const r = await http(`http://127.0.0.1:${rawPort}/close`);
  assert.deepEqual([r.err, r.status, r.type, r.body.toString()], [0, 200, "text/plain", "until the close"]);
});

test("statuses without a body and error statuses are answers, not failures", { skip }, async () => {
  const empty = await http(`${base}/empty`);
  assert.deepEqual([empty.err, empty.status, empty.bytes], [0, 204, 0]);
  const missing = await http(`${base}/missing`);
  assert.deepEqual([missing.err, missing.status, missing.body.toString()], [0, 404, "not here\n"]);
});

test("POST sends the body, its length and extra headers", { skip }, async () => {
  const r = await http(`${base}/echo?x=1&y=2`, "", '{"Secret":"abc"}', "Authorization: MediaBrowser Token=\"t\"\r\nContent-Type: application/json\r\n");
  assert.deepEqual([r.err, r.status, r.body.toString()], [0, 200, '{"Secret":"abc"}']);
  assert.equal(seen.method, "POST");
  assert.equal(seen.url, "/echo?x=1&y=2");
  assert.equal(seen.headers["content-length"], "16");
  assert.equal(seen.headers.authorization, 'MediaBrowser Token="t"');
  assert.equal(seen.headers["content-type"], "application/json");
  const bare = await http(`${base}/echo`, "POST");
  assert.deepEqual([bare.err, bare.status], [0, 200]);
  assert.equal(seen.headers["content-length"], "0");
});

test("failures have their own codes", { skip }, async () => {
  assert.equal((await http("https://127.0.0.1/")).err, -2);
  assert.equal((await http("ftp://127.0.0.1/")).err, -1);
  assert.equal((await http("http://127.0.0.1:99999/")).err, -1);
  assert.equal((await http("http://:80/")).err, -1);
  // port 1: nothing listens there
  assert.equal((await http("http://127.0.0.1:1/")).err, -4);
  assert.equal((await http(`http://127.0.0.1:${rawPort}/short`)).err, -6);
  assert.equal((await http(`http://127.0.0.1:${rawPort}/garbage`)).err, -7);
  assert.equal((await http(`http://127.0.0.1:${rawPort}/badchunk`)).err, -7);
});

test("a server that stays silent ends in a timeout", { skip }, async () => {
  const started = Date.now();
  const r = await http(`http://127.0.0.1:${rawPort}/silent`, "", "", "", { T_TIMEOUT: "400" });
  assert.equal(r.err, -5);
  assert.ok(Date.now() - started < 3000);
});
