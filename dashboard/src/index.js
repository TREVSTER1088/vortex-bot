// Vortex Bot dashboard (Cloudflare Worker + D1).
// The ESP32 posts its state to /api/report about once a minute. A cron job runs every minute and sends an
// ntfy alert when the reports stop (board off, Wi-Fi down) or the board stays off Discord.
import PAGE from './dashboard.html';

const OFFLINE_AFTER = 180;  // seconds without a report before the board counts as offline
const DISCORD_AFTER = 180;  // seconds reporting but not connected to Discord before that counts as an outage
const KEEP_DAYS = 30;

const now = () => Math.floor(Date.now() / 1000);
const headers = {
  'cache-control': 'no-store', 'x-robots-tag': 'noindex', 'referrer-policy': 'same-origin',
  'strict-transport-security': 'max-age=31536000', 'x-content-type-options': 'nosniff', 'x-frame-options': 'DENY',
  'permissions-policy': 'camera=(), microphone=(), geolocation=(), payment=(), usb=()',
};
const json = (v, status = 200) => new Response(JSON.stringify(v), { status, headers: { ...headers, 'content-type': 'application/json' } });
// Only the page's own script (marked with a one-time code) and the QR code library may run.
function html(body, status = 200) {
  const nonce = crypto.randomUUID();
  return new Response(body.replace('<script>', () => `<script nonce="${nonce}">`), { status, headers: { ...headers, 'content-type': 'text/html; charset=utf-8',
    'content-security-policy': `default-src 'none'; script-src 'nonce-${nonce}' https://cdnjs.cloudflare.com/ajax/libs/qrcode-generator/; style-src 'unsafe-inline' https://fonts.googleapis.com; ` +
      "font-src https://fonts.gstatic.com; img-src 'self' data:; connect-src 'self'; manifest-src 'self'; base-uri 'none'; form-action 'self'; frame-ancestors 'none'" } });
}

// ---------- Flood and guessing protection ----------
// Kept in memory, so turning someone away never touches the database. Each Cloudflare server counts on its own.
const wrong = new Map();
const MAX_WRONG = 10, WRONG_FOR = 15 * 60;
// One home connection can use countless IPv6 addresses, so those are grouped by network (/64).
function visitor(req) {
  const ip = req.headers.get('cf-connecting-ip') || 'local';
  if (!ip.includes(':') || ip.includes('.')) return ip;
  const [head, tail] = ip.toLowerCase().split('::');
  const a = head ? head.split(':') : [], b = tail ? tail.split(':') : [];
  const full = tail === undefined ? a : [...a, ...Array(Math.max(0, 8 - a.length - b.length)).fill('0'), ...b];
  return full.slice(0, 4).map(x => x.replace(/^0+(?=.)/, '')).join(':') + '::/64';
}
function tooManyWrong(who) {
  const w = wrong.get(who);
  return !!w && w.until > now() && w.n >= MAX_WRONG;
}
function countWrong(who) {
  const t = now();
  let w = wrong.get(who);
  if (!w || w.until <= t) {
    wrong.delete(who);
    if (wrong.size >= 5000) for (const [k, v] of wrong) if (v.until <= t) wrong.delete(k);
    while (wrong.size >= 5000) wrong.delete(wrong.keys().next().value);
    wrong.set(who, w = { n: 0, until: t + WRONG_FOR });
  }
  w.n++;
}

// Reads a request body but stops as soon as it is over the limit. Returns null if it is too big.
async function readText(req, max) {
  if (Number(req.headers.get('content-length')) > max) return null;
  if (!req.body) return '';
  const reader = req.body.getReader(), dec = new TextDecoder();
  let size = 0, out = '';
  for (;;) {
    const { done, value } = await reader.read();
    if (done) return out + dec.decode();
    size += value.byteLength;
    if (size > max) { await reader.cancel().catch(() => {}); return null; }
    out += dec.decode(value, { stream: true });
  }
}

function dur(s) {
  s = Math.max(0, Math.round(s));
  if (s < 90) return s + ' seconds';
  const m = Math.round(s / 60);
  if (m < 90) return m + ' minutes';
  const h = Math.floor(m / 60), mm = m % 60;
  if (h < 48) return h + ' h' + (mm ? ' ' + mm + ' min' : '');
  return Math.round(h / 24) + ' days';
}

function safeEq(a, b) {
  a = String(a); b = String(b);
  if (a.length !== b.length) return false;
  let x = 0;
  for (let i = 0; i < a.length; i++) x |= a.charCodeAt(i) ^ b.charCodeAt(i);
  return x === 0;
}

async function kvGet(env, k) {
  const r = await env.DB.prepare('SELECT v FROM kv WHERE k = ?').bind(k).first();
  return r ? r.v : null;
}
const kvSet = (env, k, v) => env.DB.prepare('INSERT INTO kv (k, v) VALUES (?, ?) ON CONFLICT(k) DO UPDATE SET v = excluded.v').bind(k, String(v));
// Switches set on the dashboard. The board gets them back as the answer to each report (about once a minute).
const getSettings = async env => ({ modApps: (await kvGet(env, 'modApps')) !== '0' });
const openOutages = async env => (await env.DB.prepare("SELECT id, kind, start, note FROM events WHERE end IS NULL AND kind IN ('offline', 'discord')").all()).results;
const UPDATE_NOTE = 'loading new firmware (no alert)';
const UPDATE_QUIET = 600;  // seconds without alerts after the board says it is starting a firmware update

async function notify(env, title, message, priority = 3, tags = []) {
  if (!env.NTFY_TOPIC) return false;
  const origin = await kvGet(env, 'origin');
  try {
    const r = await fetch('https://ntfy.sh/', {
      method: 'POST',
      headers: { 'content-type': 'application/json' },
      body: JSON.stringify({ topic: env.NTFY_TOPIC, title, message, priority, tags, ...(origin ? { click: origin } : {}) }),
    });
    return r.ok;
  } catch {
    return false;
  }
}

// ---------- From the board ----------
async function report(req, env, ctx) {
  if (!env.REPORT_KEY || !safeEq(req.headers.get('authorization') || '', 'Bearer ' + env.REPORT_KEY)) return new Response('unauthorized', { status: 401, headers });
  const raw = await readText(req, 32768);
  if (raw === null) return new Response('too big', { status: 413, headers });
  let r;
  try { r = JSON.parse(raw); } catch { return new Response('bad json', { status: 400, headers }); }
  if (!r || typeof r !== 'object' || Array.isArray(r)) return new Response('bad json', { status: 400, headers });
  const t = now();
  r.t = t;
  const prev = JSON.parse((await kvGet(env, 'last')) || 'null');
  const open = await openOutages(env);
  const offline = open.find(e => e.kind === 'offline'), discord = open.find(e => e.kind === 'discord');
  const s = [], alerts = [];
  const up = Math.max(0, r.up | 0), boot = t - up;
  const restarted = !prev || Math.abs(boot - (prev.t - (prev.up | 0))) > 120;
  if (restarted) s.push(env.DB.prepare("INSERT INTO events (kind, start, end, note) VALUES ('restart', ?, ?, ?)").bind(boot, boot, String(r.boot || 'unknown').slice(0, 80)));
  if (r.updating) s.push(kvSet(env, 'quiet', t + UPDATE_QUIET));
  if (offline) {
    s.push(env.DB.prepare('UPDATE events SET end = ? WHERE id = ?').bind(t, offline.id));
    if (offline.note !== UPDATE_NOTE) alerts.push(['Vortex Bot is back online', `The board was silent for ${dur(t - offline.start)}. ` +
      (restarted ? `It restarted (${r.boot || 'unknown reason'}).` : 'It did not restart, so it was probably Wi-Fi or the internet.'), 3, ['green_circle']]);
  }
  if (!r.online && (r.off | 0) >= DISCORD_AFTER && !discord && !offline) {
    s.push(env.DB.prepare("INSERT INTO events (kind, start, note) VALUES ('discord', ?, ?)").bind(t - (r.off | 0), 'board on, not connected to Discord'));
    alerts.push(['Vortex Bot is off Discord', `The board is on and reporting, but it has not been connected to Discord for ${dur(r.off)}. ` +
      'Tickets, welcomes and commands are down until it reconnects. It restarts itself after 30 minutes.', 4, ['warning']]);
  }
  if (r.online && discord) {
    s.push(env.DB.prepare('UPDATE events SET end = ? WHERE id = ?').bind(t, discord.id));
    alerts.push(['Vortex Bot is back on Discord', `It was off Discord for ${dur(t - discord.start)}.`, 3, ['green_circle']]);
  }
  const n = v => (Number.isFinite(+v) && v !== null && v !== undefined ? Math.round(+v) : null);
  s.push(env.DB.prepare('INSERT OR REPLACE INTO samples (t, online, heap, rssi, ping, members, presence, dm, dj, dl, dc) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)')
    .bind(t, r.online ? 1 : 0, n(r.heap), n(r.rssi), n(r.ping), n(r.members), n(r.presence), n(r.dm) || 0, n(r.dj) || 0, n(r.dl) || 0, n(r.dc) || 0));
  s.push(kvSet(env, 'last', JSON.stringify(r)), kvSet(env, 'seen', t), kvSet(env, 'origin', new URL(req.url).origin));
  s.push(env.DB.prepare("INSERT OR IGNORE INTO kv (k, v) VALUES ('first', ?)").bind(String(t)));
  await env.DB.batch(s);
  ctx.waitUntil(Promise.all(alerts.map(a => notify(env, ...a))));
  return json(await getSettings(env));
}

async function saveSettings(req, env) {
  if (!(req.headers.get('content-type') || '').startsWith('application/json')) return json({ error: 'send JSON' }, 415);
  const raw = await readText(req, 4096);
  if (raw === null) return json({ error: 'too big' }, 413);
  let b;
  try { b = JSON.parse(raw); } catch { return json({ error: 'bad json' }, 400); }
  if (typeof b?.modApps !== 'boolean') return json({ error: 'modApps must be true or false' }, 400);
  await kvSet(env, 'modApps', b.modApps ? '1' : '0').run();
  return json(await getSettings(env));
}

// ---------- Every minute ----------
async function check(env) {
  const t = now();
  const seen = +((await kvGet(env, 'seen')) || 0);
  if (seen) {
    const open = await openOutages(env);
    const offline = open.find(e => e.kind === 'offline');
    const quiet = t < +((await kvGet(env, 'quiet')) || 0);
    if (!offline && t - seen > OFFLINE_AFTER) {
      const note = quiet ? UPDATE_NOTE : 'no reports from the board';
      const s = [env.DB.prepare("INSERT INTO events (kind, start, note) VALUES ('offline', ?, ?)").bind(seen, note), kvSet(env, 'remind', t)];
      for (const e of open) if (e.kind === 'discord') s.push(env.DB.prepare('UPDATE events SET end = ? WHERE id = ?').bind(seen, e.id));
      await env.DB.batch(s);
      if (!quiet) await notify(env, 'Vortex Bot is OFFLINE', `No report from the board for ${dur(t - seen)}. It may have lost power or Wi-Fi. ` +
        'Tickets, welcomes and commands are down until it is back.', 5, ['red_circle']);
    } else if (offline && offline.note === UPDATE_NOTE && !quiet) {  // the update went on too long: now it is a real outage
      await env.DB.batch([env.DB.prepare('UPDATE events SET note = ? WHERE id = ?').bind('no reports after a firmware update', offline.id), kvSet(env, 'remind', t)]);
      await notify(env, 'Vortex Bot is OFFLINE', `No report for ${dur(t - offline.start)}, since a firmware update started. It may be stuck: restart it over USB.`, 5, ['red_circle']);
    } else if (offline && offline.note !== UPDATE_NOTE) {  // reminders: 1 hour after the alert, then every 6 hours
      const last = +((await kvGet(env, 'remind')) || 0);
      const gap = t - offline.start < 2 * 3600 ? 3600 : 6 * 3600;
      if (t - last >= gap) {
        await kvSet(env, 'remind', t).run();
        await notify(env, 'Vortex Bot is still offline', `No report for ${dur(t - offline.start)} now.`, 4, ['red_circle']);
      }
    }
  }
  if (new Date().getUTCMinutes() === 7) await env.DB.prepare('DELETE FROM samples WHERE t < ?').bind(t - KEEP_DAYS * 86400).run();
}

// ---------- New TikTok videos -> 🎬・new-videos ----------
// Uses TikTok's official API (video.list) with the account's own login, made once by tiktok\connect-tiktok.ps1.
// Secrets: TIKTOK_CLIENT_KEY, TIKTOK_CLIENT_SECRET, TIKTOK_REFRESH_TOKEN (the login), VIDEO_WEBHOOK (the channel's webhook).
// TikTok hands out a new refresh token now and then, so the newest one lives in D1 (kv ttAuth), tied to the secret it came from.
const TT_API = 'https://open.tiktokapis.com/v2';
const TT_EVERY = 300;  // seconds between checks

async function sha(s) {
  const d = await crypto.subtle.digest('SHA-256', new TextEncoder().encode(s));
  return [...new Uint8Array(d)].slice(0, 8).map(b => b.toString(16).padStart(2, '0')).join('');
}

async function tiktokToken(env, t) {
  const seed = await sha(env.TIKTOK_REFRESH_TOKEN);
  let a = JSON.parse((await kvGet(env, 'ttAuth')) || 'null');
  if (!a || a.seed !== seed) a = { seed, refresh: env.TIKTOK_REFRESH_TOKEN };  // first run, or a new login was saved
  if (a.access && a.exp - t > 300) return a.access;
  const r = await fetch(TT_API + '/oauth/token/', {
    method: 'POST', headers: { 'content-type': 'application/x-www-form-urlencoded' },
    body: new URLSearchParams({ client_key: env.TIKTOK_CLIENT_KEY, client_secret: env.TIKTOK_CLIENT_SECRET, grant_type: 'refresh_token', refresh_token: a.refresh }),
  });
  const j = await r.json().catch(() => ({}));
  if (!r.ok || !j.access_token) throw new Error(`TikTok login refresh failed: ${j.error_description || j.error || r.status}` + (r.status < 500 ? ' (reconnect needed)' : ''));
  a = { seed, refresh: j.refresh_token || a.refresh, access: j.access_token, exp: t + (j.expires_in || 86400) };
  await kvSet(env, 'ttAuth', JSON.stringify(a)).run();
  return a.access;
}

async function announce(env, v) {
  const origin = await kvGet(env, 'origin');
  const what = String(v.title || v.video_description || '').split('\n')[0].trim().slice(0, 200);
  const r = await fetch(env.VIDEO_WEBHOOK + '?wait=true', {
    method: 'POST', headers: { 'content-type': 'application/json' },
    body: JSON.stringify({
      username: 'Vortex Videos', ...(origin ? { avatar_url: origin + '/icon-192.png' } : {}),
      content: `🎬 **New video is up!**${what ? '\n' + what : ''}\n${String(v.share_url || 'https://www.tiktok.com/@vortex.studio_/video/' + v.id).split('?')[0]}`,  // drop TikTok's utm tracking (it carries the app key)
      allowed_mentions: { parse: [] },
    }),
  });
  if (!r.ok) throw new Error('Discord webhook answered ' + r.status);
  return (await r.json()).id;
}

// Dashboard login only: announce the newest video now, exactly like a real one. Returns the Discord message id.
async function testAnnounce(env) {
  if (!env.VIDEO_WEBHOOK || !env.TIKTOK_REFRESH_TOKEN) return json({ ok: false, error: 'announcer not set up' }, 400);
  const token = await tiktokToken(env, now());
  const r = await fetch(TT_API + '/video/list/?fields=id,title,video_description,create_time,share_url', {
    method: 'POST', headers: { authorization: 'Bearer ' + token, 'content-type': 'application/json' }, body: JSON.stringify({ max_count: 1 }),
  });
  const j = await r.json().catch(() => ({}));
  const v = j.data && j.data.videos && j.data.videos[0];
  if (!v) return json({ ok: false, error: 'no video returned', tiktok: j.error }, 502);
  return json({ ok: true, message: await announce(env, v), video: v.id });
}

async function checkTikTok(env) {
  if (!env.TIKTOK_CLIENT_KEY || !env.TIKTOK_CLIENT_SECRET || !env.TIKTOK_REFRESH_TOKEN || !env.VIDEO_WEBHOOK) return;
  const t = now();
  if (t - +((await kvGet(env, 'ttLast')) || 0) < TT_EVERY - 30) return;
  await kvSet(env, 'ttLast', t).run();
  try {
    const token = await tiktokToken(env, t);
    const r = await fetch(TT_API + '/video/list/?fields=id,title,video_description,create_time,share_url', {
      method: 'POST', headers: { authorization: 'Bearer ' + token, 'content-type': 'application/json' }, body: JSON.stringify({ max_count: 10 }),
    });
    const j = await r.json().catch(() => ({}));
    if (!r.ok || (j.error && j.error.code !== 'ok')) throw new Error(`TikTok video list failed: ${(j.error && (j.error.message || j.error.code)) || r.status}`);
    const vids = (j.data && j.data.videos) || [];
    let st = JSON.parse((await kvGet(env, 'ttSeen')) || 'null');
    if (!st) {  // first check: remember what is already posted, announce nothing
      await kvSet(env, 'ttSeen', JSON.stringify({ since: t, ids: vids.map(v => String(v.id)) })).run();
    } else {
      // Only videos posted after the announcer started, so a deleted video can't make an old one look new
      const fresh = vids.filter(v => !st.ids.includes(String(v.id)) && +v.create_time >= st.since - 600).sort((a, b) => a.create_time - b.create_time);
      for (const v of fresh) {
        await announce(env, v);
        st.ids.unshift(String(v.id));
        st.ids = st.ids.slice(0, 200);
        await kvSet(env, 'ttSeen', JSON.stringify(st)).run();
      }
    }
    await env.DB.batch([kvSet(env, 'ttOk', t), kvSet(env, 'ttErr', '')]);
  } catch (e) {
    const prev = JSON.parse((await kvGet(env, 'ttErr')) || 'null');
    await kvSet(env, 'ttErr', JSON.stringify({ t: prev ? prev.t : t, msg: String(e.message).slice(0, 300), told: prev && prev.told })).run();
    // One alert after it has failed for 30 minutes, then one a day
    const since = prev ? prev.t : t;
    if (t - since >= 1800 && (!prev || !prev.told || t - prev.told >= 86400)) {
      await notify(env, 'New-video announcer has a problem', `It can't check TikTok: ${e.message}. ` +
        (/reconnect/.test(e.message) ? 'Run tiktok\\connect-tiktok.ps1 on the PC to log in again.' : 'It keeps trying every 5 minutes.'), 3, ['warning']);
      await kvSet(env, 'ttErr', JSON.stringify({ t: since, msg: String(e.message).slice(0, 300), told: t })).run();
    }
  }
}

// ---------- For the dashboard ----------
async function status(env) {
  const t = now();
  const [lastV, seenV, firstV] = await Promise.all(['last', 'seen', 'first'].map(k => kvGet(env, k)));
  const last = JSON.parse(lastV || 'null'), seen = +(seenV || 0), first = +(firstV || 0);
  const events = (await env.DB.prepare('SELECT kind, start, end, note FROM events ORDER BY start DESC LIMIT 50').all()).results;
  const downs = (await env.DB.prepare("SELECT start, end FROM events WHERE kind IN ('offline', 'discord') AND (end IS NULL OR end > ?) ORDER BY start")
    .bind(t - 30 * 86400).all()).results;
  const avail = {};
  for (const [name, w] of [['day', 86400], ['week', 7 * 86400], ['month', 30 * 86400]]) {
    const from = Math.max(t - w, first || t), total = t - from;
    if (total < 600) { avail[name] = null; continue; }
    let down = 0, edge = from;
    for (const e of downs) {  // merged, so overlapping outages count once
      const a = Math.max(e.start, edge), b = Math.min(e.end ?? t, t);
      if (b > a) { down += b - a; edge = b; }
    }
    avail[name] = { pct: Math.max(0, 1 - down / total), down, total };
  }
  const day = await env.DB.prepare('SELECT SUM(dm) dm, SUM(dj) dj, SUM(dl) dl, SUM(dc) dc FROM samples WHERE t >= ?').bind(t - 86400).first();
  const openOff = events.find(e => e.kind === 'offline' && e.end == null), openDis = events.find(e => e.kind === 'discord' && e.end == null);
  let state = 'never';
  if (seen) state = openOff ? 'offline' : t - seen > OFFLINE_AFTER ? 'late' : openDis ? 'discord' : last && !last.online ? 'connecting' : 'online';
  return { now: t, seen, first, last, state, events, avail, day, ntfy: env.NTFY_TOPIC || '', offlineAfter: OFFLINE_AFTER, settings: await getSettings(env) };
}

async function history(env, hours) {
  hours = [24, 168, 720].includes(hours) ? hours : 24;
  const b = hours === 24 ? 600 : hours === 168 ? 3600 : 6 * 3600;
  const t = now();
  // b is written into the SQL (a fixed whole number), because a bound number can arrive as a decimal and break the grouping
  const rows = (await env.DB.prepare(`SELECT (t / ${b}) * ${b} AS bt, AVG(heap) heap, AVG(rssi) rssi, AVG(ping) ping, MAX(members) members,
      AVG(presence) presence, SUM(dm) dm, SUM(dj) dj, SUM(dl) dl, SUM(dc) dc, COUNT(*) n, SUM(online) onl
      FROM samples WHERE t >= ? GROUP BY bt ORDER BY bt`).bind(t - hours * 3600).all()).results.map(({ bt, ...r }) => ({ t: bt, ...r }));
  return { hours, bucket: b, from: t - hours * 3600, to: t, rows };
}

const LOGIN = msg => `<!DOCTYPE html><html lang="en"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width, initial-scale=1">
<title>Vortex Bot dashboard</title><meta name="robots" content="noindex"><link rel="icon" href="/icon-192.png">
<style>:root{color-scheme:light dark}body{margin:0;min-height:100vh;display:grid;place-items:center;font:16px/1.5 system-ui,sans-serif;background:light-dark(#f4f3f8,#0f0e15);color:light-dark(#16141d,#f1eff7)}
form{width:min(92vw,380px);display:grid;gap:12px}img{width:56px;height:56px;border-radius:14px}h1{margin:0;font-size:24px}p{margin:0;opacity:.75}
input,button{font:inherit;font-size:16px;min-height:46px;border-radius:10px;padding:0 14px;border:1px solid #8884}button{background:#7c3aed;color:#fff;border:0;cursor:pointer}.err{color:#dc3c3d;opacity:1}</style></head>
<body><form action="/login" method="post"><img src="/icon-192.png" alt=""><h1>Vortex Bot dashboard</h1><p>Open the login link from your PC, or paste the dashboard key.</p>
${msg ? `<p class="err">${msg}</p>` : ''}<input name="k" type="password" autocomplete="current-password" placeholder="Dashboard key" required><button>Open dashboard</button></form></body></html>`;

function authed(req, env) {
  const m = (req.headers.get('cookie') || '').match(/(?:^|;\s*)vk=([^;]+)/);
  if (!env.DASH_KEY || !m) return false;
  try { return safeEq(decodeURIComponent(m[1]), env.DASH_KEY); } catch { return false; }
}

export default {
  async fetch(req, env, ctx) {
    const url = new URL(req.url), p = url.pathname;
    if (p === '/api/report' && req.method === 'POST') return report(req, env, ctx);
    if (p === '/login') {
      const who = visitor(req);
      if (tooManyWrong(who)) return html(LOGIN('Too many wrong keys. Wait 15 minutes and try again.'), 429);
      // The saved login link uses GET. The form uses POST, so a typed key never ends up in the address bar.
      let k = url.searchParams.get('k') || '';
      if (req.method === 'POST') k = new URLSearchParams((await readText(req, 2048)) || '').get('k') || '';
      if (env.DASH_KEY && safeEq(k, env.DASH_KEY))
        return new Response(null, { status: 302, headers: { ...headers, location: '/', 'set-cookie': `vk=${encodeURIComponent(k)}; Max-Age=31536000; Path=/; HttpOnly; Secure; SameSite=Lax` } });
      if (k) countWrong(who);
      return html(LOGIN(k ? 'That key is not right.' : ''), 401);
    }
    if (!authed(req, env)) return p.startsWith('/api/') ? json({ error: 'login' }, 401) : html(LOGIN(''), 401);
    // Only the dashboard itself may change anything, not another website open in the same browser.
    const from = req.headers.get('origin');
    if (req.method === 'POST' && from && from !== url.origin) return json({ error: 'not allowed' }, 403);
    if (p === '/') return html(PAGE);
    if (p === '/api/status') return json(await status(env));
    if (p === '/api/history') return json(await history(env, +url.searchParams.get('h')));
    if (p === '/api/login-link') return json({ url: url.origin + '/login?k=' + encodeURIComponent(env.DASH_KEY) });
    if (p === '/api/settings' && req.method === 'POST') return saveSettings(req, env);
    if (p === '/api/test-video' && req.method === 'POST') return testAnnounce(env);
    if (p === '/api/test' && req.method === 'POST')
      return json({ ok: await notify(env, 'Test alert', 'Alerts from your Vortex Bot dashboard are working.', 3, ['bell']) });
    return new Response('Not found', { status: 404, headers });
  },
  async scheduled(event, env, ctx) {
    ctx.waitUntil(check(env));
    ctx.waitUntil(checkTikTok(env));
  },
};
