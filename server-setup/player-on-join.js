// Join question: required, every answer gives the Player role, nothing gives Developer. Usage: node player-on-join.js
// Waits (up to 30 min) for the bot token on the clipboard. Token is never saved or printed. Member roles are not changed.
const { execSync } = require('child_process');
const TITLE = 'What brings you here?';
const sleep = ms => new Promise(s => setTimeout(s, ms));
const isToken = t => /^[\w-]{20,}\.[\w-]{5,}\.[\w-]{20,}$/.test(t);
const clip = () => { try { return execSync('powershell -NoProfile -Command Get-Clipboard', { windowsHide: true }).toString().trim(); } catch { return ''; } };
let token = '';
async function api(method, path, body) {
  for (;;) {
    const r = await fetch('https://discord.com/api/v10' + path, {
      method, body: body && JSON.stringify(body),
      headers: { Authorization: 'Bot ' + token, 'Content-Type': 'application/json', 'User-Agent': 'DiscordBot (https://discord.com, 1.0)' },
    });
    if (r.status === 429) { await sleep((await r.json()).retry_after * 1000 + 250); continue; }
    const text = await r.text();
    if (!r.ok) throw new Error(`${method} ${path} -> ${r.status} ${text}`);
    return text ? JSON.parse(text) : null;
  }
}
(async () => {
  for (let i = 0; !isToken(token = clip()); i++) { if (i > 1800) throw new Error('Timed out waiting for the token.'); await sleep(1000); }
  console.log('Token received.');
  const guilds = (await api('GET', '/users/@me/guilds')).filter(g => g.name === 'Vortex Studios');
  if (guilds.length !== 1) throw new Error('Could not find exactly one Vortex Studios server.');
  const G = '/guilds/' + guilds[0].id;
  const roles = await api('GET', G + '/roles');
  const id = name => { const r = roles.find(r => r.name === name); if (!r) throw new Error('Missing role ' + name); return r.id; };
  const player = id('🎮 Player'), dev = id('🛠️ Developer');
  const now = await api('GET', G + '/onboarding');
  const plain = p => ({ ...p, options: p.options.map(({ emoji, ...o }) => ({ ...o, emoji_id: emoji?.id ?? undefined, emoji_name: emoji?.name ?? undefined, emoji_animated: emoji?.animated ?? undefined })) });
  const prompts = now.prompts.map(plain);
  const q = prompts.find(p => p.title === TITLE);
  if (!q) throw new Error(`Join question "${TITLE}" not found.`);
  let n = 1;
  const opt = (emoji_name, title, description) => ({ id: String(n++), emoji_name, title, description, role_ids: [player], channel_ids: [] });
  q.required = true;
  q.in_onboarding = true;
  q.options = [opt('🎮', 'Playing the games', 'I am here to play'), opt('💬', 'Hanging out', 'I am here for the community'), opt('🛠️', 'I make games too', 'I build on Roblox')];
  for (const p of prompts) if (p !== q) for (const o of p.options) o.role_ids = o.role_ids.filter(r => r !== dev);
  await api('PUT', G + '/onboarding', { prompts, default_channel_ids: now.default_channel_ids, enabled: now.enabled, mode: now.mode });
  const live = await api('GET', G + '/onboarding');
  const name = r => (roles.find(x => x.id === r) || {}).name;
  console.log('Onboarding on: ' + live.enabled);
  for (const p of live.prompts) console.log(`${p.title} (required: ${p.required})\n` + p.options.map(o => `   ${o.title} -> ${o.role_ids.map(name).join(', ')}`).join('\n'));
  console.log('Developer can be self-assigned: ' + live.prompts.some(p => p.options.some(o => o.role_ids.includes(dev))));
  console.log('DONE');
})().catch(e => { console.error('FAILED: ' + e.message); process.exit(1); });
