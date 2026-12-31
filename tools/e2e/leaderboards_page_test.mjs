// The website's weekly, monthly and all-time leaderboards and the leaders' glowing names, in real headless
// Chrome over the DevTools protocol, against the servers `rinkside-blaze-harness leaders --hold` keeps up.
//
//   rinkside-blaze-harness leaders --match <rinkside-match> --out <dir> --hold 600     (prints the site's address)
//   node tools/e2e/leaderboards_page_test.mjs <run dir> <site> [chrome exe]
//
// <run dir>\result.json has every check, *.png the sections in both themes and on a phone's width. Exit 1 on a failure.
import { spawn } from "node:child_process";
import { mkdirSync, writeFileSync, rmSync } from "node:fs";
import { join, resolve } from "node:path";

const [dirArg, site, chromeArg] = process.argv.slice(2);
if (!site) throw new Error("usage: leaderboards_page_test.mjs <run dir> <site> [chrome exe]");
const dir = resolve(dirArg), profile = join(dir, "chrome-profile"), port = 9300 + Math.floor(Math.random() * 600);
mkdirSync(dir, { recursive: true });
const checks = [];
const check = (name, ok, detail = "") => { checks.push({ name, ok: !!ok, detail }); console.log(`${ok ? "ok  " : "FAIL"} ${name}${detail ? ": " + detail : ""}`); };
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
const browser = spawn(chromeArg || "C:\\Program Files\\Google\\Chrome\\Application\\chrome.exe", ["--headless=new", `--remote-debugging-port=${port}`,
  `--user-data-dir=${profile}`, "--no-first-run", "--window-size=1280,900", "about:blank"], { stdio: "ignore" });
try {
  let target;
  for (let i = 0; i < 60 && !target; i++) {
    await sleep(250);
    target = await fetch(`http://127.0.0.1:${port}/json`).then((r) => r.json()).then((l) => l.find((t) => t.type === "page")).catch(() => null);
  }
  if (!target) throw new Error("Chrome's DevTools never came up");
  const ws = new WebSocket(target.webSocketDebuggerUrl);
  await new Promise((r, j) => { ws.onopen = r; ws.onerror = j; });
  let id = 0;
  const waiting = new Map(), errors = [];
  ws.onmessage = (m) => {
    const d = JSON.parse(m.data);
    if (d.id) { waiting.get(d.id)?.(d); waiting.delete(d.id); }
    if (d.method === "Runtime.exceptionThrown") errors.push(d.params.exceptionDetails.exception?.description || d.params.exceptionDetails.text);
  };
  const cdp = (method, params = {}) => new Promise((r) => { waiting.set(++id, r); ws.send(JSON.stringify({ id, method, params })); });
  const run = async (expression) => {
    const r = (await cdp("Runtime.evaluate", { expression, awaitPromise: true, returnByValue: true })).result;
    if (r.exceptionDetails) throw new Error(r.exceptionDetails.exception?.description || r.exceptionDetails.text);
    return r.result.value;
  };
  const until = async (expression) => { for (let i = 0; i < 60; i++) { if (await run(expression)) return true; await sleep(150); } return false; };
  const shot = async (name, selector) => {
    await run(`document.querySelectorAll(".reveal").forEach((e) => e.classList.add("in")); document.querySelector(${JSON.stringify(selector)}).scrollIntoView({ block: "start", behavior: "instant" })`);
    await sleep(900);
    const r = await cdp("Page.captureScreenshot", { format: "png" });
    writeFileSync(join(dir, name + ".png"), Buffer.from(r.result.data, "base64"));
  };
  const names = (body) => run(`[...document.querySelectorAll("${body} a.name")].map((a) => a.textContent)`);
  const lead = (body, name) => run(`(() => { const a = [...document.querySelectorAll("${body} a.name")].find((x) => x.textContent === "${name}"); return a ? a.className + "|" + getComputedStyle(a).textShadow : ""; })()`);
  const press = (box, value) => run(`document.querySelector('${box} button[data-v="${value}"]').click()`);
  await cdp("Runtime.enable"); await cdp("Page.enable");
  await cdp("Page.navigate", { url: site + "/#eashl" });

  check("EASHL players: all-time goals and the category buttons", await until(`document.querySelectorAll("#prosBoard button").length === 7`));
  await press("#prosBoard", "ClubPlayerGoalsLB");
  check("EASHL goals, all time: the career leader first", await until(`document.querySelector("#pros a.name")?.textContent === "Old_Star"`), (await names("#pros")).join(", "));
  await until(`document.querySelector("#pros a.name.lead")`);
  const gold = await lead("#pros", "Old_Star");
  check("the leader's name glows in gold", /lead-1/.test(gold) && !/none/.test(gold), gold);
  await press("#prosPeriod", "week");
  check("EASHL goals, this week: only this week's players", await until(`document.querySelector("#pros a.name")?.textContent === "This_Monday"`)
    && !(await names("#pros")).includes("Old_Star"), (await names("#pros")).join(", "));
  check("the pressed buttons follow", await run(`document.querySelectorAll("#prosPeriod [aria-pressed=true]").length === 1 && document.querySelector("#prosPeriod [aria-pressed=true]").dataset.v === "week"`));
  await press("#prosBoard", "ClubGoalieSavesLB");
  check("EASHL save %, this week: goalie columns, few games last", await until(`document.querySelector("#pros a.name")?.textContent === "Three_Better"`)
    && (await names("#pros")).at(-1) === "One_Perfect" && await run(`document.querySelector("#prosNote").textContent.includes("3 games")`), (await names("#pros")).join(", "));
  await press("#boardPeriod", "week");
  check("Ranked, this week: the rating gained", await until(`document.querySelector("#boardValue").textContent === "Gained" && document.querySelector("#board .strong")?.textContent === "+16"`),
    await run(`document.querySelector("#board").innerText`));
  const to = async (hash) => { await run(`location.hash = "${hash}"`); await until(`document.querySelector("#${hash}").offsetHeight > 0`); };
  await to("versus"); await shot("standings-light", "#versus"); await to("eashl");
  await shot("eashl-light", "#prosPeriod");
  await run(`document.documentElement.dataset.theme = "dark"`);
  await to("versus"); await shot("standings-dark", "#versus"); await to("eashl");
  await press("#prosBoard", "ClubPlayerGoalsLB"); await press("#prosPeriod", "all");
  await until(`document.querySelector("#pros a.name")?.textContent === "Old_Star"`);
  await shot("eashl-dark", "#prosPeriod");
  await cdp("Emulation.setDeviceMetricsOverride", { width: 390, height: 844, deviceScaleFactor: 2, mobile: true });
  await shot("phone-dark", "#prosPeriod");
  check("a phone's page does not scroll sideways", await run(`document.documentElement.scrollWidth <= innerWidth`), await run(`document.documentElement.scrollWidth + " of " + innerWidth`));
  await cdp("Emulation.clearDeviceMetricsOverride");
  await cdp("Page.navigate", { url: site + "/player/Old_Star" });
  check("the profile names the boards led", await until(`document.querySelectorAll(".chip.lead-1").length === 3`), await run(`[...document.querySelectorAll(".chip.lead")].map((c) => c.textContent).join(" | ")`));
  await shot("profile", ".p-head");
  check("no script errors", !errors.length, errors.join(" | "));
} finally {
  browser.kill();
  await sleep(500);
  try { rmSync(profile, { recursive: true, force: true }); } catch {}
  const failed = checks.filter((c) => !c.ok).length;
  writeFileSync(join(dir, "result.json"), JSON.stringify({ passed: checks.length - failed, failed, checks }, null, 2) + "\n");
  console.log(`${checks.length - failed} passed, ${failed} failed`);
  process.exitCode = failed || !checks.length ? 1 : 0;
}
