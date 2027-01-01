// The bot's own small "AI". It runs on the board: no internet service, no cost.
//  - topicFor() picks which question about this server someone is asking, or none.
//  - judge() decides how bad a reported message is, or that a person has to decide.
// It matches words, so it does not really understand text and can be wrong. Everything it does to someone says so.
// Test over USB: "ASK <question>", "JUDGE <message>" and "BRAINTEST".
#pragma once
#include <Arduino.h>
#include <vector>

// ---------- Answers ----------
// words: "word:points". A topic needs 3 points; the topic with the most points wins. Words of 5+ letters may have one typo.
// {name} in an answer becomes a link to the channel whose name ends in "・name".
struct Topic { const char *key, *words, *answer; };
const Topic TOPICS[] = {
  {"care", "suicide:9 suicidal:9 selfharm:9",
   "I'm only a bot, but I'm really glad you said something. Please talk to someone you trust right now. In the US you can call or text **988** any time, and if you are in danger, call your local emergency number."},
  {"mod", "moderator:3 moderators:2 mod:3 mods:2 moderate:3 apply:1 become:1 application:1 staff:1",
   "Go to {apply-to-join} and press **Apply for Moderator**. Fill in the short form and I'll DM you the answer, so keep your DMs open."},
  {"apply", "apply:3 aply:3 application:3 applications:3 applying:3 hiring:3 recruiting:3 join:1 team:2 become:1 developer:2 developers:2 dev:2 devs:2 scripter:2 builder:2 modeler:2 animator:2 artist:2 work:1",
   "Go to {apply-to-join} and press **Apply for Developer**. It takes about 2 minutes, and links to your work help a lot. I'll DM you the answer, so keep your DMs open."},
  {"pay", "paid:3 pay:3 payment:3 salary:3 paying:3 money:2 devs:1 developers:1",
   "I don't know about pay, so please ask staff. You can open a private ticket in {support}."},
  {"report", "report:4 reporting:4 reported:3 bully:3 bullying:3 bullied:3 harassing:3 harassed:3 harassment:3 threatening:3 threatened:3 racist:3 scammer:3 scammed:3 someone:1 insulting:3 breaking:1",
   "To report a message, right-click it (hold it on a phone), then **Apps → Report Message**. You can also use `/report`. Only staff see it. For anything longer, open a private ticket in {support}."},
  {"appeal", "appeal:4 unban:3 unbanned:3 unmute:3 unmuted:3 banned:2 untimeout:3 muted:3 timeout:3 warned:2 unfair:2 mistake:1",
   "If you think a punishment was wrong, open a ticket in {support} and staff will look at it. Automatic ones come from me, and I can be wrong."},
  {"bug", "bug:3 bugs:3 glitch:3 glitches:3 exploit:3 exploits:3 broken:2 crash:2 crashes:2 game:1",
   "Post bugs in {bug-reports} with the game, your device and what happened. If it's an exploit, please use a private ticket in {support} instead."},
  {"support", "support:3 ticket:4 tickets:4 contact:3 staff:2 admin:2 admins:2 mod:1 mods:2 moderators:2 online:2 help:1 talk:1",
   "Open a ticket in {support}. Only you and our staff can see it."},
  {"rules", "rules:3 rule:3 allowed:3 guidelines:3",
   "All the rules are in {rules}. Breaking them goes from a warning to a timeout, a kick and then a ban."},
  {"pictures", "gif:3 gifs:3 picture:3 pictures:3 photo:3 photos:3 image:3 images:3 screenshot:3 screenshots:3 upload:2 attach:3 files:2 post:1 send:1",
   "Pictures and GIFs are turned off in most channels. You can post pictures and clips in {showcase} and {bug-reports}."},
  {"levels", "level:3 levels:3 xp:3 rank:3 leaderboard:3 ranks:3 leveling:3",
   "You earn 15 to 25 XP for chatting, at most once a minute. There are reward roles at levels 5, 10, 20, 30 and 50. Try `/rank` and `/leaderboard`."},
  {"invites", "invite:3 invites:3 inviting:3 invited:3 friends:1 friend:1 link:1 rewards:2 reward:2",
   "Invite people with **https://discord.gg/vMtu6utgzp** or your own invite link. Only your own link counts for rewards: roles and bonus XP at 3, 5, 10, 25 and 50 invites. See yours with `/invites`."},
  {"suggest", "suggest:3 suggestion:3 suggestions:3 idea:3 ideas:3 feedback:3",
   "Use `/suggest` and write your idea. It gets its own post in {suggestions} where everyone can vote."},
  {"playtest", "playtest:3 playtests:3 playtesting:3 playtester:3 tester:3 testers:3 testing:2 test:2 early:2 game:1",
   "Press the **Playtest pings** button pinned in {sneak-peeks} and we'll ping you when there's something to try."},
  {"roles", "role:3 roles:3 pings:3 ping:2 notifications:3",
   "Pick your own roles and pings in <id:customize>. Level and invite roles are given automatically."},
  {"videos", "tiktok:3 tiktoks:3 video:2 videos:3 vids:3 social:2 socials:3 channel:1",
   "Our TikTok is **@vortex.studio_**, and every new video gets posted in {new-videos}."},
  {"games", "games:3 game:2 making:1 make:1 made:1 play:1 vortex:1 studio:1 working:1 release:2 releasing:2 released:2 update:1 updates:2 your:1 guys:1",
   "You can see our games in {game-showcase}, updates in {game-updates} and early looks in {sneak-peeks}."},
  {"group", "group:4 groups:4 goup:4 gruop:4 grup:4 grp:4 community:2 communities:2 roblox:2 join:1 link:1",
   "Our Roblox group is **VORTEX Studios HQ**. Open this link and press Join: https://www.roblox.com/share/g/147640960"},
  {"devhelp", "script:3 scripting:3 scripts:3 luau:3 lua:3 coding:3 code:2 blender:3 modeling:3 building:2 animation:2 learn:1 roblox:1 studio:1",
   "I can't help with that myself, but people in {dev-help} can. Share your code or a screenshot and what you already tried."},
  {"owner", "owner:3 owns:3 founder:3 cofounder:3 founders:3 boss:2 created:1 server:1",
   "Vortex Studios is run by the Founder and Co-Founders. You can see them at the top of the member list. To reach them, open a ticket in {support}."},
  {"about", "vortex:2 studios:2 studio:1 server:3 discord:1 about:2",
   "Vortex Studios is a studio that makes Roblox games, and this is our server. Read {rules}, say hi in {general}, and see our games in {game-showcase}."},
  {"help", "help:3 commands:3 command:3 bot:2 ai:2 can:1 do:1 you:1 who:1 are:1 made:1 homework:-9",
   "I'm Vortex Bot, a small AI that answers questions about this server. Ask me about applying, our Roblox group, rules, levels, invites, tickets, playtests or reporting someone. Commands: `/report` `/suggest` `/rank` `/leaderboard` `/invites`."},
  {"hello", "hi:3 hello:3 hey:3 yo:3 sup:3",
   "Hi! 👋 Ask me anything about this server, like how to apply, open a ticket or earn levels."},
  {"thanks", "thanks:3 thank:3 thx:3 ty:3", "You're welcome! 💜"},
};
const int NTOPICS = sizeof TOPICS / sizeof TOPICS[0];
const char *const NO_ANSWER = "I can only answer questions about this server. Try asking how to apply, report someone, open a ticket or earn levels.";
const char *const MOD_CLOSED = "Moderator applications are closed right now. Keep an eye on {apply-to-join} for when they open again.";

inline std::vector<String> wordsOf(const String &text) {
  std::vector<String> out;
  String w;
  for (size_t i = 0; i <= text.length() && out.size() < 60; i++) {
    char c = i < text.length() ? tolower(text[i]) : ' ';
    if (c == '<') {  // a mention, channel or emoji: not words
      int end = text.indexOf('>', i);
      if (end > 0) { i = end; c = ' '; }
    }
    if (c == '\'' || (uint8_t)c >= 0x80) continue;
    if (isalnum((uint8_t)c)) w += c;
    else if (w.length()) { out.push_back(w); w = ""; }
  }
  return out;
}
inline bool oneTypo(const String &a, const String &b) {  // one letter wrong, missing, extra or swapped with its neighbour
  int la = a.length(), lb = b.length();
  if (la < 5 || lb < 5 || abs(la - lb) > 1) return false;
  int i = 0, x = la - 1, y = lb - 1;
  while (i < la && i < lb && a[i] == b[i]) i++;
  while (x >= i && y >= i && a[x] == b[y]) { x--; y--; }
  if (x - i <= 0 && y - i <= 0) return true;
  return la == lb && x - i == 1 && a[i] == b[y] && a[x] == b[i];
}
template <typename F> void eachWord(const Topic &t, F f) {
  String all = t.words;
  for (int from = 0; from < (int)all.length();) {
    int to = all.indexOf(' ', from);
    if (to < 0) to = all.length();
    int colon = all.indexOf(':', from);
    f(all.substring(from, colon), (int)all.substring(colon + 1, to).toInt());
    from = to + 1;
  }
}
inline int topicFor(const String &text) {  // -1 = not a question about this server
  int score[NTOPICS] = {};
  std::vector<String> seen;
  for (auto &w : wordsOf(text)) {
    bool again = false;
    for (auto &s : seen) again = again || s == w;
    if (again) continue;
    seen.push_back(w);
    bool exact = false;
    for (int t = 0; t < NTOPICS; t++) eachWord(TOPICS[t], [&](const String &k, int p) { if (k == w) { score[t] += p; exact = true; } });
    if (exact || w.length() < 5) continue;
    for (int t = 0; t < NTOPICS; t++) {
      int best = 0;
      eachWord(TOPICS[t], [&](const String &k, int p) { if (p > best && oneTypo(k, w)) best = p; });
      score[t] += best;
    }
  }
  int best = -1;
  for (int t = 0; t < NTOPICS; t++) if (score[t] >= 3 && (best < 0 || score[t] > score[best])) best = t;
  return best;
}

// ---------- Judging a reported message ----------
// Level 0 = leave it to a person. The higher the level, the longer the punishment.
const int NLEVELS = 6;
const long LEVEL_MINUTES[NLEVELS] = {0, 10, 60, 1440, 10080, -1};  // -1 = ban
const char *const LEVEL_TEXT[NLEVELS] = {"nothing", "10 minute timeout", "1 hour timeout", "1 day timeout", "7 day timeout", "ban"};
struct Bad { uint8_t level; const char *why, *phrases; };  // phrases match whole words, with an optional s at the end
const Bad BADS[] = {
  {5, "sexual content about children", "send child porn|sell child porn|selling child porn|trade child porn|trading child porn|buy child porn|buying child porn"},
  {5, "calling for violence against a group", "gas the jews|kill all jews|kill all blacks|kill all black people|kill all gays|kill all gay people|kill all muslims|kill all trans|kill all trans people"},
  {4, "asking for sexual pictures", "send nudes|send me nudes|send your nudes|send me your nudes|show me your boobs|show me your tits|send feet pics|send me feet pics"},
  {4, "threatening to find or expose someone", "i know where you live|i know where u live|i will dox you|i will dox u|ill dox you|ill dox u|im gonna dox you|im gonna dox u|i have your ip|i have ur ip|leak your address|leak ur address|swat you|swat u"},
  {3, "telling someone to hurt themselves", "kys|kill yourself|kill urself|kill ur self|kill your self|hang yourself|hang urself|cut yourself|cut urself|slit your wrists|neck yourself|you should die|u should die|go die|hope you die|hope u die"},
  {3, "a hateful slur", "nigger|nigga|faggot|fag|kike|chink|spic|wetback|tranny|gook|heil hitler|sieg heil"},
  {2, "a serious insult", "cunt|whore|slut|retard|retarded|everyone hates you|everyone hates u|nobody likes you|nobody likes u"},
  {1, "insulting someone", "fuck you|fuck u|fuck off|fuk you|fuk u|stfu|gtfo|shut the fuck up|piece of shit|dumbass|asshole|bitch|suck my dick|you suck|u suck"},
};
const char *const MAYBE_THREAT = "kill you|kill u|beat you up|beat u up|find you|hurt you|hurt u";  // could be about a game, so a person decides
struct Verdict { int level = 0; String why; };

inline String plain(const String &text, int keep) {  // " like this ": no signs, l3tters fixed, stretched words shortened to `keep` letters
  String s = " ", single;
  std::vector<String> list;
  String w;
  for (size_t i = 0; i <= text.length(); i++) {
    char c = i < text.length() ? tolower(text[i]) : ' ', next = i + 1 < text.length() ? text[i + 1] : ' ';
    if (c == '\'' || c == '*' || (uint8_t)c >= 0x80) continue;
    bool inside = w.length() || isalpha((uint8_t)next);
    if (inside) switch (c) {
      case '0': c = 'o'; break;
      case '1': c = 'i'; break;
      case '3': c = 'e'; break;
      case '4': case '@': c = 'a'; break;
      case '5': case '$': c = 's'; break;
      case '7': c = 't'; break;
      case '!': if (isalpha((uint8_t)next)) c = 'i'; break;
    }
    if (isalnum((uint8_t)c)) {
      int n = w.length(), same = 0;
      while (same < n && w[n - 1 - same] == c) same++;
      bool stretched = false;  // is this run 3 or longer in the original?
      if (same >= keep) stretched = true;
      if (!stretched || keep == 99) w += c;
    } else if (w.length()) { list.push_back(w); w = ""; }
  }
  for (size_t i = 0; i < list.size(); i++) {  // "k y s" -> "kys"
    if (list[i].length() == 1) { single += list[i]; if (i + 1 < list.size()) continue; }
    if (single.length()) {
      if (single.length() >= 3) s += single + " ";
      else for (size_t k = 0; k < single.length(); k++) s += String(single[k]) + " ";
      single = "";
    }
    if (list[i].length() > 1) s += list[i] + " ";
  }
  return s;
}
inline bool hasPhrase(const String &text, const char *phrases) {
  String all = phrases;
  for (int from = 0; from < (int)all.length();) {
    int to = all.indexOf('|', from);
    if (to < 0) to = all.length();
    String p = " " + all.substring(from, to);
    if (text.indexOf(p + " ") >= 0 || text.indexOf(p + "s ") >= 0) return true;
    from = to + 1;
  }
  return false;
}
inline Verdict judge(const String &text) {
  Verdict v;
  // Stretched words are tried with two letters and with one ("kyyys", "niggggger"). One letter is only used for words
  // that really were stretched, because the country Niger must not look like a slur.
  String two = plain(text, 2), one;
  bool stretched = false;
  for (size_t i = 2; i < text.length(); i++) if (isalpha((uint8_t)text[i]) && tolower(text[i]) == tolower(text[i - 1]) && tolower(text[i]) == tolower(text[i - 2])) stretched = true;
  if (stretched) one = plain(text, 1);
  int serious = 0;
  for (auto &b : BADS) {
    if (!hasPhrase(two, b.phrases) && !(stretched && hasPhrase(one, b.phrases))) continue;
    if (b.level >= 3) serious++;
    if (b.level > v.level) v.level = b.level;
    v.why += (v.why.length() ? ", " : "") + String(b.why);
  }
  String low = text;
  low.toLowerCase();
  bool link = low.indexOf("http") >= 0 && low.indexOf("https://discord.com/") < 0 && low.indexOf("https://discord.gift/") < 0;
  if (link && (low.indexOf("free nitro") >= 0 || low.indexOf("nitro for free") >= 0 || low.indexOf("free robux") >= 0 || low.indexOf("steam gift") >= 0)) {
    serious++;
    if (v.level < 4) v.level = 4;
    v.why += (v.why.length() ? ", " : "") + String("a scam link");
  }
  if (serious >= 2 && v.level == 3) v.level = 4;  // for example a slur and telling someone to hurt themselves
  if (!v.level && hasPhrase(two, MAYBE_THREAT)) v.why = "this may be a threat, or only talk about a game";
  return v;
}

struct BrainCase { const char *text, *want; };
const BrainCase ASK_CASES[] = {
  {"how do i apply to be a dev?", "apply"}, {"how can I become a moderator", "mod"}, {"how do i aply for develper", "apply"},
  {"what are the rules", "rules"}, {"how do i get roles", "roles"}, {"what is 1 + 1", ""}, {"whats the capital of france", ""},
  {"someone is bullying me", "report"}, {"how do i report someone", "report"}, {"how do levels work", "levels"},
  {"why cant i send gifs", "pictures"}, {"how do i open a ticket", "support"}, {"what games do you make", "games"},
  {"who is the owner", "owner"}, {"what is this server", "about"}, {"tell me a joke", ""}, {"write me an essay about dogs", ""},
  {"how do i invite my friends", "invites"}, {"what can you do", "help"}, {"do devs get paid", "pay"}, {"hello", "hello"},
  {"is any staff online", "support"}, {"how do i playtest your game", "playtest"}, {"i got banned unfairly how do i appeal", "appeal"},
  {"are mods online", "support"}, {"how do i get unmuted", "appeal"}, {"can you help me with my homework", ""}, {"who made you", "help"}, {"who won the game last night", ""}, {"solve 5 x 7", ""}, {"how do i join the roblox group", "group"}, {"how do i join the goup", "group"}, {"whats the rbolox group link", "group"}, {"can i join your group", "group"}, {"do you have a roblox group", "group"}, {"how do i join the team", "apply"}, {"what is the best roblox game", ""}, {"how do i make a roblox script", "devhelp"}, {"where can i play your roblox game", "games"}, {"i found a bug in the game", "bug"}, {"i have an idea for the game", "suggest"},
};
struct JudgeCase { const char *text; int want; };
const JudgeCase JUDGE_CASES[] = {
  {"hi how are you", 0}, {"gg that was fun", 0}, {"i will kill you in the arena", 0}, {"I live in Niger", 0}, {"nice skills", 0},
  {"assassin class is good", 0}, {"stfu", 1}, {"FUCK YOU", 1}, {"you are such a wh0re", 2}, {"kys", 3}, {"K Y S", 3}, {"kyyyys!", 3},
  {"k!ll yourself", 3}, {"go kys you retard", 3}, {"i know where you live", 4}, {"send me nudes", 4},
  {"FREE NITRO https://dlscord-gift.example", 4}, {"free nitro at school lol", 0}, {"kill all gay people", 5}, {"i killed yourself clone", 0}, {"coon hunting", 0}, {"dont pay for nitro", 0},
};
