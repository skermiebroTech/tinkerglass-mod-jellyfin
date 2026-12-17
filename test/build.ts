// SPDX-License-Identifier: AGPL-3.0-or-later
// Shared by the host tests: builds the C driver and the program once, runs them without blocking the event loop.
import { execFile, execFileSync, spawnSync } from "node:child_process";
import { existsSync, mkdtempSync, readdirSync, rmSync } from "node:fs";
import { tmpdir } from "node:os";
import { dirname, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";

const HERE = dirname(fileURLToPath(import.meta.url));
export const MOD = resolve(HERE, "..");
const SRC = join(MOD, "src");
// the platform checkout: this mod sits in <platform>/mods-external/<dir> (or <platform>/mods/<id>)
const SDK = resolve(MOD, "../../device/sdk");

export const hasCc = spawnSync("cc", ["--version"]).status === 0;
/** The program needs the platform's SDK headers and the generated contract header. */
export const hasSdk = existsSync(join(SDK, "tg_status.h")) && existsSync(join(MOD, "gen"));
export const TMP = mkdtempSync(join(tmpdir(), "jellyfin-test-"));
process.on("exit", () => rmSync(TMP, { recursive: true, force: true }));
export const DRIVER = join(TMP, "driver");
export const PLAYER = join(TMP, "jellyfin_player");

const FLAGS = ["-pthread", "-std=gnu11", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined", "-fno-sanitize-recover=undefined", "-I", SRC];
let built = false;

export function build(): void {
  if (built) return;
  const units = readdirSync(SRC).filter((f) => f.endsWith(".c")).map((f) => join(SRC, f));
  // src/vid (the hardware decoder) is not built here: test/vout_fake.c stands in for it
  const needSdk = ["main.c", "lease.c", "keys.c", "osd.c", "browse.c", "art.c"];
  // nor is src/dev (the firmware's audio codecs and the Bluetooth link)
  const fakes = ["vout_fake.c", "acodec_fake.c", "aout_fake.c", "bt_fake.c"].map((f) => join(HERE, f));
  execFileSync("cc", [...FLAGS, "-o", DRIVER, ...units.filter((f) => !needSdk.some((n) => f.endsWith(n))), ...fakes, join(HERE, "driver.c")], { stdio: "inherit" });
  // the program has the UI toolkit: its host build draws into files and takes its keys from $TG_UI_KEYS
  const lib = resolve(MOD, "../../device/lib/ui"), common = resolve(MOD, "../../device/runtime/common");
  const toolkit = [join(lib, "ui.c"), join(lib, "draw.c"), join(common, "tgc.c")];
  if (hasSdk) execFileSync("cc", [...FLAGS.filter((f) => f !== "-Werror"), "-DTG_HOST", ...(process.platform === "darwin" ? ["-Dst_mtim=st_mtimespec"] : []), "-Wno-unused-parameter", "-Wno-format-truncation", "-Wno-unknown-warning-option", "-I", SDK, "-I", lib, "-I", common,
    "-I", join(MOD, "gen"), "-o", PLAYER, ...units, ...fakes, ...toolkit, "-lm"], { stdio: "inherit" });
  built = true;
}

export interface Ran { stdout: Buffer; stderr: string; code: number }

export function run(bin: string, args: string[], opts: { input?: string | Buffer; env?: Record<string, string> } = {}): Promise<Ran> {
  return new Promise((done) => {
    const child = execFile(bin, args, { encoding: "buffer", maxBuffer: 64 << 20, env: { ...process.env, ...opts.env } }, (err, stdout, stderr) => {
      done({ stdout, stderr: stderr.toString(), code: err ? (typeof err.code === "number" ? err.code : 1) : 0 });
    });
    child.stdin?.end(opts.input ?? "");
  });
}

export const text = (r: Ran): string => r.stdout.toString();
