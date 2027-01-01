// Vortex Studios Discord setup. Usage: node setup.js invite | inspect | apply | auto <go-file>
// Reads the bot token from the clipboard; it is never saved or printed.
// Never deletes anything. Safe to re-run: existing roles/channels are matched by name.
const { execSync } = require('child_process');
const GUILD_NAME = 'Vortex Studios';
const fs = require('fs');
const isToken = t => /^[\w-]{20,}\.[\w-]{5,}\.[\w-]{20,}$/.test(t);
const clip = () => { try { return execSync('powershell -NoProfile -Command Get-Clipboard', { windowsHide: true }).toString().trim(); } catch { return ''; } };
const sleep = ms => new Promise(s => setTimeout(s, ms));
let token = '';
async function api(method, path, body) {
  for (;;) {
    const r = await fetch('https://discord.com/api/v10' + path, {
      method,
      headers: { Authorization: 'Bot ' + token, 'Content-Type': 'application/json', 'User-Agent': 'DiscordBot (https://discord.com, 1.0)' },
      body: body && JSON.stringify(body),
    });
    if (r.status === 429) {
      const wait = (await r.json()).retry_after;
      await new Promise(s => setTimeout(s, wait * 1000 + 250));
      continue;
    }
    const text = await r.text();
    if (!r.ok) throw new Error(`${method} ${path} -> ${r.status} ${text}`);
    return text ? JSON.parse(text) : null;
  }
}

const bits = (...n) => n.reduce((a, b) => a | (1n << BigInt(b)), 0n);
const VIEW = bits(10), SEND = bits(11), THREADS = bits(35, 36, 38), MENTION_ALL = bits(17);
const MOD = bits(1, 2, 7, 13, 22, 23, 24, 27, 34, 40); // kick, ban, audit log, messages, voice mod, nicknames, threads, timeout
const MANAGER = MOD | bits(4, 28) | MENTION_ALL;        // + channels, roles

// Highest first. [key, name, color, shown separately, permissions]
const ROLES = [
  ['founder', '🌀 TREVSTER1088', 0xF5B301, true, bits(3)],
  ['manager', '💎 Studio Manager', 0xE84393, true, MANAGER],
  ['leadmod', '🛡️ Lead Moderator', 0x1F8B4C, true, MOD],
  ['mod', '🛡️ Moderator', 0x2ECC71, true, MOD],
  ['lead', '⚡ Lead Developer', 0x8B5CF6, true, 0n],
  ['team', '🌀 Vortex Team', 0x7C3AED, true, 0n],
  ['scripter', '💻 Scripter', 0x3B82F6, false, 0n],
  ['builder', '🧱 Builder', 0xF97316, false, 0n],
  ['modeler', '🧊 3D Modeler', 0x06B6D4, false, 0n],
  ['ui', '🎨 UI Designer', 0xEC4899, false, 0n],
  ['animator', '🎬 Animator', 0xEAB308, false, 0n],
  ['vfx', '✨ VFX Artist', 0xA855F7, false, 0n],
  ['sound', '🎵 Sound Designer', 0x14B8A6, false, 0n],
  ['tester', '🧪 QA Tester', 0x84CC16, true, 0n],
  ['dev', '🛠️ Developer', 0x60A5FA, false, 0n],
  ['player', '🎮 Player', 0x94A3B8, false, 0n],
  ['pNews', '📢 Announcement Pings', 0, false, 0n],
  ['pUpdate', '🚀 Update Pings', 0, false, 0n],
  ['pPeek', '👀 Sneak Peek Pings', 0, false, 0n],
  ['pTest', '🧪 Playtest Pings', 0, false, 0n],
];

const tags = (...t) => t.map(([emoji_name, name]) => ({ emoji_name, name }));
// type: 0 text, 2 voice, 5 announcement, 15 forum. ro = only staff can post. was = default Discord name to reuse.
const LAYOUT = [
  { name: '📌 INFORMATION', ch: [
    { key: 'welcome', name: '👋・welcome', ro: 1, topic: 'Welcome to Vortex Studios!' },
    { key: 'rules', name: '📜・rules', ro: 1, topic: 'Read these before chatting.' },
    { key: 'news', name: '📢・announcements', type: 5, ro: 1, topic: 'Official studio news.' },
    { key: 'partners', name: '🤝・partnerships', ro: 1, topic: 'Want to partner with Vortex Studios? Open a Partnership ticket in the support channel.' },
  ] },
  { name: '🎮 OUR GAMES', ch: [
    { key: 'updates', name: '🚀・game-updates', type: 5, ro: 1, topic: 'Patch notes and releases.' },
    { key: 'peeks', name: '👀・sneak-peeks', ro: 1, topic: 'Early looks at what we are building.' },
    { key: 'ideas', name: '💡・suggestions', type: 15, topic: 'One idea per post. Search first, then react to ideas you like.', emoji: '👍',
      tags: tags(['🎮', 'Gameplay'], ['🗺️', 'Map'], ['🎨', 'UI'], ['✅', 'Accepted'], ['❌', 'Declined']) },
    { key: 'bugs', name: '🐛・bug-reports', type: 15, pics: 1, topic: 'Include: the game, your device, what happened, and the steps to repeat it. Screenshots or clips help. Report exploits to staff privately.', emoji: '🐛',
      tags: tags(['📱', 'Mobile'], ['🖥️', 'PC'], ['🎮', 'Console'], ['🔍', 'Investigating'], ['✅', 'Fixed']) },
  ] },
  { name: '💬 COMMUNITY', was: 'text channels', ch: [
    { key: 'general', name: '💬・general', topic: 'Talk about anything.' },
    { key: 'media', pics: 1, name: '📸・media', topic: 'Screenshots, clips and gameplay.' },
    { key: 'memes', name: '😂・memes', topic: 'Keep it clean.' },
    { key: 'bot', name: '🤖・bot-commands', topic: 'Use bots here.' },
  ] },
  { name: '🛠️ DEV HUB', ch: [
    { key: 'devchat', name: '🧠・dev-chat', topic: 'Roblox development talk.' },
    { key: 'devhelp', name: '❓・dev-help', topic: 'Stuck? Share your code or a screenshot, and what you already tried.' },
    { key: 'showcase', name: '🎨・showcase', pics: 1, topic: 'Show off your own builds, scripts, models and UI.' },
  ] },
  { name: '🔊 VOICE', was: 'voice channels', ch: [
    { key: 'lounge', name: '🎙️ Lounge', type: 2, was: 'general' },
    { key: 'gaming', name: '🎮 Gaming', type: 2 },
    { key: 'devvc', name: '🎧 Dev Session', type: 2 },
    { key: 'afk', name: '💤 AFK', type: 2 },
  ] },
  { name: '🌀 STUDIO TEAM', only: ['manager', 'lead', 'team'], ch: [
    // Removed 2026-12-25; uncomment to bring it back.
    // { key: 'roadmap', name: '🗺️・roadmap', ro: 1, topic: 'The plan for Ukishima, and who is doing what.' },
    { key: 'tnews', name: '📣・studio-announcements', ro: 1, topic: 'News for the Vortex team only.' },
    { key: 'worklog', name: '📝・work-log', ro: 1, topic: 'Press Log my work and say what you did today and how long it took.' },
    { key: 'tchat', name: '🌀・team-chat', pics: 1 },
    { key: 'tasks', pics: 1, name: '✅・tasks', topic: 'Who is doing what, and by when.' },
    { key: 'script', pics: 1, name: '💻・scripting' },
    { key: 'build', pics: 1, name: '🧱・building-and-models' },
    { key: 'art', pics: 1, name: '🎨・ui-and-art' },
    { key: 'audio', pics: 1, name: '🎵・audio-and-vfx' },
    { key: 'test', pics: 1, name: '🧪・playtesting', also: ['tester'], topic: 'Test builds and feedback.' },
    { key: 'meet', name: '📞 Team Meeting', type: 2 },
  ] },
  { name: '🛡️ STAFF', only: ['manager', 'leadmod', 'mod'], ch: [
    { key: 'snews', name: '📣・staff-announcements', ro: 1, topic: 'News for moderators and staff only.' },
    { key: 'staff', name: '🛡️・staff-chat' },
    { key: 'modlog', name: '📋・mod-log', topic: 'Warnings, timeouts and bans: who, why, and proof.' },
    { key: 'reports', name: '🚨・reports', topic: 'Messages that members reported, and what the bot did about them. Staff only.' },
    { key: 'dupdates', name: '📡・discord-updates', topic: 'Community notices from Discord.' },
  ] },
];

for (const cat of LAYOUT) cat.name = `╭━━ ${cat.name} ━━╮`;  // dividers between the groups (2026-12-20)

const PURPLE = 0x7C3AED;
const norm = s => s.toLowerCase().replace(/[^a-z0-9]/g, '');

async function main(mode) {
  if (mode === 'invite') {
    const app = await api('GET', '/applications/@me');
    console.log(`https://discord.com/oauth2/authorize?client_id=${app.id}&scope=bot&permissions=8`);
    return;
  }
  const found = (await api('GET', '/users/@me/guilds')).filter(g => g.name === GUILD_NAME);
  if (found.length !== 1) throw new Error(`Expected the bot in exactly one "${GUILD_NAME}", found ${found.length}.`);
  const G = '/guilds/' + found[0].id;
  const guild = await api('GET', G + '?with_counts=true');
  let channels = await api('GET', G + '/channels');
  const roles = await api('GET', G + '/roles');

  if (mode === 'inspect') {
    console.log(`${guild.name}: ~${guild.approximate_member_count} members, community: ${guild.features.includes('COMMUNITY')}, icon: ${!!guild.icon}`);
    console.log('ROLES', roles.sort((a, b) => b.position - a.position).map(r => `${r.name}(${r.position})`).join(', '));
    for (const c of channels) {
      const parent = channels.find(p => p.id === c.parent_id);
      console.log(`type ${c.type} | ${parent ? parent.name + ' / ' : ''}${c.name} | overwrites ${c.permission_overwrites.length} | ${c.last_message_id ? 'has messages' : 'empty'}`);
    }
    return;
  }
  if (mode !== 'apply') throw new Error('Use: invite | inspect | apply');

  const me = await api('GET', '/users/@me');
  const warnings = [];
  const attempt = async (label, fn) => { try { await fn(); console.log('ok   ' + label); } catch (e) { warnings.push(label); console.log(`FAIL ${label}: ${e.message}`); } };

  // Roles
  const R = { everyone: guild.id };
  for (const [key, name, color, hoist, perms] of ROLES) {
    const old = roles.find(r => !r.managed && norm(r.name) === norm(name));
    const body = { name, color, hoist, permissions: perms.toString(), mentionable: false };
    R[key] = (old ? await api('PATCH', `${G}/roles/${old.id}`, body) : await api('POST', G + '/roles', body)).id;
  }
  console.log(`ok   ${ROLES.length} roles`);
  await attempt('role order', () => api('PATCH', G + '/roles', ROLES.map(([key], i) => ({ id: R[key], position: ROLES.length - i }))));
  const everyone = roles.find(r => r.id === guild.id);
  await attempt('only staff can ping @everyone', () => api('PATCH', `${G}/roles/${guild.id}`, { permissions: (BigInt(everyone.permissions) & ~MENTION_ALL).toString() }));
  await attempt('Founder role for server owner', () => api('PUT', `${G}/members/${guild.owner_id}/roles/${R.founder}`));

  // Channels
  const C = {}, order = [], used = new Set();
  const match = (item, isType) => {
    const c = channels.find(c => !used.has(c.id) && isType(c.type) && (norm(c.name) === norm(item.name) || (item.was && norm(c.name) === norm(item.was))));
    if (c) used.add(c.id);
    return c;
  };
  const overwrites = (cat, ch = {}) => {
    const ow = {};
    const add = (key, allow, deny) => { const o = ow[key] ??= { id: R[key], type: 0, allow: 0n, deny: 0n }; o.allow |= allow; o.deny |= deny; };
    if (cat.only) { add('everyone', 0n, VIEW); for (const k of [...cat.only, ...(ch.also || [])]) add(k, VIEW, 0n); }
    if (ch.pics) for (const k of cat.only ? [...cat.only, ...(ch.also || [])] : ['everyone']) add(k, bits(15), 0n); // pictures are off for the server, but allowed here (2026-12-26)
    if (ch.ro) { add('everyone', 0n, SEND | THREADS); add('manager', SEND | THREADS, 0n); }
    return Object.values(ow).map(o => ({ ...o, allow: o.allow.toString(), deny: o.deny.toString() }));
  };
  for (const cat of LAYOUT) {
    const body = { name: cat.name, permission_overwrites: overwrites(cat) };
    const old = match(cat, t => t === 4);
    cat.id = (old ? await api('PATCH', '/channels/' + old.id, body) : await api('POST', G + '/channels', { ...body, type: 4 })).id;
    order.push(cat.id);
  }
  const makeChannel = async (cat, ch) => {
    const type = ch.type || 0;
    const body = { name: ch.name, parent_id: cat.id, permission_overwrites: overwrites(cat, ch) };
    if (ch.topic) body.topic = ch.topic;
    const old = match(ch, t => t === type || (type === 5 && t === 0));
    if (type === 15 && !old) { body.available_tags = ch.tags; body.default_reaction_emoji = { emoji_name: ch.emoji }; }
    if (old && old.type !== type) body.type = type;
    C[ch.key] = (old ? await api('PATCH', '/channels/' + old.id, body) : await api('POST', G + '/channels', { ...body, type })).id;
  };
  const all = LAYOUT.flatMap(cat => cat.ch.map(ch => [cat, ch]));
  // Announcement and forum channels need Community, which needs the rules and updates channels first.
  const first = ([, ch]) => ['rules', 'dupdates'].includes(ch.key);
  for (const [cat, ch] of all.filter(first)) await makeChannel(cat, ch);
  if (!guild.features.includes('COMMUNITY')) {
    await attempt('Community mode', () => api('PATCH', G, {
      features: [...guild.features, 'COMMUNITY'], rules_channel_id: C.rules, public_updates_channel_id: C.dupdates,
      verification_level: Math.max(guild.verification_level, 1), explicit_content_filter: 2, default_message_notifications: 1,
    }));
  }
  for (const x of all.filter(x => !first(x))) await attempt(x[1].name, () => makeChannel(...x));
  for (const [, ch] of all) if (C[ch.key]) order.push(C[ch.key]);
  await attempt('channel order', () => api('PATCH', G + '/channels', order.map((id, position) => ({ id, position }))));
  await attempt('AFK and join messages', () => api('PATCH', G, { afk_channel_id: C.afk, afk_timeout: 900, system_channel_id: C.general }));

  // Posts (skipped if this bot already posted there)
  const post = (key, embeds) => attempt('post in ' + key, async () => {
    const msgs = await api('GET', `/channels/${C[key]}/messages?limit=50`);
    if (!msgs.some(m => m.author.id === me.id)) await api('POST', `/channels/${C[key]}/messages`, { embeds });
  });
  const c = k => `<#${C[k]}>`;
  await post('welcome', [{
    color: PURPLE, title: '🌀 Welcome to Vortex Studios',
    description: 'We make games on Roblox. Hang out, follow development, and help shape what we build next.',
    fields: [
      { name: '🏁 Start here', value: `Read ${c('rules')}, then pick your roles in <id:customize>.` },
      { name: '🎮 Our games', value: `${c('news')} studio news\n${c('updates')} patch notes\n${c('peeks')} early looks\n${c('ideas')} share ideas\n${c('bugs')} report problems` },
      { name: '💬 Community', value: `${c('general')} chat\n${c('media')} clips and screenshots\n${c('devhelp')} get help with your own game\n${c('showcase')} show your work` },
    ],
    footer: { text: 'Vortex Studios' },
  }]);
  const rules = [
    ['🤝 Be respectful', 'No harassment, hate speech, slurs, threats or bullying.'],
    ['🧼 Keep it safe for everyone', 'No NSFW, gore or shocking content, including names and profile pictures.'],
    ['🚫 No spam or advertising', 'No flooding, mass pings, or promoting servers and games, in chat or in DMs. Your own work is welcome in the showcase channel.'],
    ['🔒 Protect privacy', 'Never share personal information, yours or anyone else\'s.'],
    ['⚠️ No scams, exploits or cheats', 'No exploit scripts, account or Robux trading, "free Robux" links or suspicious files.'],
    ['🎨 Respect creators', 'Do not post stolen or leaked assets, or claim work that is not yours.'],
    ['📂 Use the right channel', 'Check the channel topic before you post.'],
    ['🛡️ Listen to staff', 'If you disagree with a decision, message a staff member calmly instead of arguing in chat.'],
    ['📘 Follow platform rules', 'The [Discord Terms](https://discord.com/terms), [Discord Guidelines](https://discord.com/guidelines) and [Roblox Community Standards](https://en.help.roblox.com/hc/en-us/articles/203313410) apply here. You must be old enough to use Discord in your country (at least 13).'],
  ];
  await post('rules', [
    { color: PURPLE, title: '📜 Server Rules', description: rules.map(([t, d], i) => `**${i + 1}. ${t}**\n${d}`).join('\n\n') },
    { color: 0xF5B301, title: '⚖️ What happens if you break them', description: 'Warning → Timeout → Kick → Ban\nSerious cases such as scams, threats or hate speech can be an instant ban.', footer: { text: 'By staying in this server, you agree to these rules.' } },
  ]);

  // Self-assign roles for new members
  let n = 1;
  const opt = (emoji_name, title, description, role) => ({ id: String(n++), emoji_name, title, description, role_ids: [R[role]], channel_ids: [] });
  const prompt = (title, single_select, options) => ({ id: String(n++), type: 0, title, single_select, required: false, in_onboarding: true, options });
  await attempt('role picker (onboarding)', () => api('PUT', G + '/onboarding', {
    enabled: true, mode: 0,
    default_channel_ids: ['welcome', 'rules', 'news', 'updates', 'peeks', 'ideas', 'bugs', 'general', 'media', 'memes', 'bot', 'devchat', 'devhelp', 'showcase', 'partners'].map(k => C[k]).filter(Boolean),
    prompts: [
      prompt('What brings you here?', false, [opt('🎮', 'Playing the games', 'I am here to play', 'player'), opt('🛠️', 'Making games', 'I develop on Roblox', 'dev')]),
      prompt('What do you want to be pinged for?', false, [
        opt('📢', 'Announcements', 'Big studio news', 'pNews'), opt('🚀', 'Game updates', 'New releases and patches', 'pUpdate'),
        opt('👀', 'Sneak peeks', 'Early looks', 'pPeek'), opt('🧪', 'Playtests', 'Help test new builds', 'pTest')]),
    ],
  }));

  // Verify against the live server
  channels = await api('GET', G + '/channels');
  const live = await api('GET', G + '/roles');
  const ours = new Set([...order]);
  console.log(`\nLive: ${channels.length} channels, ${live.length} roles`);
  console.log('Role order:', live.sort((a, b) => b.position - a.position).map(r => r.name).join(' > '));
  console.log('Left untouched:', channels.filter(c => !ours.has(c.id)).map(c => c.name).join(', ') || 'nothing');
  console.log(warnings.length ? 'FAILED STEPS: ' + warnings.join(', ') : 'All steps succeeded.');
}

// auto: wait for the token to be copied, inspect, then apply once the go-file (argv[3]) appears.
(async () => {
  const mode = process.argv[2];
  token = clip();
  if (mode === 'auto') {
    for (let i = 0; !isToken(token) && i < 900; i++) { await sleep(1000); token = clip(); }
  }
  if (!isToken(token)) throw new Error('Clipboard does not contain a bot token. Copy it and run again.');
  if (mode !== 'auto') return main(mode);
  console.log('Token received.');
  await main('inspect');
  console.log('WAITING FOR GO');
  for (let i = 0; !fs.existsSync(process.argv[3]); i++) { if (i > 1800) throw new Error('Timed out waiting for go.'); await sleep(1000); }
  await main('apply');
})().catch(e => { console.error(e.message); process.exit(1); });
