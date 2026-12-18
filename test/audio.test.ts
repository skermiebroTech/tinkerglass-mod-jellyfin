// SPDX-License-Identifier: AGPL-3.0-or-later
// The parts of the sound path that need no hardware: ADTS framing, rate conversion, A2DP messages.
import assert from "node:assert/strict";
import { execFileSync, spawnSync } from "node:child_process";
import { before, test } from "node:test";
import { build, DRIVER, hasCc, run, text } from "./build.ts";

const skip = !hasCc && "no C compiler";
const hasFfmpeg = spawnSync("ffmpeg", ["-version"]).status === 0;
before(() => { if (hasCc) build(); });

const drive = async (args: string[], input?: Buffer) => text(await run(DRIVER, args, { input })).trim();
// AAC LC, 48 kHz, 2 channels, no CRC, 10 bytes
const frame = (payload = [1, 2, 3]) => Buffer.from([0xff, 0xf1, 0x4c, 0x80, (7 + payload.length) >> 3, ((7 + payload.length) & 7) << 5 | 0x1f, 0xfc, ...payload]);

test("ADTS frames are found one after the other", { skip }, async () => {
  assert.equal(await drive(["adts"], Buffer.concat([frame(), frame([9, 9, 9, 9, 9])])), "frame len=10 rate=48000 channels=2 samples=1024\nframe len=12 rate=48000 channels=2 samples=1024\nend=0 rest=0");
  // a frame that is not whole yet, and bytes that are no frame
  assert.equal(await drive(["adts"], Buffer.concat([frame(), frame().subarray(0, 9)])), "frame len=10 rate=48000 channels=2 samples=1024\nend=0 rest=9");
  assert.equal(await drive(["adts"], Buffer.concat([frame(), Buffer.from("garbage!!")])), "frame len=10 rate=48000 channels=2 samples=1024\nend=-1 rest=9");
  // a length shorter than the header, and a sampling rate that does not exist
  assert.equal(await drive(["adts"], Buffer.from([0xff, 0xf1, 0x4c, 0x80, 0, 0x7f, 0xfc, 0, 0])), "end=-1 rest=9");
  assert.equal(await drive(["adts"], Buffer.from([0xff, 0xf1, 0x7c, 0x80, 1, 0x5f, 0xfc, 0, 0, 0])), "end=-1 rest=10");
  // 44.1 kHz mono with a CRC: the header is 9 bytes
  assert.equal(await drive(["adts"], Buffer.from([0xff, 0xf0, 0x50, 0x40, 1, 0x7f, 0xfc, 0, 0, 1, 2])), "frame len=11 rate=44100 channels=1 samples=1024\nend=0 rest=0");
});

test("ADTS from a real encoder is taken whole", { skip: skip || (!hasFfmpeg && "no ffmpeg") }, async () => {
  const aac = execFileSync("ffmpeg", ["-v", "error", "-f", "lavfi", "-i", "sine=frequency=440:sample_rate=44100", "-t", "0.5", "-ac", "2", "-c:a", "aac", "-f", "adts", "-"], { maxBuffer: 1 << 24 });
  const lines = (await drive(["adts"], aac)).split("\n");
  assert.equal(lines.at(-1), "end=0 rest=0");
  assert.ok(lines.length > 20, `${lines.length} lines`);
  for (const l of lines.slice(0, -1)) assert.match(l, /^frame len=\d+ rate=44100 channels=2 samples=1024$/);
});

test("the rate converter keeps the pitch and has no steps between pieces", { skip }, async () => {
  const parse = (s: string) => Object.fromEntries(s.split(" ").map((kv) => kv.split("=")).map(([k, v]) => [k, Number(v)]));
  // the same rate: one frame out for each frame in
  const same = parse(await drive(["resample", "48000", "48000", "48000", "1024"]));
  assert.equal(same.out, 48000);
  assert.ok(Math.abs(same.tone - 1000) < 0.5 && same.peak > 19900 && same.peak <= 20001, JSON.stringify(same));
  // 44.1 kHz to a 48 kHz sink
  const up = parse(await drive(["resample", "44100", "48000", "44100", "1024"]));
  assert.ok(Math.abs(up.out - 48000) <= 2 && Math.abs(up.tone - 1000) < 0.5 && up.peak > 19800, JSON.stringify(up));
  // 4.36 % faster, given as a higher input rate: fewer frames out
  const fast = parse(await drive(["resample", String(48000 * 1.0436), "48000", "48000", "1024"]));
  assert.ok(Math.abs(fast.out - 48000 / 1.0436) <= 2 && Math.abs(fast.tone - 1000) < 0.5, JSON.stringify(fast));
  // the result does not depend on the size of the pieces, and a ramp stays a ramp across them
  for (const rates of [["48000", "48000"], ["44100", "48000"], ["50093", "48000"]]) {
    const whole = await drive(["resample", ...rates, "20000", "4096"]);
    for (const piece of ["1", "7", "1000"]) assert.equal(await drive(["resample", ...rates, "20000", piece]), whole, `${rates} in pieces of ${piece}`);
    assert.ok(parse(whole).ramp_step <= 1, whole);
  }
});

test("the sink's audio inputs and its SBC capabilities give the configuration", { skip }, async () => {
  // seid 1: a free audio sink; 2: in use; 3: a source; 4: a video sink
  assert.equal(await drive(["avdtp", "sinks", "04080a080c001018"]), "sinks=1 1");
  assert.equal(await drive(["avdtp", "sinks", ""]), "sinks=0");
  // every SBC setting, bit pool 2 to 53, delay reports: 48 kHz joint stereo, bit pool 51
  assert.equal(await drive(["avdtp", "caps", "5", "010007060000ffff02350800"]), "sbc=1 delay=1 choose=0 rate=48000 bitpool=51 request=1404010007060000111502330800");
  // 44.1 kHz only, a small bit pool, no delay reports
  assert.equal(await drive(["avdtp", "caps", "5", "0100070600002fff0228"]), "sbc=1 delay=0 choose=0 rate=44100 bitpool=40 request=140401000706000021150228");
  // AAC only; SBC without joint stereo; a list that ends in the middle
  assert.match(await drive(["avdtp", "caps", "5", "0100070800028000ff8c0000"]), /^sbc=0 delay=0 choose=-1 /);
  assert.match(await drive(["avdtp", "caps", "5", "010007060000f8ff0235"]), /^sbc=1 delay=0 choose=-1 /);
  assert.match(await drive(["avdtp", "caps", "5", "01000706"]), /^sbc=0 delay=0 choose=-1 /);
  assert.match(await drive(["avdtp", "caps", "0", "010007060000ffff0235"]), /choose=-1 /);
});

test("the sink's own questions get an answer", { skip }, async () => {
  const answer = (hex: string) => drive(["avdtp", "answer", hex]);
  // Discover: one source, in use
  assert.equal(await answer("3001"), "answer=32010600 delay=-1 closed=0");
  assert.equal(await answer("400c04"), "answer=420c01000706000031150235" + "0800 delay=-1 closed=0");
  assert.equal(await answer("400204"), "answer=420201000706000031150235 delay=-1 closed=0");
  // a delay report of 150.0 ms
  assert.equal(await answer("500d0405dc"), "answer=520d delay=1500 closed=0");
  // Close and Abort end the stream; Suspend stops it until the next Start
  for (const signal of ["08", "0a"]) assert.equal(await answer(`10${signal}04`), `answer=12${signal} delay=-1 closed=1`);
  assert.equal(await answer("100904"), "answer=1209 delay=-1 closed=2");
  // the sink cannot configure or start the stream itself
  assert.equal(await answer("6003040401000706000011150233"), "answer=63030013 delay=-1 closed=0");
  assert.equal(await answer("700704"), "answer=73070431 delay=-1 closed=0");
  // a signal that does not exist; an answer, which needs none; a fragment
  assert.equal(await answer("203f"), "answer=213f delay=-1 closed=0");
  assert.equal(await answer("1201"), "answer= delay=-1 closed=0");
  assert.equal(await answer("3401"), "answer= delay=-1 closed=0");
  assert.equal(await drive(["avdtp", "media", "258", "65536", "5"]), "80600102000100000000000105");
});

test("the media buttons: the answers of the AVRCP target", { skip }, async () => {
  const rc = async (...steps: string[]) => (await drive(["avrcp", "Pilot", ...steps])).split("\n");
  // a press gives the button, its release does not; both are accepted
  assert.deepEqual(await rc("00110e00487c4400", "10110e00487cc400", "20110e00487c4600", "30110e00487c4b00", "40110e00487c4c00", "50110e00487c4500"), [
    "02110e09487c4400 key=1", "12110e09487cc400 key=0", "22110e09487c4600 key=2", "32110e09487c4b00 key=4", "42110e09487c4c00 key=5", "52110e09487c4500 key=3"]);
  // a button that is not known (mute), a profile that is not here, a response, a fragment
  assert.deepEqual(await rc("10110e00487c4300", "70111f00", "02110e09487c4400", "04110e00487c4400"), ["12110e08487c4300 key=0", "73111f key=0", "- key=0", "- key=0"]);
  // the volume buttons of a speaker that has no volume of its own
  assert.deepEqual(await rc("10110e00487c4100", "20110e00487c4200"), ["12110e09487c4100 key=6", "22110e09487c4200 key=7"]);
  // the speaker asks what the target can tell, and for the play state: at once, and one time when it changes
  assert.deepEqual(await rc("20110e01480000195810000001" + "03", "50110e03480000195831000005" + "0100000000", "playing", "paused", "40110e014800001958300000" + "00"), [
    "22110e0c480000195810000004" + "03020102 key=0",
    "52110e0f480000195831000002" + "0100 key=0",
    "52110e0d480000195831000002" + "0101 key=0",
    "- key=0",
    "42110e0c480000195830000009" + "ffffffffffffffff02 key=0",
  ]);
  // the title, for all attributes or for the title; nothing for the artist alone
  assert.deepEqual(await rc("60110e014800001958200000" + "09" + "0000000000000000" + "00", "60110e014800001958200000" + "0d" + "0000000000000000" + "0100000002"), [
    "62110e0c48000019582000000e" + "0100000001006a0005" + "50696c6f74 key=0",
    "62110e0c480000195820000001" + "00 key=0",
  ]);
  // a command that is not here (the volume of the target) is refused; the unit says that it is a panel
  assert.deepEqual(await rc("80110e00480000195850000001" + "40", "90110e01ff30ffffffffff"), ["82110e0a480000195850000001" + "00 key=0", "92110e0cff30074800" + "1958 key=0"]);
});

test("the speaker's own volume: asked for, set from this side, taken from the speaker", { skip }, async () => {
  const rc = async (...steps: string[]) => (await drive(["avrcp", "Pilot", ...steps])).split("\n");
  const notify = (ctype: string, volume: string) => `12110e${ctype}480000195831000002` + "0d" + volume;
  assert.deepEqual(await rc(
    "vol:80", "next", "next",               // before the speaker's answer the samples carry the volume; one request goes out
    notify("0f", "7f"), "next", "next",     // the speaker has a volume, 100 %: it gets the 80 % of this side
    "vol:80", "vol:70", "next",             // a change on this side goes to the speaker, one time
    notify("0d", "40"), "next",             // the speaker changed it to 50 %: this side takes it and asks again
    "vol:70", "next",                       // the old value of this side, before it took the speaker's: not sent back
    "vol:50", "next",                       // the same value does not go back
    notify("0d", "40"),                     // no change: no key
  ), [
    "own=0 - key=0", "10110e03480000195831000005" + "0d00000000 key=0", "- key=0",
    "- key=0", "20110e00480000195850000001" + "65 key=0", "- key=0",
    "own=1 - key=0", "own=1 - key=0", "30110e00480000195850000001" + "58 key=0",
    "- key=306", "40110e03480000195831000005" + "0d00000000 key=0",
    "own=1 - key=0", "- key=0",
    "own=1 - key=0", "- key=0",
    "- key=0",
  ]);
  // a speaker without it: the samples carry the volume
  assert.deepEqual(await rc("next", "12110e0a480000195831000001" + "00", "vol:60", "next"), ["10110e03480000195831000005" + "0d00000000 key=0", "- key=0", "own=0 - key=0", "- key=0"]);
});
