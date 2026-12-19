// index.js: the bug report relay, a Cloudflare Worker (launcher "Report a
// bug", launcher/src/report.h).
//
// Why a relay: the launcher is open source, so it cannot hold the Discord
// webhook's address; anyone could read it and flood or delete the webhook.
// The launcher posts its report here; only this Worker knows the webhook
// (a Worker secret, DISCORD_WEBHOOK_URL), and it checks each report before
// passing it on to the project's private Discord channel.
//
// The request (multipart/form-data, POST /report, header X-POE-Report: 1):
//   description      what the player says happened (required, 10-4000 chars)
//   contact          how to reach them (optional, up to 200 chars)
//   session          the log's file name ("game-20261219-003720.log")
//   game_version     the game's version line from the log
//   launcher_version the launcher's version and channel
//   os               the operating system
//   levels           the levels the session went through ("MAP > HOOVER DAM")
//   problems         short notes the launcher found in the log (freezes ...)
//   sealed           "yes": the launcher found the log's seal valid
//   log              the session's log, text (required)
//   settings         ben10_poe.ini, text (optional)
// The launcher has already replaced the player's user folder in the texts
// with %USERPROFILE%.
//
// The answer: JSON {"ok": true, "id": "<report id>"} or {"ok": false,
// "error": "..."} with an HTTP error code. The id is also in the Discord
// message, so a player can name their report.
//
// Limits: 25 MB a request; 3 reports a minute per address (allowed()
// below). Discord takes files of 8 MB on a
// server without boosts, so a log over 7 MB is sent gzip-compressed, and a
// compressed log still over 7.5 MB keeps its start and end (at most the
// first 2 MB and the last 12 MB, less until it fits).

const MAX_REQUEST_BYTES = 25 * 1024 * 1024;
const MAX_PLAIN_ATTACHMENT = 7 * 1024 * 1024;
const MAX_ATTACHMENT = 7.5 * 1024 * 1024;
const KEEP_HEAD = 2 * 1024 * 1024;
const KEEP_TAIL = 12 * 1024 * 1024;

function reply(status, body) {
  return new Response(JSON.stringify(body), {
    status,
    headers: { "content-type": "application/json; charset=utf-8" },
  });
}

// A short id for the player and the Discord message: 6 letters and digits.
function reportId() {
  const alphabet = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789"; // no 0/O, 1/I
  const bytes = crypto.getRandomValues(new Uint8Array(6));
  return Array.from(bytes, (b) => alphabet[b % alphabet.length]).join("");
}

// A form field as text, trimmed and cut to `max` characters.
function field(form, name, max) {
  const value = form.get(name);
  if (typeof value !== "string") return "";
  const text = value.trim();
  return text.length > max ? text.slice(0, max - 1) + "…" : text;
}

// What the relay lets through (decision D21): a report carries text only,
// so nothing that runs (a program, a script disguised as a log, an
// archive) can reach the channel this way. The launcher also sends only
// logs whose seal shows them unchanged since the game wrote them
// (launcher/src/log_seal.h), but the launcher runs on the player's
// computer, so the relay checks for itself:
//   - the log and the settings must be UTF-8 text with no control
//     characters but tab, line ends and escape (a program's bytes are
//     not: they hold zero bytes and invalid sequences);
//   - the session must be named as the launcher names logs
//     (game-YYYYMMDD-HHMMSS.log or setup.log), and the log must start as
//     the game's ("[version] Protector of Earth Recomp ...", in its first
//     lines) or the launcher's setup log ("[launcher] Protector of Earth
//     Recomp launcher ...") do;
//   - the settings must read as an ini file (blank, "# comment" or
//     "key = value" lines), or they are left out;
//   - the files' names in Discord are the relay's own (.txt or .log.gz),
//     never the sender's.
const GAME_LOG = /^game-\d{8}-\d{6}\.log$/;

function asText(bytes) {
  let text;
  try {
    text = new TextDecoder("utf-8", { fatal: true }).decode(bytes);
  } catch {
    return null;
  }
  // C0 controls except tab (09), line feed (0A), carriage return (0D) and
  // escape (1B), and DEL.
  return /[\u0000-\u0008\u000B\u000C\u000E-\u001A\u001C-\u001F\u007F]/.test(text) ? null : text;
}

function looksLikeLog(text, session) {
  const firstLines = text.slice(0, 16384).split("\n").slice(0, 20);
  if (session === "setup.log") return firstLines[0].startsWith("[launcher] Protector of Earth Recomp launcher ");
  if (!GAME_LOG.test(session)) return false;
  return firstLines.some((line) => line.startsWith("[version] Protector of Earth Recomp "));
}

function looksLikeIni(text) {
  return text.split(/\r?\n/).every((line) => /^\s*($|[#;]|[A-Za-z0-9_.]+\s*=)/.test(line));
}

async function gzip(bytes) {
  const stream = new Blob([bytes]).stream().pipeThrough(new CompressionStream("gzip"));
  return new Uint8Array(await new Response(stream).arrayBuffer());
}

// The log as a Discord attachment: plain text when small enough, else
// gzip; a log still too large keeps its start and its end.
async function logAttachment(file, session) {
  const bytes = new Uint8Array(await file.arrayBuffer());
  const name = GAME_LOG.test(session) || session === "setup.log" ? session : "game.log";
  if (bytes.length <= MAX_PLAIN_ATTACHMENT) return { name: name.replace(/\.log$/, "") + ".txt", bytes, note: "" };
  let packed = await gzip(bytes);
  let note = "";
  // Still too large: keep the start and the end, halving both until the
  // compressed log fits (a log compresses about tenfold, so this is rare).
  const marker = new TextEncoder().encode("\n\n[... the middle of the log was cut to fit Discord's file limit ...]\n\n");
  let head = KEEP_HEAD;
  let tail = KEEP_TAIL;
  while (packed.length > MAX_ATTACHMENT && tail >= 64 * 1024) {
    head = Math.min(head, Math.floor(bytes.length / 4));
    tail = Math.min(tail, bytes.length - head);
    const cut = new Uint8Array(head + marker.length + tail);
    cut.set(bytes.subarray(0, head), 0);
    cut.set(marker, head);
    cut.set(bytes.subarray(bytes.length - tail), head + marker.length);
    packed = await gzip(cut);
    note = " (middle cut to fit)";
    head = Math.floor(head / 2);
    tail = Math.floor(tail / 2);
  }
  return { name: name + ".gz", bytes: packed, note };
}

// At most 3 reports a minute from one address. The counts live in this
// Worker instance's memory: Cloudflare runs several instances, so this is a
// rough limit, enough against a launcher (or a script) sending in a loop.
// (Workers' Rate Limiting binding was used first. The live Worker failed
// every report with "Callback returned incorrect type; expected
// 'Promise'", an exception thrown outside this code's try/catch, while the
// same code ran fine under `wrangler dev`; the binding is the one part
// that behaves differently there, so it was taken out.)
const RATE_LIMIT = 3;
const RATE_PERIOD_MS = 60 * 1000;
const recent = new Map(); // address -> times of its last reports (ms)

function allowed(address) {
  const now = Date.now();
  const times = (recent.get(address) || []).filter((t) => now - t < RATE_PERIOD_MS);
  if (times.length >= RATE_LIMIT) {
    recent.set(address, times);
    return false;
  }
  times.push(now);
  recent.set(address, times);
  // Forget idle addresses now and then, so the map stays small.
  if (recent.size > 1000)
    for (const [key, value] of recent) if (value.every((t) => now - t >= RATE_PERIOD_MS)) recent.delete(key);
  return true;
}

async function handleReport(request, env) {
  if (request.headers.get("x-poe-report") !== "1") return reply(400, { ok: false, error: "not a launcher report" });
  const length = Number(request.headers.get("content-length") || "0");
  if (length > MAX_REQUEST_BYTES) return reply(413, { ok: false, error: "the report is larger than 25 MB" });

  const address = request.headers.get("cf-connecting-ip") || "unknown";
  if (!allowed(address)) return reply(429, { ok: false, error: "too many reports: wait a minute and try again" });
  console.log("report: received");

  let form;
  try {
    form = await request.formData();
  } catch {
    return reply(400, { ok: false, error: "the report could not be read" });
  }
  const description = field(form, "description", 4000);
  if (description.length < 10) return reply(400, { ok: false, error: "the description is too short" });
  const log = form.get("log");
  if (!(log instanceof File) || log.size === 0) return reply(400, { ok: false, error: "the log is missing" });

  if (field(form, "sealed", 10) !== "yes")
    return reply(400, { ok: false, error: "the log was not checked by the launcher" });
  const session = field(form, "session", 80);
  const logText = asText(new Uint8Array(await log.arrayBuffer()));
  if (logText === null) return reply(422, { ok: false, error: "the log is not plain text" });
  if (!looksLikeLog(logText, session)) return reply(422, { ok: false, error: "the file is not a game or setup log" });

  const id = reportId();
  const contact = field(form, "contact", 200);
  const settings = form.get("settings");

  console.log(`report: checked (${session}, ${log.size} bytes)`);
  const attachment = await logAttachment(log, session);
  const files = [attachment];
  if (settings instanceof File && settings.size > 0 && settings.size < 256 * 1024) {
    const bytes = new Uint8Array(await settings.arrayBuffer());
    const text = asText(bytes);
    if (text !== null && looksLikeIni(text)) files.push({ name: "ben10_poe.ini.txt", bytes, note: "" });
  }

  const embedField = (name, value) => ({ name, value: (value || "-").slice(0, 1024), inline: false });
  const message = {
    username: "Bug reports",
    // The player's text must not ping anyone (@everyone, roles, users).
    allowed_mentions: { parse: [] },
    embeds: [
      {
        title: `Bug report ${id}`,
        description,
        color: 0x5fd83a,
        fields: [
          embedField("Levels", field(form, "levels", 1000)),
          embedField("Seen in the log", field(form, "problems", 1000)),
          embedField("Game", field(form, "game_version", 200)),
          embedField("Launcher", field(form, "launcher_version", 200)),
          embedField("System", field(form, "os", 200)),
          embedField("Session", session + attachment.note),
          embedField("Contact", contact),
        ],
        timestamp: new Date().toISOString(),
      },
    ],
    attachments: files.map((f, i) => ({ id: i, filename: f.name })),
  };

  const out = new FormData();
  out.append("payload_json", JSON.stringify(message));
  files.forEach((f, i) => out.append(`files[${i}]`, new Blob([f.bytes]), f.name));

  console.log(`report ${id}: posting to Discord`);
  const sent = await fetch(env.DISCORD_WEBHOOK_URL, { method: "POST", body: out });
  console.log(`report ${id}: Discord answered ${sent.status}`);
  if (!sent.ok) {
    console.log(`Discord answered ${sent.status}: ${(await sent.text()).slice(0, 500)}`);
    return reply(502, { ok: false, error: `Discord refused the report (${sent.status})` });
  }
  return reply(200, { ok: true, id });
}

export default {
  async fetch(request, env) {
    const url = new URL(request.url);
    if (url.pathname === "/report" && request.method === "POST") {
      if (!env.DISCORD_WEBHOOK_URL) return reply(500, { ok: false, error: "the relay has no Discord webhook set" });
      try {
        return await handleReport(request, env);
      } catch (error) {
        console.log(`report failed: ${error && error.stack ? error.stack : error}`);
        return reply(500, { ok: false, error: "the relay failed" });
      }
    }
    if (url.pathname === "/" && request.method === "GET")
      return new Response("Protector of Earth Recomp bug report relay: the launcher posts to /report.\n");
    return reply(404, { ok: false, error: "not found" });
  },
};
