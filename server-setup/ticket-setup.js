// Creates the support channel, ticket categories and button panel, then writes the IDs the ESP32 needs.
// Called by connect-esp32.ps1. Usage: node ticket-setup.js <ids-file>   (token in VB_TOKEN, never printed)
// Never deletes anything. Safe to re-run.
const fs = require('fs');
const token = process.env.VB_TOKEN || '';
async function api(method, path, body) {
  for (;;) {
    const r = await fetch('https://discord.com/api/v10' + path, {
      method,
      headers: { Authorization: 'Bot ' + token, 'Content-Type': 'application/json', 'User-Agent': 'DiscordBot (https://discord.com, 1.0)' },
      body: body && JSON.stringify(body),
    });
    if (r.status === 429) { await new Promise(s => setTimeout(s, 250)); const w = (await r.json()).retry_after; await new Promise(s => setTimeout(s, w * 1000)); continue; }
    const text = await r.text();
    if (!r.ok) throw new Error(`${method} ${path} -> ${r.status} ${text}`);
    return text ? JSON.parse(text) : null;
  }
}
(async () => {
  const guilds = (await api('GET', '/users/@me/guilds')).filter(g => g.name === 'Vortex Studios');
  if (guilds.length !== 1) throw new Error('Could not find exactly one Vortex Studios server.');
  const guild = guilds[0].id, G = '/guilds/' + guild;
  const me = await api('GET', '/users/@me');
  const roles = await api('GET', G + '/roles');
  const channels = await api('GET', G + '/channels');
  const role = name => { const r = roles.find(r => r.name === name); if (!r) throw new Error('Missing role ' + name); return r.id; };
  const mod = role('🛡️ Moderator'), manager = role('💎 Studio Manager'), leadMod = role('🛡️ Lead Moderator');
  const plain = s => s.replace(/^[╭╮━─\s]+|[╭╮━─\s]+$/g, '');  // group names have a frame on both sides
  const ensure = async (name, type, extra) => (channels.find(c => plain(c.name) === plain(name) && c.type === type) || await api('POST', G + '/channels', { name, type, ...extra })).id;
  const VIEW = '1024', CHAT = '117760';
  const staffOnly = [
    { id: guild, type: 0, allow: '0', deny: VIEW },
    { id: mod, type: 0, allow: CHAT, deny: '0' },
    { id: manager, type: 0, allow: CHAT, deny: '0' },
    { id: leadMod, type: 0, allow: CHAT, deny: '0' },
  ];
  const info = channels.find(c => c.type === 4 && plain(c.name) === '📌 INFORMATION');
  const support = await ensure('🎫・support', 0, {
    parent_id: info && info.id, topic: 'Need help? Open a private ticket with our staff.',
    permission_overwrites: [{ id: guild, type: 0, allow: '0', deny: ((1n << 11n) | (1n << 35n) | (1n << 36n) | (1n << 38n)).toString() }],
  });
  const open = await ensure('╭━━ 🎫 TICKETS ━━╮', 4, { permission_overwrites: staffOnly });
  const archive = await ensure('╭━━ 🔒 CLOSED TICKETS ━━╮', 4, { permission_overwrites: staffOnly });

  const b = (style, label, key, emoji) => ({ type: 2, style, label, custom_id: 'open:' + key, emoji: { name: emoji } });
  const panel = {
    embeds: [{
      color: 0x7C3AED, title: '🎫 Vortex Support',
      description: 'Press a button to open a **private ticket** that only you and our staff can see.\n\n🛟 **Player Support** for help with our games\n🚨 **Report a Player** for rule breaking, with proof if you have it\n🤝 **Partnership** if you want to partner with us',
      footer: { text: 'One open ticket per person. Please do not open joke tickets.' },
    }],
    components: [{ type: 1, components: [b(1, 'Player Support', 'support', '🛟'), b(4, 'Report a Player', 'report', '🚨'), b(3, 'Partnership', 'partner', '🤝')] }],  // no Join the Team: applying is in apply-to-join (2026-12-16)
  };
  const old = (await api('GET', `/channels/${support}/messages?limit=50`)).find(m => m.author.id === me.id && m.components.length);
  if (old) await api('PATCH', `/channels/${support}/messages/${old.id}`, panel);
  else await api('POST', `/channels/${support}/messages`, panel);
  fs.writeFileSync(process.argv[2], JSON.stringify({ guild, open, archive, mod, manager }));
  console.log('Discord side ready: support channel, ticket categories and button panel.');
})().catch(e => { console.error(e.message); process.exit(1); });
