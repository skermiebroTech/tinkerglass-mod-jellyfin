// SPDX-License-Identifier: AGPL-3.0-or-later
// The H.264 header parser, the pacing and the player (with test/vout_fake.c as the decoder).
import assert from "node:assert/strict";
import { execFile, execFileSync, spawnSync } from "node:child_process";
import { existsSync, mkdirSync, readFileSync, writeFileSync } from "node:fs";
import { createServer, type Server } from "node:http";
import type { AddressInfo } from "node:net";
import { join } from "node:path";
import { after, before, test } from "node:test";
import { build, DRIVER, hasCc, hasSdk, PLAYER, run, text, TMP } from "./build.ts";

const skip = !hasCc && "no C compiler";
const hasFfmpeg = spawnSync("ffmpeg", ["-version"]).status === 0 && spawnSync("ffprobe", ["-version"]).status === 0;
const skipFf = skip || (!hasFfmpeg && "no ffmpeg");
const skipPlayer = skipFf || (!hasSdk && "no platform SDK next to the mod (run ./tg dev build)");

function encode(name: string, size: string, extra: string[] = [], seconds = 1): string {
  const file = join(TMP, name);
  execFileSync("ffmpeg", ["-v", "error", "-f", "lavfi", "-i", `testsrc2=size=${size}:rate=25`, "-t", String(seconds), "-c:v", "libx264", "-preset", "ultrafast",
    "-g", "25", ...extra, "-f", "mpegts", "-y", file]);
  return file;
}

let server: Server;
let base = "";
let clip = "", soundClip = "";
const routes = new Map<string, (res: import("node:http").ServerResponse) => void>();

before(async () => {
  if (!hasCc) return;
  build();
  if (!hasFfmpeg) return;
  clip = encode("clip.ts", "320x180", ["-bf", "2"], 2);
  const data = readFileSync(clip);
  routes.set("/clip.ts", (res) => { res.writeHead(200, { "Content-Type": "video/mp2t" }); res.end(data); });
  // from the middle of the first group of pictures, at a packet boundary
  routes.set("/late.ts", (res) => { res.writeHead(200); res.end(data.subarray(188 * 60)); });
  // faster than real time at first, then a stall: as a transcoding server sends
  routes.set("/slow.ts", (res) => {
    res.writeHead(200);
    res.write(data.subarray(0, data.length >> 1));
    setTimeout(() => res.end(data.subarray(data.length >> 1)), 300);
  });
  routes.set("/endless.ts", (res) => {
    res.writeHead(200);
    const timer = setInterval(() => res.write(data), 500);
    res.write(data);
    res.on("close", () => clearInterval(timer));
  });
  // the same picture with a tone: 94 AAC frames at 48 kHz stereo
  const sound = join(TMP, "sound.ts");
  execFileSync("ffmpeg", ["-v", "error", "-f", "lavfi", "-i", "testsrc2=size=320x180:rate=25", "-f", "lavfi", "-i", "sine=frequency=440:sample_rate=48000", "-t", "2", "-c:v", "libx264",
    "-preset", "ultrafast", "-g", "25", "-bf", "2", "-c:a", "aac", "-ac", "2", "-f", "mpegts", "-y", sound]);
  soundClip = sound;
  const soundData = readFileSync(sound);
  routes.set("/sound.ts", (res) => { res.writeHead(200); res.end(soundData); });
  routes.set("/text", (res) => { res.writeHead(200, { "Content-Type": "text/html" }); res.end("<html>not a stream</html>".repeat(100)); });
  server = createServer((req, res) => {
    const route = routes.get(req.url ?? "");
    if (route) route(res);
    else { res.writeHead(404); res.end("no"); }
  });
  await new Promise<void>((done) => server.listen(0, "127.0.0.1", done));
  base = `http://127.0.0.1:${(server.address() as AddressInfo).port}`;
});
after(() => { server?.closeAllConnections(); server?.close(); });

test("the picture size comes from the stream's header, cropping included", { skip: skipFf }, async () => {
  const sps = async (file: string) => text(await run(DRIVER, ["sps", file])).trim();
  // 1080 and 180 are not multiples of 16: the coded picture is larger and cropped
  assert.match(await sps(encode("a.ts", "1920x1080")), /^sps=1 1920x1080 profile=\d+ level=\d+ refs=\d+ interlaced=0$/);
  assert.match(await sps(clip), /^sps=1 320x180 /);
  assert.match(await sps(encode("b.ts", "854x480", ["-profile:v", "baseline"])), /^sps=1 854x480 profile=66 /);
  assert.match(await sps(encode("c.ts", "1280x536", ["-profile:v", "high", "-preset", "medium", "-bf", "3"])), /^sps=1 1280x536 profile=100 .* refs=[1-9]\d* /);
  assert.match(await sps(encode("d.ts", "640x360", ["-pix_fmt", "yuv444p", "-profile:v", "high444"])), /^sps=1 640x360 profile=244 /);
});

test("a damaged or absent header is reported, not guessed", { skip }, async () => {
  const sps = async (bytes: number[]) => text(await run(DRIVER, ["sps", "-"], { input: Buffer.from(bytes) })).trim();
  assert.match(await sps([0, 0, 0, 1, 0x65, 1, 2, 3, 4, 5]), /^sps=0 /);
  assert.match(await sps([0, 0, 1, 0x67, 66]), /^sps=-1 /);
  assert.match(await sps([0, 0, 1, 0x67, 100, 0, 30, 0xff, 0xff, 0xff, 0xff]), /^sps=-1 /);
  assert.match(await sps([0, 0, 0, 1, 0x67, 66, 0, 30, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0]), /^sps=-1 /);
  assert.match(await sps([]), /^sps=0 /);
});

test("units are due at the rate of their timestamps", { skip }, async () => {
  const pace = async (...steps: string[]) => text(await run(DRIVER, ["pace", ...steps])).trim();
  assert.equal(await pace("0@1000", "3000@1000", "6000@40000"), "0 33333 27667 pos=66666 restarts=0");
  // the same unit asked again later: the rest of its wait
  assert.equal(await pace("0@0", "3600@0", "3600@15000", "3600@40000"), "0 40000 25000 0 pos=40000 restarts=0");
  // timestamps wrap at 33 bits
  assert.equal(await pace(`${2 ** 33 - 1500}@0`, "1500@0"), "0 33333 pos=33333 restarts=0");
  // a jump forward or back: due now, the stream time does not jump
  assert.equal(await pace("0@0", "900000@100", "903000@100"), "0 0 33333 pos=33333 restarts=1");
  assert.equal(await pace("900000@0", "0@100", "3000@100"), "0 0 33333 pos=33333 restarts=1");
  // the data came late: no fast-forward to catch up
  assert.equal(await pace("0@0", "3000@1000000", "6000@1000000"), "0 0 33334 pos=66666 restarts=1");
  // with a lead the first unit waits, and so does the first one after a stall
  const lead = async (...steps: string[]) => text(await run(DRIVER, ["pace", ...steps], { env: { T_LEAD: "1000000" } })).trim();
  assert.equal(await lead("0@0", "0@400000", "3000@1000000", "6000@3000000", "9000@3000000"), "1000000 600000 33333 1000000 1033333 pos=100000 restarts=1");
  // the clock time of another timestamp: a picture shown three picture times after its unit
  assert.equal(await pace("0@1000", "3000@1000", "p12000", "p3000", "p0"), "0 33333 t=134333 t=34333 t=1000 pos=33333 restarts=0");
  // fitted to the screen: a 23.976 Hz picture lasts 4 refreshes of a 100.079 Hz panel, the stream time stays the stream's
  const fit = async (fitTo: string, ...steps: string[]) => text(await run(DRIVER, ["pace", ...steps], { env: { T_FIT: fitTo } })).trim();
  assert.equal(await fit("3754,100.079187", "0@0", "3754@0", "7508@0", "37540@0"), "0 speed=1.0436 39968 79937 399684 pos=417111 restarts=0");
  assert.equal(await fit("3600,50", "0@0", "3600@0", "7200@0"), "0 speed=1.0000 40000 80000 pos=80000 restarts=0");
  assert.equal(await fit("3750,100", "0@0", "3750@0"), "0 speed=1.0417 40000 pos=41666 restarts=0");
  // 30 pictures per second do not fit 100 Hz within 5 %: the speed stays
  assert.equal(await fit("3000,100.079187", "0@0", "3000@0", "6000@0"), "0 speed=1.0000 33333 66667 pos=66666 restarts=0");
  assert.equal(await fit("3000,0", "0@0", "3000@0"), "0 speed=1.0000 33333 pos=33333 restarts=0");
  // a little late: the next units close the gap
  assert.equal(await pace("0@0", "3000@100000", "6000@100000"), "0 0 0 pos=66666 restarts=0");
});

let runs = 0;
interface Played { code: number; log: string[]; status: string; journal: string; leaseLeft: boolean; sound: string[] }
function play(path: string, opts: { hidden?: boolean; env?: Record<string, string>; args?: string[]; killAfterMs?: number; signalAfterMs?: number; signalsAfterMs?: number[]; speaker?: boolean } = {}): Promise<Played> {
  const dir = join(TMP, `play${runs++}`), root = join(dir, "run"), runDir = join(root, "skermiebrotech_jellyfin"), data = join(dir, "data");
  mkdirSync(join(root, "display"), { recursive: true });
  mkdirSync(data, { recursive: true });
  // what core.display does when the lease is taken
  if (opts.hidden !== false) writeFileSync(join(root, "display", "gui_hidden"), "alpha=0\n");
  const log = join(dir, "vout.log"), soundLog = join(dir, "aout.log");
  // a speaker is set: test/aout_fake.c stands in for the Bluetooth link
  if (opts.speaker) writeFileSync(join(dir, "conf"), "speaker=00:11:22:33:44:55\n");
  const env = { ...process.env, TG_RUN_ROOT: root, TG_RUN_DIR: runDir, TG_DATA_DIR: data, TG_CONFIG_FILE: join(dir, "conf"), VOUT_LOG: log, AOUT_LOG: soundLog, JF_LEAD_MS: "0", JF_DECODE_MS: "60", ...opts.env };
  const read = (f: string) => { try { return readFileSync(f, "utf8"); } catch { return ""; } };
  return new Promise((done) => {
    const child = execFile(PLAYER, ["--play-url", `${base}${path}`, ...(opts.args ?? [])], { env }, (err) => {
      done({
        code: err ? (typeof err.code === "number" ? err.code : -1) : 0, log: read(log).trim().split("\n").filter(Boolean), status: read(join(runDir, "status")),
        journal: read(join(runDir, "jellyfin.log")), leaseLeft: existsSync(join(root, "display", "gui_hide")), sound: read(soundLog).trim().split("\n").filter(Boolean),
      });
    });
    if (opts.killAfterMs) setTimeout(() => child.kill("SIGTERM"), opts.killAfterMs);
    if (opts.signalAfterMs) setTimeout(() => child.kill("SIGUSR1"), opts.signalAfterMs);
    for (const ms of opts.signalsAfterMs ?? []) setTimeout(() => child.kill("SIGUSR1"), ms);
  });
}
const at = (line: string) => Number(/at=([\d.]+)/.exec(line)?.[1]);

test("a stream plays to its end at its own speed", { skip: skipPlayer }, async () => {
  const probe = execFileSync("ffprobe", ["-v", "error", "-select_streams", "v:0", "-show_entries", "packet=pts,size", "-of", "csv=p=0", clip]).toString().trim().split("\n").map((l) => l.split(",").map(Number));
  const r = await play("/clip.ts");
  assert.equal(r.code, 0, r.journal);
  assert.match(r.log[0], /^open hevc=0 320x180 frames=\d+ reorder=1$/);
  const units = r.log.slice(1);
  assert.equal(units.length, 50);
  // every unit whole and in stream order, with its presentation time in µs
  assert.deepEqual(units.map((u) => [Number(/pts=(\d+)/.exec(u)?.[1]), Number(/len=(\d+)/.exec(u)?.[1])]), probe.map(([pts, size]) => [Math.floor(pts * 100 / 9), size]));
  // 50 pictures at 25 per second: 1.96 s from the first to the last
  const took = at(units[49]) - at(units[0]);
  assert.ok(took > 1800 && took < 2400, `took ${took} ms`);
  assert.match(r.status, /^tone=grey\nvalue=Finished\n/m);
  assert.match(r.journal, /end of the stream: 320x180, 50 units, 50 to the decoder, 0 dropped, 50 shown \(0 out of order\), 1\.9 s, 0 timing restarts/);
  assert.equal(r.leaseLeft, false);
  assert.match((await play("/clip.ts", { args: ["--no-reorder"] })).log[0], /reorder=0$/);
});

test("data that comes in bursts does not change the speed", { skip: skipPlayer }, async () => {
  const r = await play("/slow.ts");
  const units = r.log.slice(1);
  assert.equal(units.length, 50);
  const took = at(units[49]) - at(units[0]);
  assert.ok(took > 1800 && took < 2400, `took ${took} ms`);
  assert.match(r.journal, / 0 timing restarts/);
  // with a start buffer the first picture waits; the speed is the same
  const led = await play("/clip.ts", { env: { JF_LEAD_MS: "400" } });
  const u = led.log.slice(1);
  assert.equal(u.length, 50);
  assert.ok(at(u[49]) - at(u[0]) > 1800 && at(u[49]) - at(u[0]) < 2400);
  assert.match(led.journal, /lead 400 ms/);
});

test("each picture has its own time on the screen, fitted to the refresh rate", { skip: skipPlayer }, async () => {
  const show = (r: Played) => r.log.slice(1).map((u) => ({ pts: Number(/pts=(\d+)/.exec(u)?.[1]), at: at(u), show: Number(/show=([\d.]+)/.exec(u)?.[1]) }));
  const steps = (units: { pts: number; show: number }[]) => [...units].sort((a, b) => a.pts - b.pts).slice(1).map((u, i, all) => u.show - (i ? all[i - 1].show : NaN)).slice(1);
  // the clip has B-frames: in the order of presentation the pictures are one picture time apart
  const plain = show(await play("/clip.ts"));
  for (const d of steps(plain)) assert.ok(Math.abs(d - 40) < 0.11, `step ${d}`);
  // never before the unit reached the decoder
  for (const u of plain) assert.ok(u.show >= u.at + 30, `shown ${u.show - u.at} ms after its unit`);
  // 25 pictures per second on a 96 Hz screen: 4 refreshes each, 41.67 ms
  const fitted = await play("/clip.ts", { env: { VOUT_HZ: "96" } });
  for (const d of steps(show(fitted))) assert.ok(Math.abs(d - 1000 / 24) < 0.11, `step ${d}`);
  assert.match(fitted.journal, /speed 0\.9600 for a screen of 96\.000 Hz;/);
  // the position reported is the stream's, not the clock's
  assert.match(fitted.journal, / 1\.9 s, 0 timing restarts/);
});

test("a stream joined in the middle starts at the next keyframe", { skip: skipPlayer }, async () => {
  const r = await play("/late.ts");
  assert.equal(r.code, 0, r.journal);
  assert.match(r.log[0], /^open hevc=0 320x180 /);
  assert.equal(r.log.length - 1, 25);
  assert.match(r.journal, /25 to the decoder, [1-9]\d* dropped/);
});

test("a stream that starts paused plays from the play signal, at its own speed", { skip: skipPlayer }, async () => {
  const started = Date.now();
  const r = await play("/clip.ts", { args: ["--paused"], signalAfterMs: 600 });
  assert.equal(r.code, 0, r.journal);
  const units = r.log.slice(1);
  assert.equal(units.length, 50);
  assert.ok(Date.now() - started > 2400, "the pause is part of the run time");
  const took = at(units[49]) - at(units[0]);
  assert.ok(took > 1800 && took < 2400, `took ${took} ms`);
});

test("the stop signal ends the stream and gives the screen back", { skip: skipPlayer }, async () => {
  const started = Date.now();
  const r = await play("/endless.ts", { killAfterMs: 700 });
  assert.equal(r.code, 0, r.journal);
  assert.ok(Date.now() - started < 3000);
  assert.match(r.status, /^value=Stopped$/m);
  assert.match(r.journal, /\d+ stopped: 320x180/);
  assert.equal(r.leaseLeft, false);
});

test("failures are reported and the screen is given back", { skip: skipPlayer }, async () => {
  const missing = await play("/nothing");
  assert.equal(missing.code, 1);
  assert.match(missing.status, /^tone=red\nvalue=Playback failed\ndetail=The server answered with status 404$/m);
  assert.deepEqual([missing.log.length, missing.leaseLeft], [0, false]);

  const text = await play("/text");
  assert.match(text.status, /^detail=the stream has no video that can be played$/m);

  const busy = await play("/clip.ts", { env: { VOUT_FAIL: "1" } });
  assert.equal(busy.code, 1);
  assert.match(busy.status, /^detail=the decoder or the screen is in use$/m);
  assert.equal(busy.leaseLeft, false);

  // core.display does not answer: no decoder is opened, no request is made
  const noUi = await play("/clip.ts", { hidden: false });
  assert.equal(noUi.code, 1);
  assert.match(noUi.status, /^value=Screen busy$/m);
  assert.deepEqual([noUi.log.length, noUi.leaseLeft], [0, false]);
});

// --- sound (test/acodec_fake.c and test/aout_fake.c stand in for the codecs and the Bluetooth link) ---

interface Packet { at: number; time: number; frames: number; v: number }
const packets = (r: Played): Packet[] => r.sound.filter((l) => l.startsWith("packet ")).map((l) => {
  const n = (k: string) => Number(new RegExp(`${k}=(-?[\\d.]+)`).exec(l)?.[1]);
  return { at: n("at"), time: n("time"), frames: n("frames"), v: n("v") };
});
/** For each packet: how far its send time is from the time that the pictures ask for, in ms.
 * The fake decoder numbers the AAC frames, so the first packet of a run tells which frame it starts with. */
function syncErrors(r: Played, scale: number, delayMs: number, outRate = 48000): number[] {
  const frames = execFileSync("ffprobe", ["-v", "error", "-select_streams", "a:0", "-show_entries", "packet=pts", "-of", "csv=p=0", soundClip]).toString().trim().split("\n").map((l) => parseInt(l, 10));
  const pictures = r.log.slice(1).map((u) => ({ at: at(u), pts: Number(/pts=(\d+)/.exec(u)?.[1]), show: Number(/show=([\d.]+)/.exec(u)?.[1]) }));
  const all = packets(r), errors: number[] = [];
  let first = all[0];
  for (const [i, p] of all.entries()) {
    // after a pause the timing starts anew, with another first frame
    if (i && p.at - all[i - 1].at > 60) first = p;
    // a pause moves the clock: the picture nearest in time has the clock of the packet
    const picture = pictures.reduce((best, u) => Math.abs(u.at - p.at) < Math.abs(best.at - p.at) ? u : best);
    // the fake encoder shows the first sample of the packet's last frame: half a packet in, still in the AAC frame the run starts with
    if (!(first.v >= 1 && first.v <= frames.length)) throw new Error(`packet ${i} of ${all.length}: frame ${first.v} of ${frames.length}; ${r.sound.slice(0, 4).join(" | ")} ... ${r.sound.slice(i - 1, i + 3).join(" | ")}`);
    const heard = picture.show + (frames[first.v - 1] * 100 / 9 - picture.pts) / 1000 * scale;
    errors.push(p.at - (heard - delayMs + (p.time - first.time) * 1000 / outRate));
  }
  return errors;
}
const worst = (errors: number[]) => Math.max(...errors.map(Math.abs));

test("the sound goes out in step with the pictures", { skip: skipPlayer }, async () => {
  const r = await play("/sound.ts", { speaker: true, env: { AOUT_DELAY_MS: "100" } });
  assert.equal(r.code, 0, r.journal);
  assert.equal(r.sound[0], "open 00:11:22:33:44:55 rate=48000");
  assert.equal(r.sound.at(-1), "close");
  assert.equal(r.log.length, 51);
  const all = packets(r);
  // 2 s of sound, less what was over before the timing started: packets of 5 SBC frames, 640 samples
  assert.ok(all.length > 120 && all.length <= 153, `${all.length} packets`);
  for (const [i, p] of all.entries()) {
    assert.equal(p.frames, 5);
    if (i) assert.equal(p.time - all[i - 1].time, 640);
  }
  // each AAC frame is in the stream once: the frame number rises by 640/1024 for each packet
  assert.ok(Math.abs((all.at(-1)!.v - all[0].v) - (all.length - 1) * 640 / 1024) <= 1, `frames ${all[0].v} to ${all.at(-1)!.v}`);
  // a packet goes out 100 ms (the speaker's delay) before its sound is due
  const errors = syncErrors(r, 1, 100);
  assert.ok(worst(errors) < 30, `worst ${worst(errors)} ms`);
  assert.match(r.journal, /sound: 48000 Hz, 2 channels to SBC 48000 Hz, bit pool 51; delay 100 ms \(reported by the speaker\); 9\d frames, 0 not decoded, \d+ after their time, 1 timing starts; 1\d\d packets, 0 not sent/);
  assert.match(r.status, /^value=Finished$/m);
});

test("the sound follows the speed that fits the screen, and the speaker's rate", { skip: skipPlayer }, async () => {
  // 25 pictures per second on a 96 Hz screen: 4 % slower, so 4.17 % more samples
  const slow = await play("/sound.ts", { speaker: true, env: { VOUT_HZ: "96" } });
  const perFrame = (r: Played) => { const all = packets(r); return (all.at(-1)!.time - all[0].time) / (all.at(-1)!.v - all[0].v); };
  assert.match(slow.journal, /speed 0\.9600 for a screen of 96\.000 Hz/);
  assert.ok(Math.abs(perFrame(slow) / (1024 * 25 / 24) - 1) < 0.03, `${perFrame(slow)} samples for each frame`);
  // without a report the default delay of the contract applies
  assert.match(slow.journal, /delay 150 ms \(the default\)/);
  assert.ok(worst(syncErrors(slow, 25 / 24, 150)) < 30, `worst ${worst(syncErrors(slow, 25 / 24, 150))} ms`);
  // a speaker that takes 44.1 kHz only
  const cd = await play("/sound.ts", { speaker: true, env: { AOUT_RATE: "44100", AOUT_DELAY_MS: "100" } });
  assert.match(cd.journal, /sound: 48000 Hz, 2 channels to SBC 44100 Hz/);
  assert.ok(Math.abs(perFrame(cd) / (1024 * 44100 / 48000) - 1) < 0.03, `${perFrame(cd)} samples for each frame`);
  assert.ok(worst(syncErrors(cd, 1, 100, 44100)) < 30);
});

test("a pause stops the sound, and it starts again in step", { skip: skipPlayer }, async () => {
  const r = await play("/sound.ts", { speaker: true, env: { AOUT_DELAY_MS: "100" }, signalsAfterMs: [700, 1500] });
  assert.equal(r.code, 0, r.journal);
  const all = packets(r);
  const gaps = all.slice(1).map((p, i) => p.at - all[i].at);
  const longest = Math.max(...gaps);
  assert.ok(longest > 600 && longest < 1000, `longest gap ${longest} ms`);
  assert.equal(gaps.filter((g) => g > 60).length, 1);
  assert.match(r.journal, / 2 timing starts; /);
  const errs = syncErrors(r, 1, 100);
  assert.ok(worst(errs) < 30, `worst ${worst(errs)} ms: ${errs.map((e, i) => Math.abs(e) > 30 ? `${i}:${Math.round(e)}@${Math.round(all[i].at - all[0].at)}(v${all[i].v})` : "").filter(Boolean).join(" ")}; pictures ${r.log.slice(1).map((u) => Math.round(at(u) - all[0].at)).join(",")}; gap after packet ${gaps.findIndex((g) => g > 60)}`);
  // nearly all of the sound was sent: the pause lost less than 150 ms of it
  assert.ok(all.length > 110, `${all.length} packets`);
});

test("the speaker's buttons pause and play, and the speaker hears of the state", { skip: skipPlayer }, async () => {
  // 2: pause, 1: play (AVRCP_KEY_)
  const r = await play("/sound.ts", { speaker: true, env: { AOUT_DELAY_MS: "100", AOUT_KEYS: "700:2,1500:1" } });
  assert.equal(r.code, 0, r.journal);
  assert.match(r.journal, /media button: pause[^]*media button: play/);
  const all = packets(r);
  const gaps = all.slice(1).map((p, i) => p.at - all[i].at);
  const longest = Math.max(...gaps);
  assert.ok(longest > 600 && longest < 1000, `longest gap ${longest} ms`);
  assert.ok(all.length > 110, `${all.length} packets`);
  assert.deepEqual(r.sound.filter((l) => l.startsWith("state")).map((l) => l.replace(/ at=\S+/, "")),
    ["state playing=1 title=", "state playing=0 title=", "state playing=1 title="]);
});

test("a volume from the speaker is taken, and logged", { skip: skipPlayer }, async () => {
  // 0x100 + 40: the speaker set 40 %
  const r = await play("/sound.ts", { speaker: true, env: { AOUT_DELAY_MS: "100", AOUT_KEYS: "600:296" } });
  assert.equal(r.code, 0, r.journal);
  assert.match(r.journal, /the speaker set the volume: 40 %/);
  assert.deepEqual(r.sound.filter((l) => l.startsWith("volume")), ["volume 100", "volume 40"]);
});

test("without a link to the speaker, or when it goes, the pictures play on", { skip: skipPlayer }, async () => {
  const none = await play("/sound.ts", { speaker: true, env: { AOUT_FAIL: "1" } });
  assert.equal(none.code, 0, none.journal);
  assert.equal(none.log.length, 51);
  assert.match(none.journal, /no sound: no Bluetooth link to the speaker: test/);
  assert.match(none.journal, /end of the stream: 320x180, 50 units, 50 to the decoder/);
  const gone = await play("/sound.ts", { speaker: true, env: { AOUT_LOSE_AFTER: "20" } });
  assert.equal(gone.code, 0, gone.journal);
  assert.equal(gone.log.length, 51);
  assert.equal(packets(gone).length, 20);
  assert.match(gone.journal, /no sound: the speaker ended the stream or the link is gone/);
  // no speaker is set: nothing is opened, the sound of the stream is not kept
  const off = await play("/sound.ts");
  assert.equal(off.code, 0, off.journal);
  assert.deepEqual(off.sound, []);
  assert.doesNotMatch(off.journal, /sound:/);
});
