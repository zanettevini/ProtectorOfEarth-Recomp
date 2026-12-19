# tools/report-relay/

The relay behind the launcher's **Report a bug** window
(`launcher/src/report.h`). It is a Cloudflare Worker (free plan). The
launcher posts a report to it, and it posts the report to the project's
private Discord channel through a webhook.

The launcher is open source, so it cannot hold the webhook's address:
anyone could read it and flood or delete the webhook. Only the Worker
knows it (a Worker secret). The Worker also checks every report before
passing it on:

- the launcher's header;
- a description of at least 10 characters;
- a log that is UTF-8 text with no control characters (a program's bytes
  never pass), from a session named as the launcher names logs, starting
  as a game log (`[version] Protector of Earth Recomp ...`) or the
  launcher's `setup.log` does; the launcher's own check, a seal showing
  the log unchanged since the game wrote it (`launcher/src/log_seal.h`),
  is reported as `sealed=yes`;
- settings that read as an ini file, or they are left out; the files'
  names in Discord are the relay's own;
- at most 25 MB;
- at most 3 reports a minute from one address (counted in the Worker's
  memory, so roughly; with the Rate Limiting binding used first, the live
  Worker failed every report with "Callback returned incorrect type;
  expected 'Promise'");
- the player's text cannot ping anyone (`allowed_mentions` is empty).

| File | What |
|---|---|
| `src/index.js` | the Worker: checks a report and posts it to Discord as an embed (description, levels, problems seen in the log, versions, system, contact) with the log and the settings as files; a log over 7 MB goes gzip-compressed |
| `wrangler.toml` | the Worker's settings for Wrangler, Cloudflare's command-line tool: name, entry point |

## Setting it up (once)

You need [Node.js](https://nodejs.org) (LTS), a Cloudflare account (free)
and a Discord server where you can manage channels.

1. **The webhook.** In Discord, make a private channel (for example
   `#bug-reports`). Open its settings, go to *Integrations*, then
   *Webhooks*, then *New Webhook*. Click *Copy Webhook URL*. Keep that
   address to yourself.
2. **Log in to Cloudflare.** In a terminal, in this folder
   (`tools/report-relay`), run:
   ```
   npx wrangler login
   ```
   A browser page asks you to allow Wrangler.
3. **Publish the Worker:**
   ```
   npx wrangler deploy
   ```
   The last lines give its address, such as
   `https://poe-report-relay.<your-subdomain>.workers.dev`. The first
   time, Cloudflare may ask you to choose the `workers.dev` subdomain.
4. **Give it the webhook:**
   ```
   npx wrangler secret put DISCORD_WEBHOOK_URL
   ```
   Paste the webhook's address when it asks.
5. **Check it:** open the Worker's address in a browser. It answers with
   one line saying it is the relay.
6. **Build it into the launcher:** add the address with `/report` at the
   end as a line of `launcher/REPORT_URL.txt`, for example
   `https://poe-report-relay.<your-subdomain>.workers.dev/report`. Then
   commit it. Launchers built from then on send their reports there.
   Earlier launchers save reports in the install folder's `reports/`.

Changing the webhook later takes only step 4 again; launchers need no
change. A new `src/index.js` goes live with `npx wrangler deploy` again
(the secret stays). `npx wrangler tail` shows each report's steps live
("report: received", "checked", "posting to Discord", "Discord
answered ...") and any exception. The Worker's own log (failed posts to Discord) is in Cloudflare's
dashboard, under *Workers & Pages*, the Worker, *Logs*.

## Testing it without Cloudflare

`src/index.js` runs under Node 18 or newer. A small server that turns HTTP
requests into `Request` objects for `fetch()`, with a second server
standing in for Discord, is enough. The relay was tested that way:

- reports without the header or with a short description are refused;
- a program's bytes, invalid UTF-8, a script posing as a log, a wrong
  session name or a missing `sealed=yes` are refused; a settings file
  that is not an ini file is left out;
- a small log arrives as `.txt`, with the settings file;
- a 9 MB log arrives gzip-compressed;
- a 20 MB log that does not compress is cut to its start and end and
  arrives under 7.5 MB;
- `allowed_mentions` is empty.
