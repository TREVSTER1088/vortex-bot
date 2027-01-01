// Shows every role separately in the member list and sets the role order. Usage: node role-order.js
// Waits (up to 30 min) for the bot token on the clipboard and for the "Vortex Bot" role to be dragged to the top,
// because Discord only lets a bot move roles below its own. Token is never saved or printed.
const { execSync } = require('child_process');
// Highest first. Skill roles sit above Vortex Team so developers show under their skill.
const ORDER = ['🌀 TREVSTER1088', '⚡ Co-Founder 1', '🔥 Co-Founder 2', '💎 Studio Manager', '🛡️ Lead Moderator', '🛡️ Moderator', '⚡ Lead Developer', '💻 Scripter', '🧱 Builder', '🧊 3D Modeler',
  '🎨 UI Designer', '🎬 Animator', '✨ VFX Artist', '🎵 Sound Designer', '🌀 Vortex Team', '🧪 QA Tester', '🤖 Vortex Bot', '🛠️ Developer', '🎮 Player',
  '📢 Announcement Pings', '🚀 Update Pings', '👀 Sneak Peek Pings', '🧪 Playtest Pings'];
const sleep = ms => new Promise(s => setTimeout(s, ms));
const isToken = t => /^[\w-]{20,}\.[\w-]{5,}\.[\w-]{20,}$/.test(t);
const clip = () => { try { return execSync('powershell -NoProfile -Command Get-Clipboard', { windowsHide: true }).toString().trim(); } catch { return ''; } };
const deadline = Date.now() + 30 * 60000;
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
  while (!isToken(token = clip())) { if (Date.now() > deadline) throw new Error('Timed out waiting for the token.'); await sleep(1000); }
  console.log('Token received.');
  const guilds = (await api('GET', '/users/@me/guilds')).filter(g => g.name === 'Vortex Studios');
  if (guilds.length !== 1) throw new Error('Could not find exactly one Vortex Studios server.');
  const G = '/guilds/' + guilds[0].id;
  const me = await api('GET', '/users/@me');
  let roles, bot;
  for (let told = false; ; await sleep(5000)) {
    roles = await api('GET', G + '/roles');
    bot = roles.find(r => r.tags && r.tags.bot_id === me.id);
    if (roles.every(r => r.id === bot.id || r.position < bot.position)) break;
    if (!told) { console.log('Waiting for the Vortex Bot role to be moved to the top.'); told = true; }
    if (Date.now() > deadline) throw new Error('Timed out waiting for the Vortex Bot role to be at the top.');
  }
  console.log('Vortex Bot role is at the top.');
  const ours = ORDER.map(n => roles.find(r => r.name === n && !r.managed));
  const missing = ORDER.filter((n, i) => !ours[i]);
  if (missing.length) console.log('Not found, skipped: ' + missing.join(', '));
  const list = ours.filter(Boolean);
  for (const r of list) if (!r.hoist) await api('PATCH', `${G}/roles/${r.id}`, { hoist: true });
  await api('PATCH', G + '/roles', list.map((r, i) => ({ id: r.id, position: list.length - i })));
  roles = (await api('GET', G + '/roles')).sort((a, b) => b.position - a.position);
  for (const r of roles) console.log(`${String(r.position).padStart(2)}  ${r.hoist ? 'separate' : '-       '}  ${r.name}`);
  console.log('DONE');
})().catch(e => { console.error('FAILED: ' + e.message); process.exit(1); });
