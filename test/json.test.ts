// SPDX-License-Identifier: AGPL-3.0-or-later
import assert from "node:assert/strict";
import { before, test } from "node:test";
import { build, DRIVER, hasCc, run, text } from "./build.ts";

const skip = !hasCc && "no C compiler";
before(() => { if (hasCc) build(); });

const get = async (json: string, path: string) => text(await run(DRIVER, ["json", path], { input: json })).trim();

const DOC = JSON.stringify({
  Items: [
    { Name: "A \"quoted\" name", Id: "abc", IsFolder: true, UserData: { PlaybackPositionTicks: 36000000000, Played: false }, Tags: [] },
    { Name: "Zwei\nZeilen", Id: "def", IsFolder: false, IndexNumber: -3, Empty: {}, Nested: [[1, 2], [3, [4, 5]]] },
  ],
  TotalRecordCount: 2,
  Nothing: null,
});

test("values by path, with nested containers skipped correctly", { skip }, async () => {
  assert.match(await get(DOC, "TotalRecordCount"), /type=4 .* int=2 /);
  assert.match(await get(DOC, "Items.0.Id"), /str=abc$/);
  assert.match(await get(DOC, "Items.1.Id"), /str=def$/);
  assert.match(await get(DOC, "Items.0.UserData.PlaybackPositionTicks"), / int=36000000000 /);
  assert.match(await get(DOC, "Items.0.IsFolder"), / bool=1 /);
  assert.match(await get(DOC, "Items.1.IsFolder"), / bool=0 /);
  assert.match(await get(DOC, "Items.1.IndexNumber"), / int=-3 /);
  assert.match(await get(DOC, "Items.1.Nested.1.1.0"), / int=4 /);
  assert.match(await get(DOC, "Items"), /type=2 size=2 /);
  assert.match(await get(DOC, "Items.0"), /type=1 size=5 /);
  assert.match(await get(DOC, "Items.1.Empty"), /type=1 size=0 /);
  assert.match(await get(DOC, "Nothing"), /type=4 .* int=-99 bool=0 .*str=null$/);
});

test("a missing key or index gives none, not a neighbour", { skip }, async () => {
  assert.match(await get(DOC, "Missing"), /none$/);
  assert.match(await get(DOC, "Items.2"), /none$/);
  assert.match(await get(DOC, "Items.0.IndexNumber"), /none$/);
  // "Played" exists only inside UserData: a key of a nested object is not a key of its parent
  assert.match(await get(DOC, "Items.0.Played"), /none$/);
});

test("string escapes become UTF-8", { skip }, async () => {
  assert.match(await get(DOC, "Items.0.Name"), /str=A "quoted" name$/);
  assert.equal(await get(DOC, "Items.1.Name"), "count=43 type=3 size=0 int=-99 bool=0 len=11 str=Zwei\nZeilen");
  assert.match(await get('{"a":"caf\\u00e9 \\ud83c\\udfac \\/ \\\\"}', "a"), /str=café 🎬 \/ \\$/);
  assert.match(await get('{"a":"lone \\ud83c end"}', "a"), /str=lone \ufffd end$/);
  assert.match(await get('{"a":"Amélie"}', "a"), /len=7 str=Amélie$/);
});

test("a long string is cut at a character boundary", { skip }, async () => {
  const out = await get(JSON.stringify({ a: "é".repeat(300) }), "a");
  const m = /len=(\d+) str=(.*)$/.exec(out);
  assert.ok(m);
  assert.equal(Number(m[1]), 254);          // 255 bytes fit, 127 whole two-byte characters do
  assert.equal(m[2], "é".repeat(127));
});

test("damaged and cut documents are refused", { skip }, async () => {
  assert.equal(await get('{"a":1', "a"), "error=-3");
  assert.equal(await get('{"a":"unterminated', "a"), "error=-3");
  assert.equal(await get('{"a":1}}', "a"), "error=-2");
  assert.equal(await get('{"a" 1}', "a"), "error=-2");
  assert.equal(await get('{"a":1] ', "a"), "error=-2");
  assert.equal(await get("", "a"), "error=-2");
  assert.equal(await get("<html>502 Bad Gateway</html>", "a"), "error=-2");
  assert.equal(await get("[".repeat(40) + "]".repeat(40), "0"), "error=-2");
  assert.equal(await get("[" + "1,".repeat(5000) + "1]", "0"), "error=-1");
});
