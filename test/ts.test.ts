// SPDX-License-Identifier: AGPL-3.0-or-later
import assert from "node:assert/strict";
import { execFileSync, spawnSync } from "node:child_process";
import { writeFileSync } from "node:fs";
import { join } from "node:path";
import { before, test } from "node:test";
import { build, DRIVER, hasCc, run, text, TMP } from "./build.ts";

const skip = !hasCc && "no C compiler";
const hasFfmpeg = spawnSync("ffmpeg", ["-version"]).status === 0 && spawnSync("ffprobe", ["-version"]).status === 0;
before(() => { if (hasCc) build(); });

const PMT_PID = 0x1000, VIDEO_PID = 0x100, AUDIO_PID = 0x101;
const cc = new Map<number, number>();

/** One TS packet: the payload is padded with an adaptation field when it is short. */
function packet(pid: number, start: boolean, payload: Buffer, opts: { skipCc?: number } = {}): Buffer {
  assert.ok(payload.length <= 184);
  const n = ((cc.get(pid) ?? -1) + 1 + (opts.skipCc ?? 0)) & 15;
  cc.set(pid, n);
  const p = Buffer.alloc(188, 0xff);
  p[0] = 0x47;
  p[1] = (start ? 0x40 : 0) | (pid >> 8);
  p[2] = pid & 255;
  const stuff = 184 - payload.length;
  if (stuff === 0) {
    p[3] = 0x10 | n;
  } else {
    p[3] = 0x30 | n;
    p[4] = stuff - 1;
    if (stuff > 1) p[5] = 0;
  }
  payload.copy(p, 188 - payload.length);
  return p;
}

function section(pid: number, tableId: number, body: Buffer): Buffer {
  const len = 5 + body.length + 4;
  const head = Buffer.from([0, tableId, 0xb0 | (len >> 8), len & 255, 0, 1, 0xc1, 0, 0]);
  return packet(pid, true, Buffer.concat([head, body, Buffer.alloc(4)]));
}

const pat = () => section(0, 0x00, Buffer.from([0, 0, 0xe0, 0x10, 0, 1, 0xe0 | (PMT_PID >> 8), PMT_PID & 255]));
const pmt = (videoType = 0x1b, audioType = 0x0f) => section(PMT_PID, 0x02, Buffer.from([
  0xe0 | (VIDEO_PID >> 8), VIDEO_PID & 255, 0xf0, 0,
  0x06, 0xe0, 0x99, 0xf0, 2, 0xaa, 0xbb,                      // a private stream with a descriptor: skipped
  videoType, 0xe0 | (VIDEO_PID >> 8), VIDEO_PID & 255, 0xf0, 0,
  audioType, 0xe0 | (AUDIO_PID >> 8), AUDIO_PID & 255, 0xf0, 3, 0x0a, 1, 0,
]));

function stamp(marker: number, t: number): Buffer {
  const b = BigInt(t);
  return Buffer.from([
    Number((BigInt(marker) << 4n) | ((b >> 30n) & 7n) << 1n | 1n), Number((b >> 22n) & 255n), Number(((b >> 15n) & 127n) << 1n | 1n),
    Number((b >> 7n) & 255n), Number((b & 127n) << 1n | 1n),
  ]);
}

/** A PES packet cut into TS packets. bounded: with PES_packet_length (audio). */
function pes(pid: number, streamId: number, data: Buffer, pts: number, dts?: number, opts: { bounded?: boolean; lose?: number } = {}): Buffer[] {
  const stamps = dts === undefined ? stamp(2, pts) : Buffer.concat([stamp(3, pts), stamp(1, dts)]);
  const len = opts.bounded ? 3 + stamps.length + data.length : 0;
  const head = Buffer.from([0, 0, 1, streamId, len >> 8, len & 255, 0x80, dts === undefined ? 0x80 : 0xc0, stamps.length]);
  const all = Buffer.concat([head, stamps, data]);
  const out: Buffer[] = [];
  for (let o = 0, i = 0; o < all.length; o += 184, i++) {
    if (i === opts.lose) { cc.set(pid, ((cc.get(pid) ?? 0) + 1) & 15); continue; }      // a packet lost on the way
    out.push(packet(pid, o === 0, all.subarray(o, o + 184)));
  }
  return out;
}

const nal = (type: number, size: number, seed: number) => {
  const b = Buffer.alloc(size);
  for (let i = 0; i < size; i++) b[i] = ((i * 13 + seed) % 250) + 4;      // never a start code
  return Buffer.concat([Buffer.from([0, 0, 0, 1, type]), b]);
};
const AUD = Buffer.from([0, 0, 0, 1, 0x09, 0xf0]);
const idr = (seed: number) => Buffer.concat([AUD, nal(0x67, 20, seed), nal(0x68, 6, seed), nal(0x65, 5000, seed)]);
const slice = (seed: number) => Buffer.concat([AUD, nal(0x41, 700, seed)]);
const adts = (seed: number) => Buffer.concat([Buffer.from([0xff, 0xf1, 0x4c, 0x80, 0x2e, 0x7f, 0xfc]), nal(0, 360, seed).subarray(5)]);

function fnv(b: Buffer): string {
  let h = 2166136261;
  for (const x of b) h = Math.imul(h ^ x, 16777619) >>> 0;
  return h.toString(16).padStart(8, "0");
}

let files = 0;
async function demux(stream: Buffer, chunk = 188): Promise<{ units: string[]; stats: string }> {
  const file = join(TMP, `s${files++}.ts`);
  writeFileSync(file, stream);
  const lines = text(await run(DRIVER, ["ts", file, String(chunk)])).trim().split("\n");
  return { units: lines.slice(0, -1), stats: lines.at(-1) ?? "" };
}

function sample(): { stream: Buffer; expect: string[] } {
  cc.clear();
  const v0 = idr(1), v1 = slice(2), v2 = slice(3), a0 = adts(4), a1 = Buffer.concat([adts(5), adts(6)]);
  const stream = Buffer.concat([
    pat(), pmt(),
    ...pes(VIDEO_PID, 0xe0, v0, 126000, 123000),
    ...pes(AUDIO_PID, 0xc0, a0, 123010, undefined, { bounded: true }),
    ...pes(VIDEO_PID, 0xe0, v1, 129000, 126000),
    ...pes(AUDIO_PID, 0xc0, a1, 124930, undefined, { bounded: true }),
    pat(), pmt(),
    ...pes(VIDEO_PID, 0xe0, v2, 132000),
  ]);
  const line = (k: string, type: string, pts: number, dts: number, b: Buffer, key: number) => `${k} type=${type} pts=${pts} dts=${dts} len=${b.length} key=${key} sum=${fnv(b)}`;
  return {
    stream,
    // a bounded audio packet is complete at once; an unbounded video one when the next starts
    expect: [
      line("A", "0f", 123010, 123010, a0, 0), line("V", "1b", 126000, 123000, v0, 1),
      line("A", "0f", 124930, 124930, a1, 0), line("V", "1b", 129000, 126000, v1, 0),
      line("V", "1b", 132000, 132000, v2, 0),
    ],
  };
}

test("video and audio units with their timestamps, whole and in order", { skip }, async () => {
  const { stream, expect } = sample();
  const r = await demux(stream);
  assert.deepEqual(r.units, expect);
  assert.match(r.stats, /resyncs=0 cc=0 dropped=0 video=1b audio=0f$/);
});

test("the size of the pieces fed does not change the result", { skip }, async () => {
  const { stream, expect } = sample();
  for (const chunk of [1, 7, 187, 189, 1000, 1 << 20]) assert.deepEqual((await demux(stream, chunk)).units, expect, `chunk ${chunk}`);
});

test("a 33-bit timestamp is passed as sent", { skip }, async () => {
  cc.clear();
  const big = 2 ** 33 - 90;
  const r = await demux(Buffer.concat([pat(), pmt(), ...pes(VIDEO_PID, 0xe0, idr(1), big, big - 3000)]));
  assert.match(r.units[0], new RegExp(`^V type=1b pts=${big} dts=${big - 3000} `));
});

test("garbage before and inside the stream costs a resync, not the stream", { skip }, async () => {
  const { stream, expect } = sample();
  const junk = Buffer.from("HTTP/1.1 200 OK\r\nG: GGGG\r\n\r\n");
  const lead = await demux(Buffer.concat([junk, stream]), 100);
  assert.deepEqual(lead.units, expect);
  // bytes inserted between two packets, including a false 0x47
  const cut = 188 * 2;
  const mid = await demux(Buffer.concat([stream.subarray(0, cut), Buffer.from([1, 0x47, 2, 3]), stream.subarray(cut)]), 4096);
  assert.deepEqual(mid.units, expect);
  assert.match(mid.stats, /resyncs=1 /);
});

test("a lost packet drops only the unit it was part of", { skip }, async () => {
  cc.clear();
  const v0 = idr(1), v1 = slice(2), v2 = slice(3);
  const stream = Buffer.concat([
    pat(), pmt(),
    ...pes(VIDEO_PID, 0xe0, v0, 3000), ...pes(VIDEO_PID, 0xe0, v1, 6000, undefined, { lose: 2 }), ...pes(VIDEO_PID, 0xe0, v2, 9000),
  ]);
  const r = await demux(stream);
  assert.deepEqual(r.units.map((u) => u.split(" ")[2]), ["pts=3000", "pts=9000"]);
  assert.match(r.stats, /cc=1 dropped=1 /);
});

test("a lost first packet of a unit does not join two units", { skip }, async () => {
  cc.clear();
  const stream = Buffer.concat([
    pat(), pmt(),
    ...pes(VIDEO_PID, 0xe0, idr(1), 3000), ...pes(VIDEO_PID, 0xe0, slice(2), 6000, undefined, { lose: 0 }), ...pes(VIDEO_PID, 0xe0, slice(3), 9000),
  ]);
  const r = await demux(stream);
  assert.deepEqual(r.units.map((u) => u.split(" ")[2]), ["pts=9000"]);
  assert.match(r.stats, /cc=1 dropped=1 /);
});

test("HEVC and its keyframes", { skip }, async () => {
  cc.clear();
  const irap = Buffer.concat([Buffer.from([0, 0, 0, 1, 0x46, 1, 0x50]), nal(0x40, 30, 1), nal(0x26, 900, 2)]);      // AUD, VPS, IDR_W_RADL
  const trail = Buffer.concat([Buffer.from([0, 0, 0, 1, 0x46, 1, 0x50]), nal(0x02, 300, 3)]);
  const r = await demux(Buffer.concat([pat(), pmt(0x24), ...pes(VIDEO_PID, 0xe0, irap, 0), ...pes(VIDEO_PID, 0xe0, trail, 3000)]));
  assert.deepEqual(r.units.map((u) => u.split(" ").slice(0, 2).concat(u.split(" ")[5]).join(" ")), ["V type=24 key=1", "V type=24 key=0"]);
});

test("streams of other programs and types are ignored", { skip }, async () => {
  cc.clear();
  const r = await demux(Buffer.concat([pat(), pmt(0x02, 0x11), ...pes(VIDEO_PID, 0xe0, idr(1), 0), ...pes(0x333, 0xe0, idr(2), 0)]));
  assert.deepEqual(r.units, []);
  assert.match(r.stats, /video=00 audio=00$/);
});

test("a file from ffmpeg's muxer gives every packet ffprobe sees", { skip: skip || (!hasFfmpeg && "no ffmpeg") }, async () => {
  const file = join(TMP, "real.ts");
  execFileSync("ffmpeg", ["-v", "error", "-f", "lavfi", "-i", "testsrc2=size=640x360:rate=25", "-f", "lavfi", "-i", "sine=frequency=440:sample_rate=48000",
    "-t", "3", "-c:v", "libx264", "-preset", "ultrafast", "-bf", "2", "-g", "25", "-c:a", "aac", "-ac", "2", "-f", "mpegts", "-y", file]);
  const probe = (sel: string) => execFileSync("ffprobe", ["-v", "error", "-select_streams", sel, "-show_entries", "packet=pts,dts,size,flags", "-of", "csv=p=0", file])
    .toString().trim().split("\n").map((l) => l.split(","));
  const video = probe("v:0"), audio = probe("a:0");
  const lines = text(await run(DRIVER, ["ts", file, "4096"])).trim().split("\n");
  const stats = lines.pop() ?? "";
  const got = lines.map((l) => Object.fromEntries(l.split(" ").slice(1).map((kv) => kv.split("="))) as Record<string, string>);
  const v = got.filter((_, i) => lines[i].startsWith("V")), a = got.filter((_, i) => lines[i].startsWith("A"));
  assert.match(stats, /resyncs=0 cc=0 dropped=0 video=1b audio=0f$/);
  assert.equal(v.length, video.length);
  assert.deepEqual(v.map((u) => [u.pts, u.dts]), video.map((p) => [p[0], p[1]]));
  assert.deepEqual(v.map((u) => u.key === "1"), video.map((p) => p[3].startsWith("K")));
  assert.deepEqual(v.map((u) => Number(u.len)), video.map((p) => Number(p[2])));
  // several ADTS frames share a PES packet: the bytes must all be there, and the first timestamp
  assert.equal(a.reduce((s, u) => s + Number(u.len), 0), audio.reduce((s, p) => s + Number(p[2]), 0));
  assert.equal(a[0].pts, audio[0][0]);
  assert.ok(a.length > 5 && a.length <= audio.length);
});
