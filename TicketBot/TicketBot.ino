// Vortex Studios bot for ESP32 (WROOM-32): ticket buttons, welcome messages, slash commands, server lockdown, dev and moderator applications, levels.
// Build with the "Minimal SPIFFS (1.9MB APP with OTA)" partition scheme (min_spiffs): two firmware slots, so
// update-board.ps1 can load new firmware over USB while the bot runs (no BOOT button), and the XP list lives in LittleFS.
// No secrets in this file: Wi-Fi, token and IDs arrive over USB serial as "CFG {json}" and are stored in flash.
#include <WiFi.h>
#include <HTTPClient.h>
#include <NetworkClientSecure.h>
#include <WebSocketsClient.h>
#include <ArduinoJson.h>
#include <Preferences.h>
#include <LittleFS.h>
#include <SD_MMC.h>
#include <esp_vfs_fat.h>
#include <sdmmc_cmd.h>
#include <driver/sdmmc_host.h>
#include <Update.h>
#include <esp_ota_ops.h>
#include <mbedtls/sha256.h>
#include <algorithm>
#include <deque>
#include <vector>
#include "commands.h"
#include "questions.h"
#include "roadmap.h"
#include "brain.h"

extern const uint8_t crtStart[] asm("_binary_x509_crt_bundle_start");
extern const uint8_t crtEnd[] asm("_binary_x509_crt_bundle_end");

const int LED = 2;
const uint32_t PURPLE = 0x7C3AED, GREY = 0x64748B, RED = 0xDC2626, GREEN = 0x16A34A;

// Gateway intent for new members. It must be switched on in the Discord Developer Portal (Server Members Intent).
const uint32_t INTENT_MEMBERS = 1 << 1, INTENT_MESSAGES = 1 << 9, INTENT_INVITES = 1 << 6;  // messages: only who wrote and where, not what (no content intent)
const uint64_t P_KICK = 1ULL << 1, P_BAN = 1ULL << 2, P_ADMIN = 1ULL << 3, P_MESSAGES = 1ULL << 13, P_VIEW = 1ULL << 10, P_TIMEOUT = 1ULL << 40;

struct TicketType { const char *key, *title, *ask; };
const TicketType TYPES[] = {
  {"support", "🛟 Player Support", "Which game is this about, and what do you need help with?"},
  {"report", "🚨 Report a Player", "Send their Roblox username, what happened, and any screenshots or clips."},
  {"partner", "🤝 Partnership", "What is your server, group or studio called? Send a link, how many members it has, and what kind of partnership you have in mind."},
  {"join", "🧑‍💻 Join the Team", "Which role are you interested in? Share examples of your work."},
  {"apply", "📝 Application Chat", "Staff would like to talk about your application. Please answer their questions here."},
};

// Dev applications. A role is found by the end of its name, so the emoji in front does not matter.
struct Skill { const char *key, *label, *emoji, *roleEnd; };
const Skill SKILLS[] = {
  {"scripter", "Scripter", "💻", " Scripter"},
  {"builder", "Builder", "🧱", " Builder"},
  {"modeler", "3D Modeler", "🧊", " 3D Modeler"},
  {"animator", "Animator", "🎬", " Animator"},
  {"ui", "UI Designer", "🎨", " UI Designer"},
  {"other", "Something else (VFX, audio...)", "✨", nullptr},
};
const int NSKILLS = sizeof SKILLS / sizeof SKILLS[0];
const uint32_t PANEL_VERSION = 1;
// Each person has a separate record for each kind of application, so a dev deny doesn't block applying as a moderator.
enum : uint8_t { DEV_APP = 0, MOD_APP = 1 };
const uint32_t RETRY_SECONDS[2] = {3 * 86400, 3600};  // wait after a deny: dev 3 days, moderator 1 hour
struct App { uint64_t user; uint32_t until; uint8_t state, kind; };  // state 1 = waiting, 2 = denied (until = when they may apply again)
const int MAX_APPS = 40;
App apps[MAX_APPS];
// Two staff channels: appsId = developer applications (owners and Lead Developer), modAppsId = moderator ones (owners, Studio Manager, Lead Moderator, Moderator).
String leadModRole, leadDevRole, modAppsId;
String applyId, appsId, teamChatId, teamRole, devRole, skillRole[NSKILLS];
// The co-founders' roles carry their online names, so they are found by ID. Renaming them is safe.
const String CO_FOUNDER_ROLES[] = {"CO_FOUNDER_ROLE_ID_1", "CO_FOUNDER_ROLE_ID_2"};
// Moderator applications can be opened and closed from the dashboard; the answer comes back with each report.
bool modOpen = true, panelDirty = false;

// Levels: 15-25 XP per message, at most one message every 60 seconds per person. Level n -> n+1 needs 5n² + 50n + 100 XP.
struct Rec { uint64_t id; uint32_t xp, last; };  // last = when they last earned XP (seconds since start, not saved)
const int MAX_XP = 2000, NTIERS = 5;
const int TIER_LEVEL[NTIERS] = {5, 10, 20, 30, 50};
const char *TIER_NAME[NTIERS] = {"🥉 Level 5", "🥈 Level 10", "🥇 Level 20", "💎 Level 30", "👑 Level 50"};
const uint32_t TIER_COLOR[NTIERS] = {0xCD7F32, 0xC0C0C0, 0xFACC15, 0x38BDF8, 0xF472B6};
std::vector<Rec> xpList;
struct LevelUp { String user, channel; int level, before; };
std::deque<LevelUp> levelUps;
String levelsId, tierRole[NTIERS];
bool fsOk = false, xpDirty = false;
uint32_t lastSave = 0;

// Invites (2026-12-22): who invited who, and a role plus bonus XP at each step. To change the rewards, edit these four lists.
const int NINV = 5;
const int INV_NEED[NINV] = {3, 5, 10, 25, 50};
const char *INV_NAME[NINV] = {"📨 3 Invites", "💌 5 Invites", "🚀 10 Invites", "🔥 25 Invites", "🌟 50 Invites"};
const uint32_t INV_COLOR[NINV] = {0x60A5FA, 0xF472B6, 0x2DD4BF, 0xF97316, 0xFDE047};
const int INV_XP[NINV] = {100, 250, 500, 1500, 3000};
struct Inv { String code, name; uint64_t by; int uses, max; uint32_t exp, gone; bool bot; };  // gone = when it was deleted (millis)
struct __attribute__((packed)) InvRec { uint64_t who, by; uint8_t here; };  // by 0 = counts for nobody
struct InvPaid { uint64_t id; int32_t tier; };  // the highest reward someone got, so none is given twice
String inviteLogId, invRole[NINV];
struct Coming { String id, name; uint32_t at; bool left; uint8_t tries; };

// Leave log (2026-12-23): everyone who left, newest last, in LittleFS. Only the owner can read it, with /leaves and the passcode.
struct __attribute__((packed)) LeaveRec { uint64_t id; uint32_t at; char name[36]; };
const int MAX_LEAVES = 500, LEAVES_PAGE = 25;

struct Config { String ssid, pass, token, guild, open, archive, mod, manager; } cfg;
struct Ticket { uint64_t user, channel; };
const int MAX_TICKETS = 45;  // a Discord category holds 50 channels
Ticket tickets[MAX_TICKETS];
uint32_t counter = 0;

struct Action {
  String id, token, custom, user, name, channel, channelName;
  bool staff = false, manager = false, team = false;
  bool testPings = false;  // has the Playtest Pings role
  bool devDecider = false;  // may answer developer applications: the owner, Co-Founders and Lead Developers
  bool modDecider = false;  // may answer moderator applications: the owner, Co-Founders and Lead Moderators
  bool boss = false;     // may assign roadmap tasks: the owner and Co-Founders
  std::vector<String> picks;  // what they chose in a menu
  int topPos = 0;        // position of their highest role in the role list
  uint64_t perms = 0;
  // slash commands only
  String command, target, targetName, text;
  // forms and buttons on messages
  String form, message, joined;
  long number = -1;
  bool targetHere = false, targetStaff = false;
  // a reported message: its text, where it is and how many files it has
  String quote, quoteId, quoteChannel, link;
  int quoteFiles = 0;
  bool targetBot = false;
};
std::deque<Action> actions;
struct Ask { String channel, message, user, text; };  // someone mentioned the bot
std::deque<Ask> asks;
String reportsId;
struct Place { const char *name; String id; };  // channels the answers link to
Place places[] = {{"apply-to-join", ""}, {"support", ""}, {"bug-reports", ""}, {"rules", ""}, {"showcase", ""}, {"suggestions", ""}, {"sneak-peeks", ""},
                  {"new-videos", ""}, {"game-showcase", ""}, {"game-updates", ""}, {"dev-help", ""}, {"general", ""}};
std::deque<String> joins;

// Lockdown: what was hidden is saved in flash before anything changes, so an unlock can always restore it.
enum : uint8_t { OPEN, LOCKING, LOCKED, UNLOCKING };
struct Hidden { uint64_t channel, id; };  // an overwrite of a channel, or channel 0 = the role's server-wide permission
std::vector<Hidden> hidden, failed;
std::deque<uint64_t> lockQueue;
uint8_t lockState = OPEN;
int lockTries = 0, wrongCodes = 0;
bool lockResume = false;  // restarted halfway: the role step may not have happened
uint32_t codeWait = 0;
Action lockAction;

// Raid protection: locks the server by itself, only when it is clearly a raid. Any one of these is enough:
//  - many people join within a few seconds
//  - a burst of messages spread over several channels (other bots and webhooks count too)
//  - a burst of messages from people who only just joined, while several more are joining
// Times come from Discord, not from this board, so events that pile up while it is busy cannot look like a raid.
const int RAID_JOINS = 8, RAID_MSGS = 25, RAID_CHANNELS = 3, RAID_NEW_MSGS = 10, RAID_NEW_JOINS = 4;  // example values, set your own
const int64_t RAID_JOIN_MS = 15000, RAID_MSG_MS = 8000, RAID_NEW_MS = 300000;
struct RaidMsg { int64_t at; uint64_t channel; bool fresh; };
struct RaidWatch {
  std::deque<int64_t> came;
  std::deque<RaidMsg> msgs;
  void clear() { came.clear(); msgs.clear(); }
  String joined(int64_t at) {  // returns why it is a raid, or ""
    came.push_back(at);
    if ((int)came.size() > RAID_JOINS) came.pop_front();
    return (int)came.size() == RAID_JOINS && at - came.front() <= RAID_JOIN_MS ? String(RAID_JOINS) + " people joined within 20 seconds" : String("");
  }
  String message(int64_t at, uint64_t channel, bool fresh) {
    msgs.push_back({at, channel, fresh});
    if ((int)msgs.size() > RAID_MSGS) msgs.pop_front();
    int n = 0, news = 0, recent = 0;
    std::vector<uint64_t> where;
    for (auto &m : msgs) if (at - m.at <= RAID_MSG_MS) {
      n++;
      if (m.fresh) news++;
      if (std::find(where.begin(), where.end(), m.channel) == where.end()) where.push_back(m.channel);
    }
    for (int64_t j : came) if (at - j <= 60000) recent++;
    if (n >= RAID_MSGS && (int)where.size() >= RAID_CHANNELS) return String(n) + " messages in " + String((int)where.size()) + " channels within 10 seconds";
    if (news >= RAID_NEW_MSGS && recent >= RAID_NEW_JOINS) return String(news) + " messages within 10 seconds from people who had just joined";
    return "";
  }
} raid;
String raidWhy, lockWhy;  // raidWhy = a raid was seen and the lock still has to happen; lockWhy = goes in the mod-log
int raidTries = 0;
uint32_t raidWait = 0;

Preferences prefs;
NetworkClientSecure tls;
HTTPClient http;
WebSocketsClient ws;
String appId, line, generalId, welcomeId, rulesId, modlogId, ownerId;
String ideasId, peeksId, testPingRole;  // suggestions forum, sneak-peeks, Playtest Pings
String workLogId, ownersId;  // work-log, and owners-chat for the weekly summary
bool hasRole(JsonObject member, const String &role);
bool isCoFounder(JsonObject member);
// Welcomes go to 👋・welcome; general is only the fallback if that channel is missing.
const String &welcomeTo() { return welcomeId.length() ? welcomeId : generalId; }
bool ready = false, acked = true, started = false, identified = false;
long seq = -1;

// Dashboard: every minute the board posts its state to the dashboard site (Cloudflare), which raises the alarm when reports stop.
NetworkClientSecure dashTls;
HTTPClient dashHttp;
String dashUrl, dashKey, bootWhy;
uint32_t lastReport = 0, lastCounts = 0, beatSent = 0, pingMs = 0, gwDrops = 0, wifiDrops = 0;
uint32_t lastGoodReport = 0, reportFails = 0, reportSkips = 0;  // failed/skipped since the last report that got through
int lastFailCode = 0;
bool stuckRestartOk = true;  // one self-restart for stuck reports, then wait for a report to get through again
uint32_t msgsSince = 0, joinsSince = 0, leavesSince = 0, cmdsSince = 0;  // since the last report that got through
long members = -1, presence = -1;
// Why the board last restarted itself. Kept in RTC memory, which survives a restart but not a power cut.
RTC_NOINIT_ATTR uint32_t whyMagic;
RTC_NOINIT_ATTR char whyText[40];
void restartFor(const char *why) {
  strlcpy(whyText, why, sizeof whyText);
  whyMagic = 0x57485921;
  delay(200);
  ESP.restart();
}
uint32_t intents = INTENT_MESSAGES | INTENT_INVITES, beatEvery = 0, lastBeat = 0, lastReady = 0, lastWarm = 0, lastWelcome = 0, lastStart = 0, backoff = 5000;
int refused = 0, startTries = 0;
#include "screen.h"  // down here because it reads "ready"

// ---------- Discord REST ----------
String urlEncode(const String &s, size_t limit) {
  String out;
  for (size_t i = 0; i < s.length();) {
    size_t n = 1;  // keep multi-byte characters whole
    while (i + n < s.length() && ((uint8_t)s[i + n] & 0xC0) == 0x80) n++;
    String piece;
    for (size_t k = 0; k < n; k++) {
      uint8_t c = s[i + k];
      if (isalnum(c)) piece += (char)c;
      else { char b[4]; snprintf(b, sizeof b, "%%%02X", c); piece += b; }
    }
    if (out.length() + piece.length() > limit) break;
    out += piece;
    i += n;
  }
  return out;
}

int call(const char *method, const String &path, JsonDocument *body = nullptr, JsonDocument *out = nullptr, JsonDocument *filter = nullptr, const String &reason = "") {
  String payload;
  if (body) serializeJson(*body, payload);
  for (int tries = 0; tries < 3; tries++) {
    if (!http.begin(tls, "https://discord.com/api/v10" + path)) return -1;
    http.setUserAgent("DiscordBot (https://discord.com, 1.0)");
    http.addHeader("Authorization", "Bot " + cfg.token);
    if (body) http.addHeader("Content-Type", "application/json");
    if (reason.length()) http.addHeader("X-Audit-Log-Reason", urlEncode(reason, 480));
    int code = http.sendRequest(method, payload);
    if (code <= 0) {  // dropped keep-alive connection: reconnect once or twice
      http.end();
      tls.stop();
      continue;
    }
    String text;
    if (code != 204) text = http.getString();  // 204 has no body: getString() would wait until the connection closes
    http.end();
    if (code == 429) {
      JsonDocument limit;
      deserializeJson(limit, text);
      float wait = limit["retry_after"] | 1.0f;
      if (wait > 10) return code;
      delay(wait * 1000 + 200);
      continue;
    }
    if (code >= 400) Serial.printf("HTTP %d %s: %s\n", code, method, text.substring(0, 200).c_str());
    if (out) {
      DeserializationError bad = filter && code < 400 ? deserializeJson(*out, text, DeserializationOption::Filter(*filter)) : deserializeJson(*out, text);
      if (bad && code < 400) { Serial.printf("JSON %s\n", bad.c_str()); return -1; }
    }
    return code;
  }
  Serial.printf("HTTP failed %s\n", method);
  return -1;
}

bool respond(const Action &a, JsonDocument &body) {
  int code = call("POST", "/interactions/" + a.id + "/" + a.token + "/callback", &body);
  return code >= 200 && code < 300;
}
void whisper(const Action &a, const String &text) {  // only the clicker sees it
  JsonDocument d;
  d["type"] = 4;
  d["data"]["content"] = text;
  d["data"]["flags"] = 64;
  respond(a, d);
}
bool think(const Action &a) {  // buys 15 minutes to answer with editReply(); only the user sees it
  JsonDocument d;
  d["type"] = 5;
  d["data"]["flags"] = 64;
  return respond(a, d);
}
void editReply(const Action &a, const String &text) {
  JsonDocument d;
  d["content"] = text.substring(0, 1900);
  d["components"].to<JsonArray>();
  d["allowed_mentions"]["parse"].to<JsonArray>();
  call("PATCH", "/webhooks/" + appId + "/" + a.token + "/messages/@original", &d);
}
void button(JsonArray row, int style, const String &label, const String &id, const char *emoji, bool disabled = false) {
  JsonObject b = row.add<JsonObject>();
  b["type"] = 2;
  b["style"] = style;
  b["label"] = label;
  b["custom_id"] = id;
  if (emoji) b["emoji"]["name"] = emoji;
  if (disabled) b["disabled"] = true;
}
JsonArray buttonRow(JsonVariant parent) {
  JsonObject row = parent["components"].add<JsonObject>();
  row["type"] = 1;
  return row["components"].to<JsonArray>();
}
void overwrite(JsonArray list, const String &id, int type, const char *allow, const char *deny) {
  JsonObject o = list.add<JsonObject>();
  o["id"] = id;
  o["type"] = type;
  o["allow"] = allow;
  o["deny"] = deny;
}
// 1024 = view channel. 117760 = view, send, embed links, attach files, read history.
void privateTo(JsonArray list) {
  overwrite(list, cfg.guild, 0, "0", "1024");
  overwrite(list, cfg.mod, 0, "117760", "0");
  overwrite(list, cfg.manager, 0, "117760", "0");
  if (leadModRole.length()) overwrite(list, leadModRole, 0, "117760", "0");
}
bool postEmbed(const String &channel, const String &text, uint32_t color) {
  if (!channel.length()) return false;
  JsonDocument m;
  m["allowed_mentions"]["parse"].to<JsonArray>();
  JsonObject e = m["embeds"].add<JsonObject>();
  e["color"] = color;
  e["description"] = text;
  return call("POST", "/channels/" + channel + "/messages", &m) == 200;
}

// ---------- Micro SD card (2026-12-20) ----------
// The bot's ESP32 sits on a SunFounder-style camera extension board with a micro SD slot: clk 14, cmd 15, data 2.
// Nothing is stored on it yet (it is there for later). To use it: if (sdOpen()) { ...SD_MMC.open("/file")...; sdClose(); }
// It is closed in between to save memory, and because data pin 2 is also the blue light, which should stay off.
// Never talk to the card over SPI: it then stays stuck in that mode until it loses power.
uint32_t sdSizeMB = 0, sdFreeMB = 0;  // 0 = no card, or not readable
bool sdOpen() {
  pinMode(LED, INPUT);
  SD_MMC.setPins(14, 15, 2);
  return SD_MMC.begin("/sdcard", true, false, 20000, 3);
}
void sdClose() {
  SD_MMC.end();
  pinMode(LED, OUTPUT);
  digitalWrite(LED, LOW);
}
bool sdCheck() {
  bool ok = sdOpen();
  sdSizeMB = ok ? SD_MMC.totalBytes() >> 20 : 0;
  sdFreeMB = ok ? (SD_MMC.totalBytes() - SD_MMC.usedBytes()) >> 20 : 0;
  sdClose();
  return ok;
}
bool sdWriteTest() {  // writes 64 KB, reads it back and removes it
  if (!sdOpen()) { sdClose(); return false; }
  static uint8_t buf[1024];
  const char *name = "/vortex-test.tmp";
  bool ok = true;
  uint32_t t = millis();
  File f = SD_MMC.open(name, "w");
  for (int i = 0; i < 64 && ok; i++) {
    for (int k = 0; k < 1024; k++) buf[k] = (uint8_t)(i * 31 + k * 7);
    ok = f && f.write(buf, sizeof buf) == sizeof buf;
  }
  if (f) f.close();
  f = SD_MMC.open(name, "r");
  ok = ok && f && f.size() == 65536;
  for (int i = 0; i < 64 && ok; i++) {
    ok = f.read(buf, sizeof buf) == sizeof buf;
    for (int k = 0; k < 1024 && ok; k++) ok = buf[k] == (uint8_t)(i * 31 + k * 7);
  }
  if (f) f.close();
  bool removed = SD_MMC.remove(name);
  Serial.printf("SD test: write and read back %s, test file %s, %lu ms\n", ok ? "OK" : "FAILED", removed ? "removed" : "NOT removed", (unsigned long)(millis() - t));
  sdClose();
  return ok && removed;
}
// "SDFORMAT ERASE" over USB. Only erases a card the bot can't read, or one left with 512-byte clusters; a working one is left alone.
// SD_MMC.begin() can format too, but with 512-byte clusters: that takes very long on a big card and makes it slow. This uses 64 KB.
int sdClusterSectors(sdmmc_card_t *card) {  // from the card's first partition; 0 = could not read it
  uint8_t *b = (uint8_t *)heap_caps_malloc(512, MALLOC_CAP_DMA);
  int n = 0;
  if (b && sdmmc_read_sectors(card, b, 0, 1) == ESP_OK) {
    uint32_t start = b[454] | b[455] << 8 | b[456] << 16 | (uint32_t)b[457] << 24;
    bool direct = (b[0] == 0xEB || b[0] == 0xE9) && b[11] == 0 && b[12] == 2;  // no partition table
    if (direct || sdmmc_read_sectors(card, b, start, 1) == ESP_OK) n = b[13];
  }
  free(b);
  return n;
}
void sdFormat() {
  uint32_t t = millis();
  pinMode(LED, INPUT);
  sdmmc_host_t host = SDMMC_HOST_DEFAULT();  // slot 1: clk 14, cmd 15, data 2
  host.flags = SDMMC_HOST_FLAG_1BIT;
  sdmmc_slot_config_t slot = SDMMC_SLOT_CONFIG_DEFAULT();
  slot.width = 1;
  slot.flags |= SDMMC_SLOT_FLAG_INTERNAL_PULLUP;
  esp_vfs_fat_mount_config_t cfg = {};
  cfg.max_files = 3;
  cfg.allocation_unit_size = 65536;
  sdmmc_card_t *card = nullptr;
  esp_err_t e = esp_vfs_fat_sdmmc_mount("/sdcard", &host, &slot, &cfg, &card);
  if (e == ESP_OK) {
    int n = sdClusterSectors(card);
    Serial.printf("SD readable, %d sectors per cluster\n", n);
    if (n == 1) e = esp_vfs_fat_sdcard_format_cfg("/sdcard", card, &cfg);
  } else {
    cfg.format_if_mount_failed = true;
    e = esp_vfs_fat_sdmmc_mount("/sdcard", &host, &slot, &cfg, &card);
  }
  if (card) {
    if (e == ESP_OK) Serial.printf("SD now %d sectors per cluster, card %lluMB\n", sdClusterSectors(card), ((uint64_t)card->csd.capacity * card->csd.sector_size) >> 20);
    esp_vfs_fat_sdcard_unmount("/sdcard", card);
  }
  sdClose();
  Serial.printf("SD format step: %s after %lu ms\n", esp_err_to_name(e), (unsigned long)(millis() - t));
  bool ok = e == ESP_OK && sdWriteTest();
  sdCheck();
  Serial.printf("SDFORMAT DONE ok=%d size=%luMB free=%luMB\n", ok, (unsigned long)sdSizeMB, (unsigned long)sdFreeMB);
}

// ---------- Saved state ----------
uint64_t num(const String &s) { return strtoull(s.c_str(), nullptr, 10); }
String str(uint64_t n) { char b[24]; snprintf(b, sizeof b, "%llu", (unsigned long long)n); return b; }
void saveTickets() { prefs.putBytes("tickets", tickets, sizeof tickets); }
void saveApps() { prefs.putBytes("apps", apps, sizeof apps); }
#include "reminders.h"
// ---------- Tickets ----------
// A ticket is named after the person it is for, e.g. support-username. Channel names can't hold dots.
String channelSafe(const String &user) {
  String s;
  for (char c : user) {
    if (isalnum((uint8_t)c) || c == '_') s += (char)tolower(c);
    else if (c == '.' && s.length() && !s.endsWith("-")) s += '-';
  }
  while (s.endsWith("-")) s.remove(s.length() - 1);
  return s;
}
// owner: staff opening one for someone else. lead: the role that handles it, pinged instead of the moderators.
void openTicket(const Action &a, const TicketType &type, String owner = "", const String &lead = "") {
  bool forOther = owner.length();
  if (!forOther) owner = a.user;
  if (lockState != OPEN) return whisper(a, "The server is locked down right now. Please try again later.");
  if (!think(a)) return;

  uint64_t user = num(owner);
  Ticket *slot = nullptr;
  for (auto &t : tickets) if (t.user == user) slot = &t;
  if (slot) {
    JsonDocument ch;
    int code = call("GET", "/channels/" + str(slot->channel), nullptr, &ch);
    if (code == 200 && ch["parent_id"] == cfg.open) return editReply(a, String(forOther ? "They already have" : "You already have") + " an open ticket: <#" + str(slot->channel) + ">");
    if (code != 200 && code != 404) return editReply(a, "Something went wrong. Please try again in a minute.");
    *slot = {0, 0};  // it was deleted or moved by hand
  } else {
    for (auto &t : tickets) if (!t.user) { slot = &t; break; }
    if (!slot) return editReply(a, "We have too many open tickets right now. Please try again later.");
  }

  String opener = a.name;
  if (forOther) {  // staff opened it, but it is named after the other person
    JsonDocument who, filter;
    filter["username"] = true;
    opener = call("GET", "/users/" + owner, nullptr, &who, &filter) == 200 ? String(who["username"] | "") : String("");
  }
  counter++;
  prefs.putUInt("counter", counter);
  String name = channelSafe(opener);
  name = String(type.key) + "-" + (name.length() ? name : String(counter));
  JsonDocument d, made;
  d["name"] = name;
  d["type"] = 0;
  d["parent_id"] = cfg.open;
  d["topic"] = String(type.title) + " • ticket " + String(counter) + " • opened by " + a.name + (forOther && opener.length() ? " for " + opener : String(""));
  JsonArray ow = d["permission_overwrites"].to<JsonArray>();
  privateTo(ow);
  if (lead.length() && lead != leadModRole) overwrite(ow, lead, 0, "117760", "0");
  overwrite(ow, owner, 1, "117760", "0");
  int code = call("POST", "/guilds/" + cfg.guild + "/channels", &d, &made);
  if (code != 201 && code != 200) return editReply(a, forOther ? "I could not open a ticket with them. They may have left the server." : "I could not open a ticket. Please message a staff member.");
  String channel = made["id"].as<String>();
  *slot = {user, num(channel)};
  saveTickets();
  if (!forOther) startWaiting(num(channel), (uint32_t)time(nullptr) + REMIND_SECONDS);

  JsonDocument m;
  const String &ping = lead.length() ? lead : cfg.mod;
  m["content"] = "<@" + owner + "> <@&" + ping + ">";
  m["allowed_mentions"]["users"].add(owner);
  m["allowed_mentions"]["roles"].add(ping);
  JsonObject e = m["embeds"].add<JsonObject>();
  e["color"] = PURPLE;
  e["title"] = type.title;
  e["description"] = String("Thanks for reaching out! A staff member will be with you soon.\n\n**To help us out:** ") + type.ask;
  e["footer"]["text"] = "Vortex Studios • Never share your password, even with staff";
  JsonArray row = buttonRow(m.as<JsonVariant>());
  button(row, 1, "Claim", "claim:" + owner, "🙋");
  button(row, 4, "Close", "close:" + owner, "🔒");
  call("POST", "/channels/" + channel + "/messages", &m);
  editReply(a, forOther ? "Opened <#" + channel + "> with <@" + owner + ">." : "Your ticket is open: <#" + channel + ">");
}

// Lead Developers are not server staff, but they run the chats with people who applied.
bool ticketStaff(const Action &a) { return a.staff || (a.devDecider && a.channelName.startsWith("apply-")); }
// The ticket message's buttons. A claimed ticket can be let go or handed on.
void ticketButtons(JsonVariant parent, const String &owner, const String &claimer, const String &name) {
  JsonArray row = buttonRow(parent);
  if (claimer.length()) {
    button(row, 3, ("Claimed by " + name).substring(0, 80), "claim:" + owner, "\U0001F64B", true);
    button(row, 2, "Unclaim", "unclaim:" + owner + ":" + claimer, nullptr);
    button(row, 2, "Pass to another mod", "pass:" + owner + ":" + claimer, nullptr);
  } else button(row, 1, "Claim", "claim:" + owner, "\U0001F64B");
  button(row, 4, "Close", "close:" + owner, "\U0001F512");
}
String part(const String &s, int n) {  // the nth piece of "a:b:c"
  int from = 0;
  while (n--) { from = s.indexOf(':', from) + 1; if (!from) return ""; }
  int to = s.indexOf(':', from);
  return s.substring(from, to < 0 ? s.length() : to);
}
void ticketNote(const Action &a, const String &text, const String &ping) {
  JsonDocument m;
  m["content"] = text;
  m["allowed_mentions"]["parse"].to<JsonArray>();
  if (ping.length()) m["allowed_mentions"]["users"].add(ping);
  call("POST", "/channels/" + a.channel + "/messages", &m);
}
bool mayMove(const Action &a, const String &claimer) {  // whoever claimed it, or someone in charge
  if (ticketStaff(a) && (a.user == claimer || a.manager || a.modDecider || (a.devDecider && a.channelName.startsWith("apply-")))) return true;
  whisper(a, "Only the person who claimed this ticket or a Lead Moderator, Studio Manager, Co-Founder or the Founder can do that.");
  return false;
}
void claimTicket(const Action &a, const String &owner) {
  if (!ticketStaff(a)) return whisper(a, "Only staff can claim tickets.");
  JsonDocument d;
  d["type"] = 7;  // update the ticket message
  ticketButtons(d["data"].to<JsonVariant>(), owner, a.user, a.name);
  if (respond(a, d)) stopWaiting(num(a.channel));
}
void unclaimTicket(const Action &a, const String &arg) {  // arg = owner:claimer
  if (!mayMove(a, part(arg, 1))) return;
  JsonDocument d;
  d["type"] = 7;
  ticketButtons(d["data"].to<JsonVariant>(), part(arg, 0), "", "");
  if (!respond(a, d)) return;
  if (!a.channelName.startsWith("apply-")) startWaiting(num(a.channel), (uint32_t)time(nullptr) + REMIND_SECONDS);
  ticketNote(a, "<@" + a.user + "> unclaimed this ticket. Any staff member can claim it now.", "");
}
void passAsk(const Action &a, const String &arg) {
  if (!mayMove(a, part(arg, 1))) return;
  JsonDocument d;
  d["type"] = 4;
  d["data"]["content"] = "Who should take over this ticket?";
  d["data"]["flags"] = 64;
  JsonObject pick = buttonRow(d["data"]).add<JsonObject>();
  pick["type"] = 5;  // a member menu
  pick["custom_id"] = "passto:" + arg + ":" + a.message;
  pick["placeholder"] = "Choose a staff member";
  respond(a, d);
}
void passTicket(const Action &a, const String &arg) {  // arg = owner:claimer:message
  String owner = part(arg, 0), claimer = part(arg, 1), message = part(arg, 2);
  if (!mayMove(a, claimer)) return;
  if (!a.target.length() || !a.targetStaff) return whisper(a, "That person can't take tickets. Please choose someone on the staff team.");
  if (a.target == claimer) return whisper(a, "They already have this ticket. Please choose someone else.");
  JsonDocument ack;
  ack["type"] = 6;
  if (!respond(a, ack)) return;
  JsonDocument now_, filter, d;
  filter["components"][0]["components"][0]["custom_id"] = true;
  String path = "/channels/" + a.channel + "/messages/" + message, want = "pass:" + owner + ":" + claimer;
  if (call("GET", path, nullptr, &now_, &filter) != 200) return editReply(a, "Something went wrong, so nothing was changed. Please try again.");
  bool same = false;  // an old menu must not undo a newer claim
  for (JsonObject b : now_["components"][0]["components"].as<JsonArray>()) if (b["custom_id"] == want) same = true;
  if (!same) return editReply(a, "Someone else changed this ticket in the meantime, so nothing was changed.");
  ticketButtons(d.to<JsonVariant>(), owner, a.target, a.targetName);
  if (call("PATCH", path, &d) != 200) return editReply(a, "Something went wrong, so nothing was changed. Please try again.");
  editReply(a, "Passed to <@" + a.target + ">.");
  ticketNote(a, "<@" + a.target + ">, <@" + a.user + "> passed this ticket to you.", a.target);
}
// /add in a ticket: lets a member who isn't staff see it and talk in it. Closing the ticket takes them out again.
void addToTicket(const Action &a) {
  if (!ticketStaff(a)) return whisper(a, "Only staff can add people to a ticket.");
  Ticket *slot = nullptr;
  for (auto &t : tickets) if (t.user && t.channel == num(a.channel)) slot = &t;
  if (!slot) return whisper(a, "Use this inside an open ticket.");
  if (lockState != OPEN) return whisper(a, "The server is locked down right now. Please try again later.");
  if (!a.targetHere) return whisper(a, "That person is not in the server.");
  if (a.targetBot) return whisper(a, "Bots can't be added to a ticket.");
  if (a.targetStaff || slot->user == num(a.target)) return whisper(a, "They can already see this ticket.");
  if (!think(a)) return;
  JsonDocument d;
  d["type"] = 1;  // a member
  d["allow"] = "117760";
  d["deny"] = "0";
  int code = call("PUT", "/channels/" + a.channel + "/permissions/" + a.target, &d, nullptr, nullptr, "Added to the ticket by " + a.name);
  if (code != 204) return editReply(a, "I could not add them (error " + String(code) + "). Please try again.");
  editReply(a, "Added <@" + a.target + "> to this ticket.");
  ticketNote(a, "<@" + a.target + ">, <@" + a.user + "> added you to this ticket.", a.target);
}
// /remove in a ticket: takes out someone who was put in with /add. Works for people who left the server too.
void removeFromTicket(const Action &a) {
  if (!ticketStaff(a)) return whisper(a, "Only staff can remove people from a ticket.");
  Ticket *slot = nullptr;
  for (auto &t : tickets) if (t.user && t.channel == num(a.channel)) slot = &t;
  if (!slot) return whisper(a, "Use this inside an open ticket.");
  if (lockState != OPEN) return whisper(a, "The server is locked down right now. Please try again later.");
  if (slot->user == num(a.target)) return whisper(a, "This ticket is theirs, so they can't be removed. Close the ticket instead.");
  if (a.targetBot) return whisper(a, "Bots can't be removed from a ticket.");
  if (a.targetStaff) return whisper(a, "Staff can always see tickets, so they can't be removed.");
  if (!think(a)) return;
  JsonDocument ch, filter;
  filter["permission_overwrites"][0]["id"] = true;
  if (call("GET", "/channels/" + a.channel, nullptr, &ch, &filter) != 200) return editReply(a, "Something went wrong, so nothing was changed. Please try again.");
  bool added = false;
  for (JsonObject o : ch["permission_overwrites"].as<JsonArray>()) if (o["id"] == a.target) added = true;
  if (!added) return editReply(a, "<@" + a.target + "> was not added to this ticket.");
  int code = call("DELETE", "/channels/" + a.channel + "/permissions/" + a.target, nullptr, nullptr, nullptr, "Removed from the ticket by " + a.name);
  if (code != 204) return editReply(a, "I could not remove them (error " + String(code) + "). Please try again.");
  editReply(a, "Removed <@" + a.target + "> from this ticket.");
  ticketNote(a, "<@" + a.user + "> removed <@" + a.target + "> from this ticket.", "");
}
void askClose(const Action &a, const String &owner) {
  if (!ticketStaff(a) && a.user != owner) return whisper(a, "Only staff or the person who opened this ticket can close it.");
  JsonDocument d;
  d["type"] = 4;
  d["data"]["content"] = "Close this ticket? Only staff will be able to see it afterwards.";
  d["data"]["flags"] = 64;
  button(buttonRow(d["data"]), 4, "Yes, close it", "closeyes:" + owner, "🔒");
  respond(a, d);
}

void closeTicket(const Action &a, const String &owner) {
  if (!ticketStaff(a) && a.user != owner) return whisper(a, "Only staff or the person who opened this ticket can close it.");
  JsonDocument ack;
  ack["type"] = 6;
  if (!respond(a, ack)) return;
  JsonDocument d;
  d["parent_id"] = cfg.archive;
  if (!a.channelName.startsWith("closed-")) d["name"] = "closed-" + a.channelName;
  privateTo(d["permission_overwrites"].to<JsonArray>());
  if (call("PATCH", "/channels/" + a.channel, &d) != 200)
    return editReply(a, "I could not close this ticket. The closed tickets category may be full (50 max), so staff may need to delete some.");
  for (auto &t : tickets) if (t.channel == num(a.channel)) t = {0, 0};
  saveTickets();
  stopWaiting(num(a.channel));
  editReply(a, "Ticket closed.");
  JsonDocument m;
  m["allowed_mentions"]["parse"].to<JsonArray>();
  JsonObject e = m["embeds"].add<JsonObject>();
  e["color"] = GREY;
  e["description"] = "🔒 Closed by <@" + a.user + ">. Opened by <@" + owner + ">.";
  button(buttonRow(m.as<JsonVariant>()), 4, "Delete ticket", "delete:" + owner, "🗑️");
  call("POST", "/channels/" + a.channel + "/messages", &m);
}

void deleteTicket(const Action &a) {
  if (!a.staff) return whisper(a, "Only staff can delete tickets.");
  whisper(a, "Deleting this ticket...");
  call("DELETE", "/channels/" + a.channel);
}

// ---------- Welcome ----------
void welcome(const String &user) {
  JsonDocument m;
  m["content"] = "👋 Welcome to **Vortex Studios**, <@" + user + ">!";
  m["allowed_mentions"]["users"].add(user);
  JsonObject e = m["embeds"].add<JsonObject>();
  e["color"] = PURPLE;
  e["description"] = (rulesId.length() ? "📜 Read the rules in <#" + rulesId + ">\n" : String("")) + "🔔 Choose your pings in <id:customize>\n🏆 Chat to earn XP and level up. Try `/rank`\n" + (applyId.length() ? "🛠️ Want to make games with us" + String(modOpen ? " or help moderate" : "") + "? Apply in <#" + applyId + ">\n" : String("")) + (generalId.length() && generalId != welcomeTo() ? "🎮 Then say hi in <#" + generalId + "> and tell us what you like to play or build!" : String("🎮 Then say hi and tell us what you like to play or build!"));
  call("POST", "/channels/" + welcomeTo() + "/messages", &m);
}

// ---------- Moderation ----------
void finish(const Action &a, int code, const String &done, const String &log) {
  if (code < 200 || code >= 300) {
    String why = code == 403 ? "Discord would not let me. They may be the server owner or have a higher role than me." : code == 404 ? "I could not find that person." : "Discord gave an error (" + String(code) + "). Please try again.";
    return editReply(a, "❌ " + why);
  }
  String reason = a.text.length() ? a.text : String("No reason given");
  bool logged = postEmbed(modlogId, log + "\n**By:** <@" + a.user + ">\n**Reason:** " + reason, RED);
  editReply(a, "✅ " + done + (logged ? "" : "\n⚠️ I could not write this to the mod-log channel."));
}

void clearMessages(const Action &a) {
  JsonDocument filter, ids;
  filter[0]["id"] = true;
  JsonArray list = ids["messages"].to<JsonArray>();
  uint64_t oldest = ((uint64_t)time(nullptr) - 1420070400ULL - 1209000ULL) * 1000ULL << 22;  // bulk delete refuses messages over 14 days old
  String before;
  int want = constrain(a.number, 1, 50);
  while ((int)list.size() < want) {
    JsonDocument page;
    int n = min(10, want - (int)list.size());
    if (call("GET", "/channels/" + a.channel + "/messages?limit=" + String(n) + before, nullptr, &page, &filter) != 200) break;
    int got = 0;
    for (JsonObject m : page.as<JsonArray>()) {
      String id = m["id"].as<String>();
      before = "&before=" + id;
      if (num(id) < oldest) { got = 0; break; }
      list.add(id);
      got++;
    }
    if (got < n) break;
  }
  int total = list.size(), code = 404;
  if (!total) return editReply(a, "There are no messages from the last 14 days to delete here.");
  String why = "Cleared by " + a.name;
  if (total == 1) code = call("DELETE", "/channels/" + a.channel + "/messages/" + list[0].as<String>(), nullptr, nullptr, nullptr, why);
  else code = call("POST", "/channels/" + a.channel + "/messages/bulk-delete", &ids, nullptr, nullptr, why);
  finish(a, code, "Deleted " + String(total) + " messages.", "🧹 **Cleared " + String(total) + " messages** in <#" + a.channel + ">");
}

void moderate(const Action &a, uint64_t need) {
  if (!(a.perms & (need | P_ADMIN))) return whisper(a, "You do not have permission to use this command.");
  const String &c = a.command;
  if (a.target.length()) {
    if (a.target == a.user) return whisper(a, "You cannot use this on yourself.");
    if (a.target == appId) return whisper(a, "Nice try. 🤖");
    // The bot outranks everyone, so Discord would not stop a moderator from banning a manager through it.
    if (a.targetStaff && !(a.perms & P_ADMIN)) return whisper(a, "Only an admin can use this on a staff member.");
    if (!a.targetHere && c != "ban") return whisper(a, "That person is not in the server.");
  }
  if (!think(a)) return;
  String who = "<@" + a.target + "> (" + a.targetName + ")", member = "/guilds/" + cfg.guild + "/members/" + a.target;
  String why = (a.text.length() ? a.text : String("No reason given")) + " (by " + a.name + ")";
  JsonDocument d;
  if (c == "ban") {
    d["delete_message_seconds"] = constrain(a.number, 0, 7) * 86400;
    finish(a, call("PUT", "/guilds/" + cfg.guild + "/bans/" + a.target, &d, nullptr, nullptr, why), "Banned " + who + ".", "🔨 **Banned** " + who);
  } else if (c == "unban") {
    String id = a.custom;  // typed by hand, so it must be checked
    id.trim();
    bool digits = id.length() >= 15 && id.length() <= 20;
    for (char ch : id) digits = digits && isDigit(ch);
    if (!digits) return editReply(a, "That is not a user ID. Turn on Developer Mode in Discord, then right-click the person and choose Copy User ID. The ID is also in the mod log.");
    int code = call("DELETE", "/guilds/" + cfg.guild + "/bans/" + id, nullptr, nullptr, nullptr, why);
    if (code == 404) return editReply(a, "That person is not banned.");
    finish(a, code, "Unbanned <@" + id + ">.", "🔓 **Unbanned** <@" + id + "> (" + id + ")");
  } else if (c == "kick") {
    finish(a, call("DELETE", member, nullptr, nullptr, nullptr, why), "Kicked " + who + ".", "👢 **Kicked** " + who);
  } else if (c == "timeout") {
    long minutes = constrain(a.number, 1, 40320);
    time_t until = time(nullptr) + minutes * 60;
    char stamp[32];
    strftime(stamp, sizeof stamp, "%Y-%m-%dT%H:%M:%SZ", gmtime(&until));
    d["communication_disabled_until"] = stamp;
    String end = "<t:" + String((long)until) + ":f>";
    finish(a, call("PATCH", member, &d, nullptr, nullptr, why), "Timed out " + who + " until " + end + ".", "⏳ **Timed out** " + who + " for " + String(minutes) + " min, until " + end);
  } else if (c == "untimeout") {
    d["communication_disabled_until"] = nullptr;
    finish(a, call("PATCH", member, &d, nullptr, nullptr, why), "Removed the timeout from " + who + ".", "⌛ **Timeout removed** " + who);
  } else if (c == "warn") {
    d["content"] = ("⚠️ <@" + a.target + ">, this is a warning from staff: " + a.text).substring(0, 1900);
    d["allowed_mentions"]["users"].add(a.target);
    finish(a, call("POST", "/channels/" + a.channel + "/messages", &d), "Warned " + who + ".", "⚠️ **Warned** " + who + " in <#" + a.channel + ">");
  } else if (c == "clear") clearMessages(a);
}

// ---------- Dev applications ----------
// Apply button -> form -> the private channel for that kind -> Accept / Deny / Talk, for the people who may answer that kind (canDecide).
App *findApp(uint64_t user, uint8_t kind) { for (auto &x : apps) if (x.user == user && x.kind == kind) return &x; return nullptr; }
uint32_t now();
// Why they can't apply for this kind right now, or "" if they can. One application at a time, of either kind.
String cantApply(uint64_t user, uint8_t kind) {
  for (auto &x : apps) if (x.user == user && x.state == 1) return "Your application is already with staff. I will DM you when they decide.";
  App *x = findApp(user, kind);
  bool owner = ownerId.length() && num(ownerId) == user;  // the owner has no wait, to test the forms
  if (!owner && x && x->state == 2 && x->until > now()) return "You can apply again <t:" + String(x->until) + ":R>.";
  return "";
}
const Skill &skillFor(const String &key) { for (auto &s : SKILLS) if (key == s.key) return s; return SKILLS[NSKILLS - 1]; }
uint32_t now() { return (uint32_t)time(nullptr); }
long created(const String &id) { return (long)((num(id) >> 22) / 1000 + 1420070400ULL); }
long isoTime(const String &s) {  // "2026-12-14T18:20:00..." -> Unix time
  int Y, M, D, h, m, sec;
  if (sscanf(s.c_str(), "%d-%d-%dT%d:%d:%d", &Y, &M, &D, &h, &m, &sec) != 6) return 0;
  Y -= M <= 2;
  long era = Y / 400;
  unsigned yoe = Y - era * 400, doy = (153 * (M + (M > 2 ? -3 : 9)) + 2) / 5 + D - 1, doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  return (era * 146097 + doe - 719468) * 86400L + h * 3600L + m * 60L + sec;
}
String field(JsonDocument &form, const char *key) {  // a value from a submitted form
  for (JsonObject c : form.as<JsonArray>()) {
    JsonObject x = c["component"].as<JsonObject>();
    if (x.isNull()) x = c["components"][0].as<JsonObject>();
    if (x["custom_id"] != key) continue;
    String v = x["values"].isNull() ? String(x["value"] | "") : String(x["values"][0] | "");
    v.trim();
    return v;
  }
  return "";
}
JsonObject formField(JsonArray list, const char *label, const char *hint, int type) {  // a labelled field in a pop-up form
  JsonObject l = list.add<JsonObject>();
  l["type"] = 18;
  l["label"] = label;
  if (hint) l["description"] = hint;
  JsonObject c = l["component"].to<JsonObject>();
  c["type"] = type;
  return c;
}
void textField(JsonArray list, const char *label, const char *hint, const char *id, bool lines, int minLen, int maxLen, const char *placeholder, bool required = true) {
  JsonObject c = formField(list, label, hint, 4);
  c["custom_id"] = id;
  c["style"] = lines ? 2 : 1;
  if (minLen) c["min_length"] = minLen;
  c["max_length"] = maxLen;
  c["placeholder"] = placeholder;
  c["required"] = required;
}
bool dm(const String &user, JsonDocument &msg) {
  JsonDocument d, ch, filter;
  d["recipient_id"] = user;
  filter["id"] = true;
  if (call("POST", "/users/@me/channels", &d, &ch, &filter) != 200) return false;
  return call("POST", "/channels/" + ch["id"].as<String>() + "/messages", &msg) == 200;
}
bool dmText(const String &user, const String &title, const String &text, uint32_t color) {
  JsonDocument m;
  JsonObject e = m["embeds"].add<JsonObject>();
  e["color"] = color;
  e["title"] = title;
  e["description"] = text;
  e["footer"]["text"] = "Vortex Studios";
  return dm(user, m);
}
// Swaps the staff message's buttons for one grey line saying what happened.
void markDone(const Action &a, const String &label, const char *emoji) {
  if (!a.message.length()) return;
  JsonDocument d;
  button(buttonRow(d.as<JsonVariant>()), 2, label.substring(0, 80), "done:x", emoji, true);
  call("PATCH", "/channels/" + a.channel + "/messages/" + a.message, &d);
}
void staffNote(const Action &a, const String &text, uint32_t color) {
  JsonDocument m;
  m["allowed_mentions"]["parse"].to<JsonArray>();
  if (a.message.length()) { m["message_reference"]["message_id"] = a.message; m["message_reference"]["fail_if_not_exists"] = false; }
  JsonObject e = m["embeds"].add<JsonObject>();
  e["color"] = color;
  e["description"] = text;
  call("POST", "/channels/" + a.channel + "/messages", &m);
}

void applyStart(const Action &a) {
  if (lockState != OPEN) return whisper(a, "The server is locked down right now. Please try again later.");
  if (!appsId.length()) return whisper(a, "Applications are not set up yet. Please ask a staff member.");
  if (!a.manager && (a.team || atOrAbove(a, devRole)))  // managers may test the form
    return whisper(a, "You already have 🛠️ Developer or a role above it, so you can't apply for Developer.");
  String no = cantApply(num(a.user), DEV_APP);
  if (no.length()) return whisper(a, no);
  JsonDocument d;
  d["type"] = 9;
  d["data"]["custom_id"] = "applyform:x";
  d["data"]["title"] = "Apply for Developer";
  JsonArray list = d["data"]["components"].to<JsonArray>();
  JsonObject pick = formField(list, "What do you want to do?", nullptr, 3);
  pick["custom_id"] = "role";
  pick["placeholder"] = "Choose your main skill";
  for (auto &s : SKILLS) {
    JsonObject o = pick["options"].add<JsonObject>();
    o["label"] = s.label;
    o["value"] = s.key;
    o["emoji"]["name"] = s.emoji;
  }
  textField(list, "Your Roblox username", nullptr, "roblox", false, 3, 20, "Builderman");
  textField(list, "Your experience", "How long have you been making games, and what have you made?", "exp", true, 30, 1000, "I have been scripting for 2 years. I made a tycoon with 5k visits and helped on...");
  textField(list, "Links to your work", "Roblox games, a portfolio, YouTube, X, Google Drive...", "links", true, 0, 500, "https://www.roblox.com/games/...", false);
  textField(list, "How much time can you give?", nullptr, "time", false, 2, 100, "About 10 hours a week, mostly evenings (UTC-5)");
  respond(a, d);
}

// Moderator applications share the list above and the Accept / Deny / Talk buttons, but go to their own channel.
// Their key is "mod": Accept gives 🛡️ Moderator (cfg.mod) and nothing else.
void modStart(const Action &a) {
  if (lockState != OPEN) return whisper(a, "The server is locked down right now. Please try again later.");
  if (!modAppsId.length() || !cfg.mod.length()) return whisper(a, "Moderator applications are not set up yet. Please ask a staff member.");
  if (!modOpen) return whisper(a, "Moderator applications are closed right now. Keep an eye on this channel for when they open again.");
  if (!a.manager && (a.staff || atOrAbove(a, cfg.mod)))  // managers may test the form
    return whisper(a, "You already have 🛡️ Moderator or a role above it, so you can't apply for Moderator.");
  String no = cantApply(num(a.user), MOD_APP);
  if (no.length()) return whisper(a, no);
  JsonDocument d;
  d["type"] = 9;
  d["data"]["custom_id"] = "modform:x";
  d["data"]["title"] = "Apply for Moderator";
  JsonArray list = d["data"]["components"].to<JsonArray>();
  textField(list, "How old are you?", nullptr, "age", false, 1, 3, "15");
  textField(list, "Your time zone, and when you are online", nullptr, "time", false, 2, 100, "UTC-5, most evenings and weekends");
  textField(list, "Moderation experience", "Servers or games you have helped moderate. It's fine to say this would be your first time.", "exp", true, 2, 1000, "I helped moderate a 2k member server for a year...");
  textField(list, "What would you do?", "Someone is spamming and insulting people in general. Walk us through what you would do.", "case", true, 30, 1000, "First I would...");
  textField(list, "Why do you want to moderate here?", nullptr, "why", true, 30, 1000, "I am in the server most days and...");
  respond(a, d);
}

// Checks a submitted form may go in and finds its place in the list. On a problem it tells them and returns nullptr.
App *freeApp() { for (auto &y : apps) if (!y.user || (y.state == 2 && y.until <= now())) return &y; return nullptr; }
App *appSlot(const Action &a, uint8_t kind) {
  if (!think(a)) return nullptr;
  if (lockState != OPEN) { editReply(a, "The server is locked down right now. Please try again later."); return nullptr; }
  String no = cantApply(num(a.user), kind);
  if (no.length()) { editReply(a, no); return nullptr; }
  App *x = findApp(num(a.user), kind);
  if (!x) x = freeApp();
  if (!x) editReply(a, "We have a lot of applications right now. Please try again in a few days.");
  return x;
}
void addField(JsonArray fs, const char *name, const String &value, bool inline_) {
  JsonObject f = fs.add<JsonObject>();
  f["name"] = name;
  f["value"] = value.length() ? value.substring(0, 1000) : String("-");
  f["inline"] = inline_;
}
String accountAge(const Action &a) {
  long joined = isoTime(a.joined);
  return "Made <t:" + String(created(a.user)) + ":R>" + (joined ? "\nJoined here <t:" + String(joined) + ":R>" : String(""));
}
// Starts the staff message: a ping for the people who may answer it and the embed the fields go in.
JsonObject appMessage(JsonDocument &m, const Action &a, const String &title, uint8_t kind) {
  String text = kind == MOD_APP ? "📥 New moderator application" : "📥 New developer application";
  if (ownerId.length()) { text += " <@" + ownerId + ">"; m["allowed_mentions"]["users"].add(ownerId); }
  for (const String &r : {CO_FOUNDER_ROLES[0], CO_FOUNDER_ROLES[1], kind == MOD_APP ? leadModRole : leadDevRole})
    if (r.length()) { text += " <@&" + r + ">"; m["allowed_mentions"]["roles"].add(r); }
  m["content"] = text;
  JsonObject e = m["embeds"].add<JsonObject>();
  e["color"] = PURPLE;
  e["title"] = title;
  e["description"] = "From <@" + a.user + "> (" + a.name + ")";
  return e;
}
void appSend(const Action &a, App *x, JsonDocument &m, const String &key, uint8_t kind) {
  JsonArray row = buttonRow(m.as<JsonVariant>());
  button(row, 3, "Accept", "appok:" + a.user + ":" + key, "✅");
  button(row, 4, "Deny", "appno:" + a.user + ":" + key, "✖️");
  button(row, 2, "Talk to them", "appchat:" + a.user, "💬");
  if (call("POST", "/channels/" + (kind == MOD_APP ? modAppsId : appsId) + "/messages", &m) != 200) return editReply(a, "I could not send your application. Please try again in a minute.");
  *x = {num(a.user), now(), 1, kind};
  saveApps();
  editReply(a, "✅ **Application sent!** Staff will look at it soon.\nI will DM you the answer, so keep your DMs open for this server (Server name > Privacy Settings > Direct Messages).");
}

void applySubmit(const Action &a) {
  App *x = appSlot(a, DEV_APP);
  if (!x) return;
  JsonDocument form;
  if (deserializeJson(form, a.form)) return editReply(a, "Something went wrong reading the form. Please try again.");
  const Skill &s = skillFor(field(form, "role"));
  String roblox = field(form, "roblox"), safe, links = field(form, "links");
  for (char c : roblox) if (isalnum((uint8_t)c) || c == '_') safe += c;
  JsonDocument m;
  JsonObject e = appMessage(m, a, String(s.emoji) + " " + s.label, DEV_APP);
  JsonArray fs = e["fields"].to<JsonArray>();
  addField(fs, "Roblox", safe.length() ? "[" + safe + "](https://www.roblox.com/search/users?keyword=" + safe + ")" : String("-"), true);
  addField(fs, "Time", field(form, "time"), true);
  addField(fs, "Account", accountAge(a), true);
  addField(fs, "Experience", field(form, "exp"), false);
  addField(fs, "Work", links, false);
  e["footer"]["text"] = "Accept gives Vortex Team, Developer and the skill role";
  appSend(a, x, m, s.key, DEV_APP);
}

void modSubmit(const Action &a) {
  App *x = appSlot(a, MOD_APP);
  if (!x) return;
  if (!modOpen) return editReply(a, "Sorry, moderator applications closed while you were filling in the form.");
  JsonDocument form;
  if (deserializeJson(form, a.form)) return editReply(a, "Something went wrong reading the form. Please try again.");
  JsonDocument m;
  JsonObject e = appMessage(m, a, "🛡️ Moderator", MOD_APP);
  JsonArray fs = e["fields"].to<JsonArray>();
  addField(fs, "Age", field(form, "age"), true);
  addField(fs, "Time zone and hours", field(form, "time"), true);
  addField(fs, "Account", accountAge(a), true);
  addField(fs, "Moderation experience", field(form, "exp"), false);
  addField(fs, "Spam and insults in general: what they would do", field(form, "case"), false);
  addField(fs, "Why they want to moderate", field(form, "why"), false);
  e["footer"]["text"] = "Accept gives the Moderator role only";
  appSend(a, x, m, "mod", MOD_APP);
}

bool canDecide(const Action &a, bool mod) {
  if (mod ? a.modDecider : a.devDecider) return true;
  whisper(a, mod ? "Only the Founder, Co-Founders and Lead Moderators can answer moderator applications." : "Only the Founder, Co-Founders and Lead Developers can answer developer applications.");
  return false;
}
// Button args are "user:key"; key is a skill or "mod". Old deny buttons carry only the user.
String userOf(const String &arg) { int c = arg.indexOf(':'); return c < 0 ? arg : arg.substring(0, c); }
bool isModApp(const String &arg) { return arg.endsWith(":mod"); }
App *appOf(const String &arg) { return findApp(num(userOf(arg)), isModApp(arg) ? MOD_APP : DEV_APP); }

bool stillWaiting(const Action &a, const String &arg) {
  App *x = appOf(arg);
  if (!x || x->state == 1) return true;
  whisper(a, "This application was already answered.");
  return false;
}

void applyAccept(const Action &a, const String &arg) {
  String user = userOf(arg);
  bool mod = isModApp(arg);
  const Skill &s = skillFor(arg.substring(arg.indexOf(':') + 1));
  if (!canDecide(a, isModApp(arg)) || !stillWaiting(a, arg)) return;
  JsonDocument ack;
  ack["type"] = 6;
  if (!respond(a, ack)) return;
  String give[3], member = "/guilds/" + cfg.guild + "/members/" + user + "/roles/";
  if (mod) give[0] = cfg.mod;
  else { give[0] = teamRole; give[1] = devRole; give[2] = skillRole[&s - SKILLS]; }
  int bad = (mod ? cfg.mod.length() : teamRole.length() && devRole.length()) ? 0 : 1;
  for (auto &r : give) {
    if (!r.length()) continue;
    int code = call("PUT", member + r, nullptr, nullptr, nullptr, "Application accepted by " + a.name);
    if (code == 404) {
      markDone(a, "They left the server", "🚪");
      if (App *x = appOf(arg)) { *x = {0, 0, 0, 0}; saveApps(); }
      return staffNote(a, "<@" + user + "> left the server, so they could not be added.", GREY);
    }
    if (code != 204 && code != 200) bad++;
  }
  if (App *x = appOf(arg)) { *x = {0, 0, 0, 0}; saveApps(); }
  String role = mod ? String("🛡️ Moderator") : String(s.emoji) + " " + s.label;
  bool told = mod ? dmText(user, "🛡️ You're a moderator!", "Your moderator application to **Vortex Studios** was accepted. Welcome to the staff team!\n\nYou can now see the 🛡️ STAFF channels. Type `/` in the server to see the mod commands; everything you do with them is logged in mod-log.", GREEN)
                  : dmText(user, "🎉 You're in!", "Your application to **Vortex Studios** was accepted. Welcome to the team as a **" + role + "**!\n\nYou can now see the 🌀 STUDIO TEAM channels." + (teamChatId.length() ? " Come say hi in <#" + teamChatId + ">." : String("")), GREEN);
  if (!mod && teamChatId.length()) {
    JsonDocument w;
    w["content"] = "👋 Everyone welcome <@" + user + ">, our new **" + role + "**!";
    w["allowed_mentions"]["users"].add(user);
    call("POST", "/channels/" + teamChatId + "/messages", &w);
  }
  markDone(a, "Accepted by " + a.name, "✅");
  staffNote(a, "✅ <@" + user + "> was **accepted** as " + role + " by <@" + a.user + ">." + (bad ? "\n⚠️ " + String(bad) + " role(s) could not be given. Check that 🤖 Vortex Bot is above them in the role list." : String("")) + (told ? "" : "\n⚠️ I could not DM them (their DMs are closed), so please tell them."), GREEN);
}

void applyDenyAsk(const Action &a, const String &arg) {
  if (!canDecide(a, isModApp(arg)) || !stillWaiting(a, arg)) return;
  JsonDocument d;
  d["type"] = 9;
  d["data"]["custom_id"] = "appnoform:" + arg;
  d["data"]["title"] = "Deny this application";
  textField(d["data"]["components"].to<JsonArray>(), "Reason (optional)", "Sent to them in a DM. Be kind, they may apply again later.", "why", true, 0, 400, "We are looking for more experience with...", false);
  respond(a, d);
}

void applyDeny(const Action &a, const String &arg) {
  String user = userOf(arg);
  bool mod = isModApp(arg);
  if (!canDecide(a, isModApp(arg)) || !stillWaiting(a, arg)) return;
  JsonDocument ack;
  ack["type"] = 6;
  if (!respond(a, ack)) return;
  uint8_t kind = mod ? MOD_APP : DEV_APP;
  App *x = appOf(arg);
  if (!x) x = freeApp();
  uint32_t again = now() + RETRY_SECONDS[kind];
  if (x) { *x = {num(user), again, 2, kind}; saveApps(); }
  String why = a.text;
  why.trim();
  String from = why.length() ? "\n\n**From the team:** " + why : String(""), when = "You can apply again <t:" + String(again) + ":R>.";
  bool told = mod ? dmText(user, "Your Vortex Studios moderator application", "Thanks for applying to moderate **Vortex Studios**. We are not adding you to the staff team right now." + from + "\n\nThanks for helping keep the server friendly! " + when, GREY)
                  : dmText(user, "Your Vortex Studios application", "Thanks for applying to **Vortex Studios**. We are not adding you to the team right now." + from + "\n\nKeep building! " + when, GREY);
  markDone(a, "Denied by " + a.name, "✖️");
  staffNote(a, "✖️ <@" + user + "> was **denied** by <@" + a.user + ">." + (why.length() ? "\n**Reason:** " + why : String("")) + (told ? "" : "\n⚠️ I could not DM them (their DMs are closed)."), RED);
}

// Creates the apply and applications channels if they are missing, and keeps the Apply button up to date.
String makeChannel(const char *name, const String &parent, const char *topic, bool staffOnly, int position = 0) {
  JsonDocument d, made, filter;
  d["name"] = name;
  d["type"] = 0;
  d["topic"] = topic;
  d["position"] = position;
  if (parent.length()) d["parent_id"] = parent;
  JsonArray ow = d["permission_overwrites"].to<JsonArray>();
  if (staffOnly) privateTo(ow);
  else overwrite(ow, cfg.guild, 0, "0", str(1ULL << 11 | 1ULL << 35 | 1ULL << 36 | 1ULL << 38).c_str());  // read only
  filter["id"] = true;
  int code = call("POST", "/guilds/" + cfg.guild + "/channels", &d, &made, &filter, "Dev applications");
  Serial.printf("created %s: HTTP %d\n", name, code);
  return code == 200 || code == 201 ? made["id"].as<String>() : String("");
}
void applyPanel() {
  if (!applyId.length()) return;
  JsonDocument m, made, filter;
  JsonObject e = m["embeds"].add<JsonObject>();
  e["color"] = PURPLE;
  e["title"] = "🛠️ Join the Vortex Team";
  e["description"] = "We are building Roblox games and looking for **scripters, builders, 3D modelers, animators and UI designers**.\n\n"
                     "**How it works**\n1️⃣ Press **Apply for Developer** and fill in the short form (about 2 minutes)\n2️⃣ Our staff look at it in private\n3️⃣ I DM you the answer, so keep your DMs open for this server\n\n"
                     "Show us your best work: links to games, models or clips help a lot.";
  JsonObject mod = m["embeds"].add<JsonObject>();
  mod["color"] = GREEN;
  mod["title"] = "🛡️ Become a Moderator";
  mod["description"] = modOpen ? "Help keep the server friendly and safe. Moderators answer questions, stop spam and handle reports.\n\n"
                                 "Press **Apply for Moderator** and answer a few questions. Staff look at it and I DM you the answer."
                               : "Moderator applications are **closed** right now. Keep an eye on this channel for when they open again.";
  if (!modOpen) mod["color"] = GREY;
  mod["footer"]["text"] = "One application at a time, please";
  JsonArray row = buttonRow(m.as<JsonVariant>());
  button(row, 3, "Apply for Developer", "apply:x", "📝");
  if (modOpen) button(row, 1, "Apply for Moderator", "modapply:x", "🛡️");
  filter["id"] = true;
  String old = prefs.getString("panelmsg", "");
  if (old.length() && prefs.getString("panelch", "") == applyId && call("PATCH", "/channels/" + applyId + "/messages/" + old, &m, &made, &filter) == 200) return;
  if (call("POST", "/channels/" + applyId + "/messages", &m, &made, &filter) == 200) {
    prefs.putString("panelmsg", made["id"].as<String>());
    prefs.putString("panelch", applyId);
  }
}
// ---------- Community: suggestions, playtest pings, question of the day, group dividers (2026-12-20) ----------
// Cuts text to a number of bytes without breaking an emoji or accented letter in half.
String cut(const String &s, size_t limit) {
  if (s.length() <= limit) return s;
  size_t n = limit;
  while (n && ((uint8_t)s[n] & 0xC0) == 0x80) n--;
  return s.substring(0, n) + "…";
}

// /suggest makes a post in the suggestions forum with thumbs up and down to vote. One every 5 minutes per person.
struct Suggester { uint64_t user; uint32_t at; };
std::deque<Suggester> suggesters;
void suggest(const Action &a) {
  if (!ideasId.length()) return whisper(a, "I could not find the suggestions channel. Please tell staff.");
  if (lockState != OPEN) return whisper(a, "The server is locked down right now.");
  String idea = a.text;
  idea.trim();
  if (idea.length() < 5) return whisper(a, "Please write a bit more about your idea.");
  while (!suggesters.empty() && millis() - suggesters.front().at > 300000) suggesters.pop_front();
  uint64_t me = num(a.user);
  for (auto &s : suggesters) if (s.user == me) return whisper(a, "Thanks! You can send one idea every 5 minutes, so please wait a little.");
  if (!think(a)) return;
  JsonDocument d, made, filter;
  d["name"] = cut(idea, 90);
  JsonObject m = d["message"].to<JsonObject>();
  m["allowed_mentions"]["parse"].to<JsonArray>();
  JsonObject e = m["embeds"].add<JsonObject>();
  e["color"] = PURPLE;
  e["description"] = idea + "\n\n💡 Suggested by <@" + a.user + ">";
  e["footer"]["text"] = "Vote with 👍 or 👎 and reply with your thoughts";
  filter["id"] = true;
  int code = call("POST", "/channels/" + ideasId + "/threads", &d, &made, &filter, "Suggested by " + a.name);
  if (code != 200 && code != 201) return editReply(a, "❌ I could not post that (error " + String(code) + "). Please try again.");
  suggesters.push_back({me, (uint32_t)millis()});
  if (suggesters.size() > 50) suggesters.pop_front();
  String post = made["id"].as<String>();  // a forum post's first message has the same ID as the post
  for (const char *vote : {"%F0%9F%91%8D", "%F0%9F%91%8E"}) call("PUT", "/channels/" + post + "/messages/" + post + "/reactions/" + vote + "/@me");
  editReply(a, "✅ Posted! People can vote on it here: <#" + post + ">");
}

// A button, pinned in sneak-peeks, that gives or takes the Playtest Pings role.
void togglePings(const Action &a) {
  if (!testPingRole.length()) return whisper(a, "I could not find the Playtest Pings role. Please tell staff.");
  if (!think(a)) return;
  int code = call(a.testPings ? "DELETE" : "PUT", "/guilds/" + cfg.guild + "/members/" + a.user + "/roles/" + testPingRole, nullptr, nullptr, nullptr, "Playtest pings button");
  if (code < 200 || code >= 300) return editReply(a, "❌ That did not work (error " + String(code) + "). Please try again.");
  editReply(a, a.testPings ? "🔕 Playtest pings are **off**. Press the button again to turn them back on." : "🔔 Playtest pings are **on**! We will ping you when there is something to try.");
}
void pingPanel() {  // posted once; delete the message and clear "pingmsg" to get a new one
  if (!peeksId.length() || !testPingRole.length() || prefs.isKey("pingmsg")) return;
  JsonDocument m, made, filter;
  JsonObject e = m["embeds"].add<JsonObject>();
  e["color"] = PURPLE;
  e["title"] = "🧪 Want to play it early?";
  e["description"] = "Press the button and we will ping you when there is a playtest. Press it again to stop.";
  button(buttonRow(m.as<JsonVariant>()), 1, "Playtest pings", "testpings:x", "🔔");
  filter["id"] = true;
  int code = call("POST", "/channels/" + peeksId + "/messages", &m, &made, &filter);
  Serial.printf("playtest button: HTTP %d\n", code);
  if (code != 200) return;
  String id = made["id"].as<String>();
  prefs.putString("pingmsg", id);
  call("PUT", "/channels/" + peeksId + "/pins/" + id);
}

// One question a day in general, at 4 PM Eastern (or later that day if the board was off, until 10 PM).
// Nobody is pinged. Not posted while the server is locked.
int today(const struct tm &t) { return (t.tm_year + 1900) * 1000 + t.tm_yday; }
const bool DAILY_QUESTION = false;  // turned off 2026-12-27; true brings it back
bool questionDue() {
  if (!DAILY_QUESTION) return false;
  static uint32_t checkedAt = 0;
  if (millis() - checkedAt < 60000) return false;
  checkedAt = millis();
  if (lockState != OPEN || !generalId.length()) return false;
  time_t n = time(nullptr);
  if (n < 1700000000) return false;
  struct tm t;
  localtime_r(&n, &t);
  return t.tm_hour >= 16 && t.tm_hour < 22 && prefs.getInt("qday", 0) != today(t);
}
void askQuestion() {
  time_t n = time(nullptr);
  struct tm t;
  localtime_r(&n, &t);
  uint32_t next = prefs.getUInt("qnext", 0);
  if (!postEmbed(generalId, "### 💭 Question of the day\n" + String(QUESTIONS[next % NQUESTIONS]), PURPLE)) return;  // tried again in a minute
  prefs.putInt("qday", today(t));
  prefs.putUInt("qnext", next + 1);
  Serial.printf("question of the day %lu posted\n", (unsigned long)next);
}

// Puts ─── on both sides of every group name. Done once, so names can be changed by hand afterwards;
// if one fails, the whole list is checked again at the next start.
void addDividers(JsonDocument &channels) {
  if (prefs.getBool("dividers")) return;
  const String dash = "─";
  bool ok = true;
  for (JsonObject c : channels.as<JsonArray>()) {
    if (c["type"] != 4) continue;
    String old = c["name"] | "", name = old;
    name.trim();
    while (name.startsWith(dash)) name = name.substring(dash.length());
    while (name.endsWith(dash)) name = name.substring(0, name.length() - dash.length());
    name.trim();
    name = "─── " + name + " ───";
    if (name == old) continue;
    JsonDocument d;
    d["name"] = name;
    int code = call("PATCH", "/channels/" + c["id"].as<String>(), &d, nullptr, nullptr, "Clearer channel groups");
    Serial.printf("group renamed: HTTP %d\n", code);
    if (code != 200) ok = false;
  }
  if (ok) prefs.putBool("dividers", true);
}

// ---------- Levels ----------
int levelOf(uint32_t xp, uint32_t *into = nullptr, uint32_t *need = nullptr) {
  int l = 0;
  uint32_t n;
  while (xp >= (n = 5 * l * l + 50 * l + 100)) { xp -= n; l++; }
  if (into) *into = xp;
  if (need) *need = n;
  return l;
}
int tierFor(int level) { int t = -1; for (int i = 0; i < NTIERS; i++) if (level >= TIER_LEVEL[i]) t = i; return t; }
Rec *findRec(uint64_t id, bool make) {
  for (auto &r : xpList) if (r.id == id) return &r;
  if (!make) return nullptr;
  if ((int)xpList.size() >= MAX_XP) {  // full: the least active member makes room
    auto low = xpList.begin();
    for (auto it = xpList.begin(); it != xpList.end(); ++it) if (it->xp < low->xp) low = it;
    *low = {id, 0, 0};
    return &*low;
  }
  xpList.push_back({id, 0, 0});
  return &xpList.back();
}
void addXp(uint64_t id, long amount, const String &channel) {
  Rec *r = findRec(id, true);
  int before = levelOf(r->xp);
  long v = (long)r->xp + amount;
  r->xp = v < 0 ? 0 : v > 2000000000L ? 2000000000UL : v;
  xpDirty = true;
  int after = levelOf(r->xp);
  if (after != before && levelUps.size() < 10) levelUps.push_back({str(id), channel, after, before});
}
void onMessage(JsonObject d) {  // called from the gateway: memory only, no web calls
  if (d["guild_id"] != cfg.guild || (d["author"]["bot"] | false) || !d["webhook_id"].isNull()) return;
  int type = d["type"] | 0;
  if (type != 0 && type != 19) return;  // normal messages and replies
  msgsSince++;
  uint64_t id = num(d["author"]["id"] | "0");
  if (!id) return;
  uint32_t sec = millis() / 1000 + 1;
  Rec *r = findRec(id, true);
  if (r->last && sec - r->last < 60) return;  // only messages at least 60 s apart earn XP; the ones in between earn nothing (no slowmode)
  r->last = sec;
  addXp(id, 15 + esp_random() % 11, d["channel_id"] | "");
}
void loadXp() {
  File f = LittleFS.open("/xp.bin", "r");
  if (!f) f = LittleFS.open("/xp.tmp", "r");  // power was lost while saving
  if (!f) return;
  uint32_t head[2] = {0, 0};
  f.read((uint8_t *)head, sizeof head);
  if (head[0] == 0x31505858 && head[1] <= MAX_XP) {
    xpList.resize(head[1]);
    if (f.read((uint8_t *)xpList.data(), head[1] * sizeof(Rec)) != head[1] * sizeof(Rec)) xpList.clear();
    for (auto &r : xpList) r.last = 0;
  }
  f.close();
}
void saveXp() {
  lastSave = millis();
  if (!fsOk || !xpDirty) return;
  File f = LittleFS.open("/xp.tmp", "w");
  if (!f) return;
  uint32_t head[2] = {0x31505858, (uint32_t)xpList.size()};
  size_t want = sizeof head + xpList.size() * sizeof(Rec);
  size_t got = f.write((uint8_t *)head, sizeof head) + f.write((uint8_t *)xpList.data(), xpList.size() * sizeof(Rec));
  f.close();
  if (got != want) return;
  LittleFS.remove("/xp.bin");
  if (LittleFS.rename("/xp.tmp", "/xp.bin")) xpDirty = false;
}
// Gives the reward role for their level and takes away the others they may have.
void syncTier(const String &user, int level, int before) {
  int want = tierFor(level), had = tierFor(before);
  String path = "/guilds/" + cfg.guild + "/members/" + user + "/roles/";
  if (want == had && level > before) return;
  for (int i = 0; i < NTIERS; i++) {
    if (!tierRole[i].length()) continue;
    if (i == want) { if (call("PUT", path + tierRole[i], nullptr, nullptr, nullptr, "Reached level " + String(level)) == 404) return; }
    else if (i == had || level < before) call("DELETE", path + tierRole[i], nullptr, nullptr, nullptr, "Level changed");
  }
}
void announceLevel(const LevelUp &u) {
  syncTier(u.user, u.level, u.before);
  if (u.level <= u.before || !u.channel.length() || !levelsId.length() || lockState != OPEN) return;
  int tier = tierFor(u.level);
  bool reward = tier >= 0 && TIER_LEVEL[tier] == u.level;
  JsonDocument m;
  m["content"] = "<@" + u.user + ">";
  m["allowed_mentions"]["users"].add(u.user);
  JsonObject e = m["embeds"].add<JsonObject>();
  e["color"] = reward ? TIER_COLOR[tier] : PURPLE;
  e["description"] = "🎉 <@" + u.user + "> reached **Level " + String(u.level) + "**!" + (reward ? "\nThey unlocked the **" + String(TIER_NAME[tier]) + "** role." : String("")) + "\n-# " + (u.channel == inviteLogId ? String("Bonus XP for inviting people") : "Chatting in <#" + u.channel + ">") + " • `/rank` to see your progress";
  call("POST", "/channels/" + levelsId + "/messages", &m);
}
String bar(uint32_t into, uint32_t need) {
  int full = need ? into * 12 / need : 0;
  String s;
  for (int i = 0; i < 12; i++) s += i < full ? "▰" : "▱";
  return s;
}
String commas(uint32_t n) { String s = String(n); for (int i = s.length() - 3; i > 0; i -= 3) s = s.substring(0, i) + "," + s.substring(i); return s; }
void showRank(const Action &a) {
  String user = a.target.length() ? a.target : a.user;
  Rec *r = findRec(num(user), false);
  JsonDocument d;
  d["type"] = 4;
  d["data"]["allowed_mentions"]["parse"].to<JsonArray>();
  JsonObject e = d["data"]["embeds"].add<JsonObject>();
  e["color"] = PURPLE;
  if (!r || !r->xp) {
    e["description"] = "<@" + user + "> has not earned any XP yet. Chat in the server to level up!";
    respond(a, d);
    return;
  }
  uint32_t into, need;
  int level = levelOf(r->xp, &into, &need), place = 1, tier = tierFor(level);
  for (auto &x : xpList) if (x.xp > r->xp) place++;
  if (tier >= 0) e["color"] = TIER_COLOR[tier];
  e["title"] = "Level " + String(level);
  e["description"] = "<@" + user + ">" + (tier >= 0 ? " • " + String(TIER_NAME[tier]) : String("")) + "\n\n`" + bar(into, need) + "`  **" + commas(into) + "** / " + commas(need) + " XP to level " + String(level + 1) +
                     "\n\n🏆 Rank **#" + String(place) + "** of " + String(xpList.size()) + " • " + commas(r->xp) + " XP total";
  respond(a, d);
}
void showBoard(const Action &a) {
  std::vector<const Rec *> top;
  for (auto &x : xpList) if (x.xp) top.push_back(&x);
  std::sort(top.begin(), top.end(), [](const Rec *p, const Rec *q) { return p->xp > q->xp; });
  String text;
  const char *medal[] = {"🥇", "🥈", "🥉"};
  for (size_t i = 0; i < top.size() && i < 10; i++)
    text += (i < 3 ? String(medal[i]) : "`" + String(i + 1) + ".`") + " <@" + str(top[i]->id) + "> • Level **" + String(levelOf(top[i]->xp)) + "** • " + commas(top[i]->xp) + " XP\n";
  JsonDocument d;
  d["type"] = 4;
  d["data"]["allowed_mentions"]["parse"].to<JsonArray>();
  JsonObject e = d["data"]["embeds"].add<JsonObject>();
  e["color"] = PURPLE;
  e["title"] = "🏆 Most active members";
  e["description"] = text.length() ? text + "\nChat to earn XP. `/rank` shows your level." : String("Nobody has earned XP yet. Start chatting!");
  respond(a, d);
}

// ---------- Invites (2026-12-22) ----------
// Discord does not say which invite a new member used, so the bot remembers how often each invite was used and looks at
// which number went up. Someone counts for their inviter while they are in the server. Rejoining never counts again.
// A reward, once earned, is kept even if people leave later.
const int MAX_INV = 1000;
std::vector<Inv> invites;     // as last seen
std::vector<InvRec> invRecs;  // everyone seen joining or leaving since tracking started
std::vector<InvPaid> invPaid;
std::deque<Coming> comings;
bool invKnown = false, invSync = false, invTest = false;
uint32_t invWait = 0;
uint64_t invTestBy = 0;
int invTestHad = -1;

// Reads the invite list one invite at a time: each is over 1 KB, so a long list would not fit in memory as a whole.
struct InviteSink : public Stream {
  std::vector<Inv> *out = nullptr;
  String item;
  int depth = 0;
  bool inText = false, escaped = false, done = false, bad = false;
  void parse() {
    JsonDocument d, f;
    f["code"] = f["uses"] = f["max_uses"] = f["expires_at"] = true;
    f["inviter"]["id"] = f["inviter"]["username"] = f["inviter"]["bot"] = true;
    if (deserializeJson(d, item, DeserializationOption::Filter(f))) { bad = true; return; }
    out->push_back({d["code"] | "", d["inviter"]["username"] | "", num(d["inviter"]["id"] | "0"), d["uses"] | 0, d["max_uses"] | 0, (uint32_t)isoTime(d["expires_at"] | ""), 0, d["inviter"]["bot"] | false});
  }
  size_t write(uint8_t c) override {
    int was = depth;
    if (inText) {
      if (escaped) escaped = false;
      else if (c == '\\') escaped = true;
      else if (c == '"') inText = false;
    } else if (c == '"') inText = true;
    else if (c == '{' || c == '[') depth++;
    else if (c == '}' || c == ']') depth--;
    if (was >= 2 || depth >= 2) { if (item.length() < 8000) item += (char)c; else bad = true; }
    if (was == 2 && depth == 1) { parse(); item = ""; }
    if (was == 1 && depth == 0) done = true;
    return 1;
  }
  size_t write(const uint8_t *b, size_t n) override { for (size_t i = 0; i < n; i++) write(b[i]); return n; }
  int available() override { return 0; }
  int read() override { return -1; }
  int peek() override { return -1; }
};
bool readInvites(std::vector<Inv> &list) {
  for (int tries = 0; tries < 3; tries++) {
    list.clear();
    if (!http.begin(tls, "https://discord.com/api/v10/guilds/" + cfg.guild + "/invites")) return false;
    http.setUserAgent("DiscordBot (https://discord.com, 1.0)");
    http.addHeader("Authorization", "Bot " + cfg.token);
    int code = http.GET();
    if (code == 200) {
      InviteSink sink;
      sink.out = &list;
      int n = http.writeToStream(&sink);
      http.end();
      if (n >= 0 && sink.done && !sink.bad) return true;
      Serial.printf("invite list incomplete (%d)\n", n);
      tls.stop();
      continue;
    }
    if (code > 0) http.getString();
    http.end();
    Serial.printf("invite list: HTTP %d\n", code);
    if (code == 429) { delay(2000); continue; }
    if (code > 0) return false;
    tls.stop();
  }
  return false;
}

void loadInvites() {
  File f = LittleFS.open("/invites.bin", "r");
  if (!f) f = LittleFS.open("/invites.tmp", "r");  // power was lost while saving
  if (!f) return;
  uint32_t head[3] = {0, 0, 0};
  f.read((uint8_t *)head, sizeof head);
  if (head[0] == 0x31564E49 && head[1] <= MAX_INV && head[2] <= MAX_INV) {
    size_t a = head[1] * sizeof(InvRec), b = head[2] * sizeof(InvPaid);
    invRecs.resize(head[1]);
    invPaid.resize(head[2]);
    if (f.read((uint8_t *)invRecs.data(), a) != a || f.read((uint8_t *)invPaid.data(), b) != b) { invRecs.clear(); invPaid.clear(); }
  }
  f.close();
}
void saveInvites() {
  if (!fsOk) return;
  File f = LittleFS.open("/invites.tmp", "w");
  if (!f) return;
  uint32_t head[3] = {0x31564E49, (uint32_t)invRecs.size(), (uint32_t)invPaid.size()};
  size_t a = invRecs.size() * sizeof(InvRec), b = invPaid.size() * sizeof(InvPaid);
  size_t got = f.write((uint8_t *)head, sizeof head) + f.write((uint8_t *)invRecs.data(), a) + f.write((uint8_t *)invPaid.data(), b);
  f.close();
  if (got != sizeof head + a + b) { Serial.println("invites could not be saved"); return; }
  LittleFS.remove("/invites.bin");
  LittleFS.rename("/invites.tmp", "/invites.bin");
}
InvRec *findInvited(uint64_t who) { for (auto &r : invRecs) if (r.who == who) return &r; return nullptr; }
void addInvited(uint64_t who, uint64_t by, bool here) {
  if ((int)invRecs.size() >= MAX_INV) {  // full: drop the oldest that counts for nobody, else the oldest who left, else the oldest
    auto it = std::find_if(invRecs.begin(), invRecs.end(), [](const InvRec &r) { return !r.by; });
    if (it == invRecs.end()) it = std::find_if(invRecs.begin(), invRecs.end(), [](const InvRec &r) { return !r.here; });
    invRecs.erase(it == invRecs.end() ? invRecs.begin() : it);
  }
  invRecs.push_back({who, by, (uint8_t)here});
}
int inviteCount(uint64_t by) { int n = 0; for (auto &r : invRecs) if (r.by == by && r.here) n++; return n; }
int invTierFor(int n) { int t = -1; for (int i = 0; i < NINV; i++) if (n >= INV_NEED[i]) t = i; return t; }
int paidTier(uint64_t id) { for (auto &p : invPaid) if (p.id == id) return p.tier; return -1; }
void setPaid(uint64_t id, int tier) {
  for (auto it = invPaid.begin(); it != invPaid.end(); ++it) if (it->id == id) { if (tier < 0) invPaid.erase(it); else it->tier = tier; return; }
  if (tier >= 0) invPaid.push_back({id, tier});
}
String plural(int n) { return "**" + String(n) + (n == 1 ? " invite**" : " invites**"); }
String person(const String &id, const String &name) { return "<@" + id + ">" + (name.length() ? " (`" + name + "`)" : String("")); }
String invRolePath(uint64_t user, int tier) { return "/guilds/" + cfg.guild + "/members/" + str(user) + "/roles/" + invRole[tier]; }
const String &inviteTo() { return invTest ? modlogId : inviteLogId; }  // tests from the PC go to the staff's mod-log

void settleInvites(uint64_t by) {  // gives the reward if they reached a new step
  int n = inviteCount(by), want = invTierFor(n), had = paidTier(by), xp = 0;
  if (want <= had) return;
  int code = invRole[want].length() ? call("PUT", invRolePath(by, want), nullptr, nullptr, nullptr, "Reached " + String(INV_NEED[want]) + " invites") : -1;
  if (code == 404) return;  // the inviter is not in the server any more
  if (code < 200 || code >= 300) {  // tried again when their count next changes
    postEmbed(modlogId, "⚠️ <@" + str(by) + "> reached " + plural(n) + ", but I could not give them the **" + INV_NAME[want] + "** role (error " + String(code) + ").", RED);
    return;
  }
  if (had >= 0 && invRole[had].length()) call("DELETE", invRolePath(by, had), nullptr, nullptr, nullptr, "Replaced by a higher invite role");
  for (int i = had + 1; i <= want; i++) xp += INV_XP[i];
  setPaid(by, want);
  saveInvites();
  addXp(by, xp, invTest ? String("") : inviteLogId);
  JsonDocument m;
  m["content"] = "<@" + str(by) + ">";
  m["allowed_mentions"]["parse"].to<JsonArray>();
  if (!invTest) { m["allowed_mentions"].remove("parse"); m["allowed_mentions"]["users"].add(str(by)); }
  JsonObject e = m["embeds"].add<JsonObject>();
  e["color"] = INV_COLOR[want];
  e["description"] = "🎁 <@" + str(by) + "> reached " + plural(n) + "!\nThey got the **" + INV_NAME[want] + "** role and **" + commas(xp) + " bonus XP**." + (want + 1 < NINV ? "\n-# Next reward at " + String(INV_NEED[want + 1]) + " invites" : String(""));
  call("POST", "/channels/" + inviteTo() + "/messages", &m);
}

void memberLeft(const Coming &c) {
  InvRec *r = findInvited(num(c.id));
  if (!r) addInvited(num(c.id), 0, false);  // was here before tracking started: remembered so rejoining does not count
  else if (r->here) r->here = 0;
  else return;
  uint64_t by = r ? r->by : 0;
  saveInvites();
  if (by) postEmbed(inviteTo(), "👋 " + person(c.id, c.name) + " left. They were invited by <@" + str(by) + ">, who now has " + plural(inviteCount(by)) + ".", GREY);
}

// Finds the invite whose number went up. Returns false to be called again in a moment.
bool memberJoined(Coming &c) {
  std::vector<Inv> fresh, hits;
  bool got = readInvites(fresh);
  if (got && invKnown) {
    for (auto &n : fresh) {
      int before = 0;
      for (auto &o : invites) if (o.code == n.code) before = o.uses;
      if (n.uses > before) { hits.push_back(n); hits.back().uses = before; }
    }
    for (auto &o : invites) {  // an invite with a use limit disappears when its last use is taken
      bool still = false;
      for (auto &n : fresh) still = still || n.code == o.code;
      if (still || !o.max || o.uses + 1 < o.max || (o.exp && o.exp <= now())) continue;
      if (o.gone && (int32_t)(c.at - o.gone) > 30000) continue;  // deleted by hand well before this
      hits.push_back(o);
    }
  }
  if (hits.empty() && (!got || invKnown) && c.tries < 2) { c.tries++; return false; }
  bool sure = !hits.empty();
  for (auto &h : hits) if (h.by != hits[0].by) sure = false;  // people joined at the same moment with different invites
  bool more = false;  // others waiting still need to see the numbers that went up
  for (auto &x : comings) more = more || (!x.left && x.id != c.id);
  if (got && (sure || !more)) {
    if (sure) for (auto &n : fresh) for (size_t i = 0; i < hits.size(); i++) if (n.code == hits[i].code) n.uses = hits[i].uses + (i == 0);
    invites = fresh;
    invKnown = true;
  }

  uint64_t who = num(c.id), by = sure ? hits[0].by : 0;
  String text = "📨 " + person(c.id, c.name) + " joined";
  uint32_t color = PURPLE;
  InvRec *r = findInvited(who);
  if (r) {
    bool was = r->here;
    r->here = 1;
    by = r->by;
    color = GREY;
    text += " again. " + (by ? "They were first invited by <@" + str(by) + ">, who " + (was ? "still has " : "is back to ") + plural(inviteCount(by)) + "." : String("They were here before, so it does not count as a new invite."));
  } else if (by && !hits[0].bot && by != who) {
    addInvited(who, by, true);
    text += ", invited by " + person(str(by), hits[0].name) + ", who now has " + plural(inviteCount(by)) + ".";
    long made = created(c.id);
    if (!invTest && now() - made < 7 * 86400) text += "\n⚠️ New account, made <t:" + String(made) + ":R>";
  } else {
    addInvited(who, 0, true);
    color = GREY;
    if (by && hits[0].bot) text += " through **" + hits[0].name + "**.";
    else text += sure ? String(".") : String(". I could not tell which invite they used.");
    by = 0;
  }
  if (sure) text += "\n-# Invite code " + hits[0].code;
  saveInvites();
  postEmbed(inviteTo(), text, color);
  int mine = paidTier(who);  // someone with a reward came back: Discord took the role when they left
  if (mine >= 0 && invRole[mine].length()) call("PUT", invRolePath(who, mine), nullptr, nullptr, nullptr, "Invite role given back");
  if (by) settleInvites(by);
  return true;
}
void inviteStep() {
  invWait = 0;
  if (invSync && (!invKnown || comings.empty())) {  // after every connect: people who joined meanwhile were missed
    std::vector<Inv> fresh;
    if (readInvites(fresh)) { invites = fresh; invKnown = true; invSync = false; Serial.printf("watching %u invites\n", (unsigned)invites.size()); return; }
    invWait = (millis() + 30000) | 1;
    if (comings.empty()) return;
  }
  Coming &c = comings.front();
  if (c.left) memberLeft(c);
  else if (!memberJoined(c)) { invWait = (millis() + 1500) | 1; return; }
  comings.pop_front();
}
void onInviteEvent(JsonObject d, bool made) {  // from the gateway: memory only
  if (d["guild_id"] != cfg.guild) return;
  String code = d["code"] | "";
  for (auto &i : invites) if (i.code == code) { if (!made) i.gone = millis() | 1; return; }
  uint32_t age = d["max_age"] | 0;
  if (made) invites.push_back({code, d["inviter"]["username"] | "", num(d["inviter"]["id"] | "0"), d["uses"] | 0, d["max_uses"] | 0, age ? now() + age : 0, 0, d["inviter"]["bot"] | false});
}
void onComing(JsonObject d, bool left) {
  if (comings.size() >= 30) { invSync = true; return; }  // a raid
  comings.push_back({d["user"]["id"].as<String>(), d["user"]["username"] | "", (uint32_t)millis(), left, 0});
}
void showInvites(const Action &a) {
  String user = a.target.length() ? a.target : a.user;
  uint64_t id = num(user);
  int n = inviteCount(id), left = 0, tier = paidTier(id), next = max(tier, invTierFor(n)) + 1;
  for (auto &r : invRecs) if (r.by == id && !r.here) left++;
  JsonDocument d;
  d["type"] = 4;
  d["data"]["allowed_mentions"]["parse"].to<JsonArray>();
  JsonObject e = d["data"]["embeds"].add<JsonObject>();
  e["color"] = tier >= 0 ? INV_COLOR[tier] : PURPLE;
  e["description"] = "📨 <@" + user + "> has " + plural(n) + (left ? " (" + String(left) + " more left the server)" : String("")) + (tier >= 0 ? "\nReward: **" + String(INV_NAME[tier]) + "**" : String("")) +
                     (next < NINV ? "\n\n`" + bar(min(n, INV_NEED[next]), INV_NEED[next]) + "`  **" + String(n) + "** / " + String(INV_NEED[next]) + " for **" + INV_NAME[next] + "** and " + commas(INV_XP[next]) + " XP" : String("\n\nThey have every reward!"));
  respond(a, d);
}
void invitePanel() {  // posted once and pinned
  if (!inviteLogId.length() || prefs.isKey("invmsg")) return;
  String list;
  for (int i = 0; i < NINV; i++) list += "**" + String(INV_NEED[i]) + " invites:** " + INV_NAME[i] + " role and " + commas(INV_XP[i]) + " bonus XP\n";
  JsonDocument m, made, filter;
  JsonObject e = m["embeds"].add<JsonObject>();
  e["color"] = PURPLE;
  e["title"] = "📨 Invite people, get rewards";
  e["description"] = "Make your own invite link and share it with friends. When someone joins with it, it shows up here.\n\n" + list + "\nSomeone counts as long as they stay in the server, and only the first time they join. Type `/invites` to see how many you have.";
  filter["id"] = true;
  if (call("POST", "/channels/" + inviteLogId + "/messages", &m, &made, &filter) != 200) return;
  String id = made["id"].as<String>();
  prefs.putString("invmsg", id);
  call("PUT", "/channels/" + inviteLogId + "/pins/" + id);
}
// "INVTEST JOIN <id> <name> <code>", "INVTEST LEFT <id> <name>" and "INVTEST RESET" over USB: pretend someone (id under 1000)
// joined with that invite. Posts go to mod-log. RESET undoes it, including the reward.
void inviteTest(const String &args) {
  char verb[8] = "", id[8] = "", name[33] = "", code[33] = "";
  sscanf(args.c_str(), "%7s %7s %32s %32s", verb, id, name, code);
  String v = verb;
  if (v == "RESET") {
    invRecs.erase(std::remove_if(invRecs.begin(), invRecs.end(), [](const InvRec &r) { return r.who < 1000; }), invRecs.end());
    int now_ = invTestBy ? paidTier(invTestBy) : -1, xp = 0;
    if (now_ > invTestHad) {
      call("DELETE", invRolePath(invTestBy, now_), nullptr, nullptr, nullptr, "Invite test undone");
      if (invTestHad >= 0) call("PUT", invRolePath(invTestBy, invTestHad), nullptr, nullptr, nullptr, "Invite test undone");
      for (int i = invTestHad + 1; i <= now_; i++) xp += INV_XP[i];
      addXp(invTestBy, -xp, "");
      setPaid(invTestBy, invTestHad);
    }
    saveInvites();
    invTest = false;
    invTestBy = 0;
    invSync = true;
    Serial.printf("INVTEST RESET OK records=%u took_back_xp=%d\n", (unsigned)invRecs.size(), xp);
    return;
  }
  if (!num(id) || num(id) >= 1000 || !comings.empty()) { Serial.println("INVTEST BAD"); return; }
  bool left = v == "LEFT", found = left;
  for (auto &i : invites) if (!left && i.code == code) {
    found = true;
    i.uses--;
    if (!invTestBy) { invTestBy = i.by; invTestHad = paidTier(i.by); }
  }
  if (!found) { Serial.println("INVTEST BAD unknown invite"); return; }
  invTest = true;
  comings.push_back({id, name, (uint32_t)millis(), left, 0});
  inviteStep();
  Serial.printf("INVTEST DONE waiting=%u inviter_count=%d tier=%d\n", (unsigned)comings.size(), inviteCount(invTestBy), paidTier(invTestBy));
}

// ---------- Roadmap (2026-12-20) ----------
// 🗺️・roadmap holds one post with the total and one post per phase (roadmap.h). Under each phase is a menu of its tasks:
// the owner or a Co-Founder picks one and gets a private panel to choose who does it (up to 3) and its status.
// New people on a task get a DM. The channel itself is made from the PC, not here.
std::vector<TaskRec> tasks;  // only the tasks someone has changed
String roadmapId;
uint32_t rmDirty = 0, rmWait = 0;  // posts to rewrite: bit 0 = the total, bit n = phase n
const char *STATUS_ICON[] = {"⬜", "🔨", "✅"}, *STATUS_NAME[] = {"Not started", "In progress", "Done"};

const RoadTask *roadTask(int id, int *phase) {
  for (int p = 0; p < NPHASES; p++)
    for (int i = 0; i < PHASES[p].count; i++)
      if (PHASES[p].tasks[i].id == id) { *phase = p + 1; return &PHASES[p].tasks[i]; }
  return nullptr;
}
TaskRec taskRec(const RoadTask &t) {
  for (auto &x : tasks) if (x.id == t.id) return x;
  return {{0, 0, 0}, t.id, t.start};
}
void loadTasks() {
  File f = LittleFS.open("/roadmap.bin", "r");
  if (!f) f = LittleFS.open("/roadmap.tmp", "r");  // power was lost while saving
  if (!f) return;
  size_t size = f.size();
  if (size % sizeof(TaskRec) == 0 && size / sizeof(TaskRec) <= 300) {
    tasks.resize(size / sizeof(TaskRec));
    if (f.read((uint8_t *)tasks.data(), size) != size) tasks.clear();
  }
  f.close();
}
bool saveTask(const TaskRec &r) {
  bool found = false;
  for (auto &x : tasks) if (x.id == r.id) { x = r; found = true; }
  if (!found) tasks.push_back(r);
  if (!fsOk) return false;
  File f = LittleFS.open("/roadmap.tmp", "w");
  if (!f) return false;
  size_t size = tasks.size() * sizeof(TaskRec), got = f.write((uint8_t *)tasks.data(), size);
  f.close();
  if (got != size) return false;
  LittleFS.remove("/roadmap.bin");
  return LittleFS.rename("/roadmap.tmp", "/roadmap.bin");
}
String peopleOn(const TaskRec &r) {
  String s;
  for (uint64_t u : r.who) if (u) s += (s.length() ? " <@" : "<@") + str(u) + ">";
  return s;
}
void roadmapMessage(int n, JsonDocument &m) {
  m["allowed_mentions"]["parse"].to<JsonArray>();
  JsonObject e = m["embeds"].add<JsonObject>();
  if (!n) {
    int done = 0, doing = 0, total = 0;
    for (auto &p : PHASES) for (int i = 0; i < p.count; i++) {
      uint8_t s = taskRec(p.tasks[i]).status;
      total++;
      done += s == DONE;
      doing += s == DOING;
    }
    e["color"] = PURPLE;
    e["title"] = "🌀 Ukishima roadmap";
    e["description"] = "Everything between now and launch, in order. The map and combat come first, because the rest is built on them.\n\n`" + bar(done, total) + "`  **" + String(done) + " of " + String(total) + "** tasks done, " + String(doing) + " in progress\n\n"
                       "⬜ Not started   🔨 In progress   ✅ Done\n\n"
                       "**Founder and Co-Founders:** use the menu under a phase to pick a task, then choose who does it and set its status. I DM people when they get a new task.";
    return;
  }
  const RoadPhase &p = PHASES[n - 1];
  String text;
  int done = 0;
  JsonObject menu = buttonRow(m.as<JsonVariant>()).add<JsonObject>();
  menu["type"] = 3;
  menu["custom_id"] = "rmpick:" + String(n);
  menu["placeholder"] = "Assign or update a task (Founder and Co-Founders)";
  for (int i = 0; i < p.count; i++) {
    TaskRec r = taskRec(p.tasks[i]);
    String who = peopleOn(r);
    done += r.status == DONE;
    text += String(STATUS_ICON[r.status]) + " " + p.tasks[i].text + (who.length() ? " • " + who : String("")) + "\n";
    JsonObject o = menu["options"].add<JsonObject>();
    o["label"] = p.tasks[i].text;
    o["value"] = String(p.tasks[i].id);
    o["emoji"]["name"] = STATUS_ICON[r.status];
  }
  e["color"] = done == p.count ? GREEN : PURPLE;
  e["title"] = p.title;
  e["description"] = text + "\n**Finished when:** " + p.goal;
  e["footer"]["text"] = String(done) + " of " + String(p.count) + " done";
}
void startRoadmap() {  // after the channels are known: rewrite every post if the list or the channel changed
  if (!roadmapId.length()) return;
  bool moved = prefs.getString("rmch", "") != roadmapId;
  if (moved) { prefs.remove("rmmsgs"); prefs.putString("rmch", roadmapId); }
  if (moved || prefs.getUInt("rmver") != ROADMAP_VERSION) rmDirty = (1UL << (NPHASES + 1)) - 1;
}
void roadmapStep() {  // one post per loop, the lowest first, so new posts come out in order
  int n = 0;
  while (!(rmDirty >> n & 1)) n++;
  uint64_t ids[16] = {};
  if (prefs.isKey("rmmsgs")) prefs.getBytes("rmmsgs", ids, sizeof ids);
  JsonDocument m, made, filter;
  filter["id"] = true;
  roadmapMessage(n, m);
  String path = "/channels/" + roadmapId + "/messages";
  int code = ids[n] ? call("PATCH", path + "/" + str(ids[n]), &m, &made, &filter) : 404;
  if (code == 404) {  // not posted yet, or deleted by hand
    code = call("POST", path, &m, &made, &filter);
    if (code == 200) { ids[n] = num(made["id"] | "0"); prefs.putBytes("rmmsgs", ids, sizeof ids); }
  }
  if (code != 200) { Serial.printf("roadmap post %d: HTTP %d\n", n, code); rmWait = (millis() + 30000) | 1; return; }
  rmDirty &= ~(1UL << n);
  if (!rmDirty && prefs.getUInt("rmver") != ROADMAP_VERSION) { prefs.putUInt("rmver", ROADMAP_VERSION); Serial.println("roadmap posted"); }
}
// The private panel for one task. kind 4 = open it, 7 = redraw it after a change.
bool taskPanel(const Action &a, const RoadTask &t, int phase, int kind, const String &note) {
  TaskRec r = taskRec(t);
  String who = peopleOn(r);
  for (bool preset : {true, false}) {  // if Discord refuses the preselected people (say one left), show an empty picker
    JsonDocument d;
    d["type"] = kind;
    JsonVariant x = d["data"].to<JsonVariant>();
    x["flags"] = 64;
    x["allowed_mentions"]["parse"].to<JsonArray>();
    x["content"] = "**" + String(t.text) + "**\n" + PHASES[phase - 1].title + "\n\n" + STATUS_ICON[r.status] + " " + STATUS_NAME[r.status] + "\n👤 " + (who.length() ? who : String("Nobody yet")) + (note.length() ? "\n\n" + note : String(""));
    JsonObject menu = buttonRow(x).add<JsonObject>();
    menu["type"] = 5;  // a list of the server's members
    menu["custom_id"] = "rmwho:" + String(t.id);
    menu["placeholder"] = "Who does this? (up to 3, none = unassign)";
    menu["min_values"] = 0;
    menu["max_values"] = 3;
    if (preset) for (uint64_t u : r.who) if (u) {
      JsonObject v = menu["default_values"].add<JsonObject>();
      v["id"] = str(u);
      v["type"] = "user";
    }
    JsonArray row = buttonRow(x);
    for (int s = 0; s < 3; s++) button(row, s == r.status ? (s == DONE ? 3 : 1) : 2, STATUS_NAME[s], "rmst:" + String(t.id) + "-" + String(s), STATUS_ICON[s], s == r.status);
    if (respond(a, d)) return true;
    if (!who.length()) return false;
  }
  return false;
}
void roadmapAction(const Action &a, const String &verb, const String &arg) {
  if (!a.boss) return whisper(a, "Only the Founder and Co-Founders can assign or change tasks.");
  int phase = 0;
  const RoadTask *t = roadTask(verb == "rmpick" ? (a.picks.empty() ? 0 : a.picks[0].toInt()) : arg.toInt(), &phase);
  if (!t) return whisper(a, "That task is not on the roadmap any more.");
  if (verb == "rmpick") { taskPanel(a, *t, phase, 4, ""); return; }
  TaskRec r = taskRec(*t), old = r;
  if (verb == "rmst") r.status = constrain(arg.substring(arg.indexOf('-') + 1).toInt(), 0, 2);
  else for (size_t i = 0; i < 3; i++) r.who[i] = i < a.picks.size() ? num(a.picks[i]) : 0;
  bool saved = saveTask(r);
  rmDirty |= 1UL << phase | 1;
  rmWait = 0;
  taskPanel(a, *t, phase, 7, saved ? "✅ Saved" : "⚠️ Changed, but I could not store it. It may be lost if I restart.");
  if (verb != "rmwho") return;
  String closed;
  for (uint64_t u : r.who) {
    if (!u || u == num(a.user) || u == old.who[0] || u == old.who[1] || u == old.who[2]) continue;
    if (!dmText(str(u), "📌 You have a new task", "**" + String(t->text) + "**\n" + PHASES[phase - 1].title + "\n\nAssigned by <@" + a.user + ">. The full plan is in <#" + roadmapId + ">.", PURPLE)) closed += " <@" + str(u) + ">";
  }
  if (!closed.length()) return;
  JsonDocument d;
  d["content"] = "⚠️ Assigned, but I could not DM" + closed + ", so please tell them yourself.";
  d["flags"] = 64;
  d["allowed_mentions"]["parse"].to<JsonArray>();
  call("POST", "/webhooks/" + appId + "/" + a.token, &d);
}

void changeXp(const Action &a) {
  if (!(a.perms & P_ADMIN)) return whisper(a, "Only admins can change XP.");
  if (!a.target.length() || a.number == 0) return whisper(a, "Pick a member and an amount (use a minus sign to take XP away).");
  Rec *r = findRec(num(a.target), true);
  int before = levelOf(r->xp);
  addXp(num(a.target), a.number, "");
  int after = levelOf(r->xp);
  whisper(a, String(a.number > 0 ? "Gave " : "Took ") + commas(abs(a.number)) + " XP " + (a.number > 0 ? "to" : "from") + " <@" + a.target + ">. They are now level " + String(after) + " with " + commas(r->xp) + " XP." + (after != before ? " Their level role is being updated." : ""));
  postEmbed(modlogId, "🏆 **XP changed** for <@" + a.target + ">: " + (a.number > 0 ? "+" : "") + String(a.number) + " (now level " + String(after) + ")\n**By:** <@" + a.user + ">", PURPLE);
}
// ---------- Rules posts (2026-12-25) ----------
// moderator-rules and developer-rules each hold one embed with an Edit button. Only the owner and Co-Founders can use it.
bool readRules(const Action &a, const String &message, JsonDocument &m) {
  JsonDocument filter;
  for (const char *k : {"title", "description", "color"}) filter["embeds"][0][k] = true;
  return call("GET", "/channels/" + a.channel + "/messages/" + message, nullptr, &m, &filter) == 200 && m["embeds"].size();
}
void rulesEdit(const Action &a) {
  if (!a.boss) return whisper(a, "Only the Founder and Co-Founders can edit the rules.");
  JsonDocument m, d;
  if (!readRules(a, a.message, m)) return whisper(a, "I could not read the rules. Please try again.");
  d["type"] = 9;
  d["data"]["custom_id"] = "rulessave:" + a.message;
  d["data"]["title"] = "Edit the rules";
  JsonArray list = d["data"]["components"].to<JsonArray>();
  JsonObject c = formField(list, "Title", nullptr, 4);
  c["custom_id"] = "title";
  c["style"] = 1;
  c["max_length"] = 200;
  c["value"] = m["embeds"][0]["title"];
  c = formField(list, "Rules", "**bold**, ### heading and - bullet all work here.", 4);
  c["custom_id"] = "text";
  c["style"] = 2;
  c["max_length"] = 4000;
  c["value"] = m["embeds"][0]["description"];
  respond(a, d);
}
void rulesSave(const Action &a, const String &message) {
  if (!a.boss) return whisper(a, "Only the Founder and Co-Founders can edit the rules.");
  if (!think(a)) return;
  JsonDocument form, m;
  if (deserializeJson(form, a.form)) return editReply(a, "Something went wrong reading the form. Nothing was changed.");
  String title = field(form, "title"), text = field(form, "text");
  if (!title.length() || !text.length()) return editReply(a, "The title and the rules can't be empty. Nothing was changed.");
  if (!readRules(a, message, m)) return editReply(a, "I could not find the rules post. Nothing was changed.");
  m["embeds"][0]["title"] = title;
  m["embeds"][0]["description"] = text;
  int code = call("PATCH", "/channels/" + a.channel + "/messages/" + message, &m);
  editReply(a, code == 200 ? "✅ The rules are updated." : "❌ Discord did not accept the change, so nothing was changed.");
}

// ---------- Work log (2026-12-26) ----------
// The post in 📝・work-log has a "Log my work" button. It opens a form (what they did, how long it took) and the answer is
// posted in that channel. The newest entry carries the button too, so nobody has to scroll up for it.
void workStart(const Action &a) {
  JsonDocument d;
  d["type"] = 9;
  d["data"]["custom_id"] = "workform:x";
  d["data"]["title"] = "Log my work";
  JsonArray list = d["data"]["components"].to<JsonArray>();
  textField(list, "What did you do today?", nullptr, "what", true, 3, 1500, "Finished the shop menu and fixed the door animation");
  // Menus instead of a text box, so the weekly summary can add the time up. A menu holds at most 25 choices.
  JsonObject h = formField(list, "Hours", "How long did you work on it?", 3);
  h["custom_id"] = "hours";
  h["placeholder"] = "Hours";
  for (int i = 0; i <= 24; i++) {
    JsonObject o = h["options"].add<JsonObject>();
    o["label"] = String(i) + (i == 1 ? " hour" : " hours");
    o["value"] = String(i);
  }
  JsonObject mi = formField(list, "Minutes", nullptr, 3);
  mi["custom_id"] = "minutes";
  for (int i = 0; i < 60; i += 5) {
    JsonObject o = mi["options"].add<JsonObject>();
    o["label"] = String(i) + " minutes";
    o["value"] = String(i);
    if (!i) o["default"] = true;
  }
  respond(a, d);
}
String duration(int minutes) {
  int h = minutes / 60, m = minutes % 60;
  return h && m ? String(h) + " h " + String(m) + " min" : h ? String(h) + " h" : String(m) + " min";
}
int minutesOf(String s) {  // "2 h 30 min", and the older free text like "2 hours 30 minutes" or "1.5 hours"; 0 = not understood
  s.toLowerCase();
  float total = 0;
  for (size_t i = 0; i < s.length();) {
    if (!isdigit((uint8_t)s[i])) { i++; continue; }
    size_t start = i;
    while (i < s.length() && (isdigit((uint8_t)s[i]) || s[i] == '.')) i++;
    float n = s.substring(start, i).toFloat();
    while (i < s.length() && s[i] == ' ') i++;
    if (i < s.length() && s[i] == 'h') total += n * 60;
    else if (i < s.length() && s[i] == 'm') total += n;
  }
  return (int)(total + 0.5f);
}
void workSubmit(const Action &a) {
  if (!think(a)) return;
  JsonDocument form, m, made, filter;
  if (deserializeJson(form, a.form)) return editReply(a, "Something went wrong reading the form. Please try again.");
  String what = field(form, "what");
  int minutes = field(form, "hours").toInt() * 60 + field(form, "minutes").toInt();
  if (!what.length() || minutes <= 0) return editReply(a, "Please say what you did and pick how long it took. Nothing was logged." + (what.length() ? "\n\nThis is what you wrote, so you can copy it:\n" + what : String("")));
  String took = duration(minutes);
  m["allowed_mentions"]["parse"].to<JsonArray>();
  JsonObject e = m["embeds"].add<JsonObject>();
  e["color"] = PURPLE;
  e["description"] = what;
  JsonArray fs = e["fields"].to<JsonArray>();
  addField(fs, "Who", "<@" + a.user + "> (" + a.name + ")", true);
  addField(fs, "Time worked", took, true);
  addField(fs, "Date", "<t:" + String(now()) + ":D>", true);
  button(buttonRow(m.as<JsonVariant>()), 2, "Log my work", "work:x", "📝");
  filter["id"] = true;
  if (call("POST", "/channels/" + a.channel + "/messages", &m, &made, &filter) != 200) return editReply(a, "❌ I could not save that. Please try again in a minute.");
  editReply(a, "✅ Logged. Nice work!");
  String last = prefs.getString("worklast", "");  // take the button off the entry before this one
  prefs.putString("worklast", made["id"].as<String>());
  if (last.length()) {
    JsonDocument d;
    d["components"].to<JsonArray>();
    call("PATCH", "/channels/" + a.channel + "/messages/" + last, &d);
  }
}

// Weekly summary (2026-12-26): every Sunday at 8 PM Eastern, one post in 👑・owners-chat with everyone's hours and what they
// did, and who on the team logged nothing. Read from the work-log channel itself, so deleting an entry there takes it out.
struct Worker { String id, text; int minutes, entries, unclear, hidden; };
bool workSummary(uint32_t from, uint32_t to, bool post) {  // post = false only prints it over USB
  std::vector<Worker> list;
  String before;
  for (int page = 0; page < 200; page++) {  // newest first, 5 at a time to spare the memory
    JsonDocument msgs, filter;
    filter[0]["id"] = true;
    filter[0]["embeds"][0]["description"] = true;
    filter[0]["embeds"][0]["fields"][0]["name"] = filter[0]["embeds"][0]["fields"][0]["value"] = true;
    if (call("GET", "/channels/" + workLogId + "/messages?limit=5" + (before.length() ? "&before=" + before : String("")), nullptr, &msgs, &filter) != 200) return false;
    bool older = false;
    for (JsonObject m : msgs.as<JsonArray>()) {
      before = m["id"].as<String>();
      uint32_t at = created(before);
      if (at < from) { older = true; break; }
      JsonObject e = m["embeds"][0];
      String who = e["fields"][0]["value"] | "";
      if (at >= to || e["fields"][0]["name"] != "Who" || !who.startsWith("<@")) continue;
      String id = who.substring(2, who.indexOf('>'));
      Worker *w = nullptr;
      for (auto &x : list) if (x.id == id) w = &x;
      if (!w) { list.push_back({id, "", 0, 0, 0, 0}); w = &list.back(); }
      int took = minutesOf(e["fields"][1]["value"] | "");
      w->minutes += took;
      w->entries++;
      if (!took) w->unclear++;
      String what = e["description"] | "";
      what.replace("\n", " ");
      if (w->text.length() < 1200) w->text = "- " + cut(what, 200) + " (" + String(e["fields"][1]["value"] | "") + ")\n" + w->text;  // oldest on top
      else w->hidden++;
    }
    if (older || msgs.size() < 5) break;
  }
  String none;  // Vortex Team or Lead Developer without an entry; the Founder and Co-Founders are left out, they read this
  bool knowTeam = teamRole.length() > 0;
  if (knowTeam) {
    String after = "0";
    for (int page = 0; page < 80; page++) {
      JsonDocument people, filter;
      filter[0]["user"]["id"] = filter[0]["user"]["bot"] = filter[0]["roles"] = true;
      if (call("GET", "/guilds/" + cfg.guild + "/members?limit=25&after=" + after, nullptr, &people, &filter) != 200) { knowTeam = false; break; }
      for (JsonObject p : people.as<JsonArray>()) {
        after = p["user"]["id"].as<String>();
        if ((p["user"]["bot"] | false) || after == ownerId || isCoFounder(p) || !(hasRole(p, teamRole) || hasRole(p, leadDevRole))) continue;
        bool logged = false;
        for (auto &x : list) if (x.id == after) logged = true;
        if (!logged && none.length() < 1500) none += (none.length() ? ", <@" : "<@") + after + ">";
      }
      if (people.size() < 25) break;
    }
  }
  std::sort(list.begin(), list.end(), [](const Worker &x, const Worker &y) { return x.minutes > y.minutes; });
  std::vector<String> parts(1);
  parts[0] = "<t:" + String(from) + ":D> to <t:" + String(to) + ":D>\n\n";
  auto add = [&](const String &s) { if (parts.back().length() + s.length() > 3900) parts.push_back(""); parts.back() += s; };
  if (list.empty()) add("Nobody logged any work this week.\n\n");
  for (auto &w : list)
    add("<@" + w.id + "> **" + duration(w.minutes) + "** (" + String(w.entries) + (w.entries == 1 ? " entry" : " entries") + ")\n" + w.text +
        (w.hidden ? "- and " + String(w.hidden) + " earlier\n" : String("")) + (w.unclear ? "- " + String(w.unclear) + " not counted, the time was unclear\n" : String("")) + "\n");
  if (!knowTeam) add("I could not read the team list, so I can't say who logged nothing.");
  else if (none.length()) add("**Logged nothing:** " + none);
  for (size_t i = 0; i < parts.size(); i++) {
    if (!post) { Serial.println(parts[i]); continue; }
    JsonDocument m;
    m["allowed_mentions"]["parse"].to<JsonArray>();
    JsonObject e = m["embeds"].add<JsonObject>();
    e["color"] = PURPLE;
    e["title"] = i ? "📊 This week's work (more)" : "📊 This week's work";
    e["description"] = parts[i];
    if (call("POST", "/channels/" + ownersId + "/messages", &m) != 200 && !i) return false;  // nothing posted yet, so it can safely try again
  }
  return true;
}
uint32_t lastSunday(int weeksBack) {  // the newest Sunday 8 PM that has passed, or one further back
  time_t n = time(nullptr);
  struct tm t;
  localtime_r(&n, &t);
  bool early = t.tm_wday == 0 && t.tm_hour < 20;
  t.tm_mday -= t.tm_wday + (early ? 7 : 0) + 7 * weeksBack;
  t.tm_hour = 20;
  t.tm_min = t.tm_sec = 0;
  t.tm_isdst = -1;
  return mktime(&t);
}
bool summaryStep() {  // true if it did something; if the board was off on Sunday it posts as soon as it is back
  static uint32_t wait = 0;
  if (wait && (int32_t)(millis() - wait) < 0) return false;
  wait = millis() + 60000;
  if (lockState != OPEN || !workLogId.length() || !ownersId.length() || now() < 1700000000) return false;
  uint32_t due = lastSunday(0), done = prefs.getUInt("worksum", 0);
  if (!done) { prefs.putUInt("worksum", due); return false; }  // first start: wait for the next Sunday
  if (done >= due) return false;
  bool ok = workSummary(lastSunday(1), due, true);
  Serial.printf("weekly summary: %s\n", ok ? "posted" : "FAILED");
  if (ok) prefs.putUInt("worksum", due);
  else wait = millis() + 600000;
  return true;
}

// ---------- Lockdown ----------
void setLock(uint8_t s) { lockState = s; prefs.putUChar("lock", s); }
bool saveHidden() {
  if (hidden.empty()) { prefs.remove("hidden"); return true; }
  size_t size = hidden.size() * sizeof(Hidden);
  return prefs.putBytes("hidden", hidden.data(), size) == size;
}

// The passcode itself is never stored, only a salted hash.
void hashCode(const String &code, const uint8_t *salt, uint8_t *out) {
  mbedtls_sha256_context x;
  mbedtls_sha256_init(&x);
  for (int i = 0; i < 10000; i++) {
    mbedtls_sha256_starts(&x, 0);
    mbedtls_sha256_update(&x, i ? out : salt, i ? 32 : 16);
    mbedtls_sha256_update(&x, salt, 16);
    mbedtls_sha256_update(&x, (const uint8_t *)code.c_str(), code.length());
    mbedtls_sha256_finish(&x, out);
  }
  mbedtls_sha256_free(&x);
}
bool setCode(const String &code) {
  uint8_t data[48];
  esp_fill_random(data, 16);
  hashCode(code, data, data + 16);
  wrongCodes = 0;
  codeWait = 0;
  return prefs.putBytes("code", data, sizeof data) == sizeof data;
}
bool codeMatches(const String &code) {
  uint8_t data[48], got[32], diff = 0;
  if (prefs.getBytes("code", data, sizeof data) != sizeof data) return false;
  hashCode(code, data, got);
  for (int i = 0; i < 32; i++) diff |= got[i] ^ data[16 + i];
  return !diff;
}

// /lockdown, /unlock and /leaves open a private pop-up, so the passcode never appears in a channel.
void askCode(const Action &a) {
  bool lock = a.command == "lockdown", unlock = a.command == "unlock";
  if (!ownerId.length() || a.user != ownerId) return whisper(a, "Only the server owner can use this command.");
  if (!prefs.isKey("code")) return whisper(a, "No passcode has been set yet. It is set on the PC that the bot's board plugs into.");
  if (lock && lockState != OPEN) return whisper(a, "The server is already locked. Use `/unlock` to open it.");
  if (unlock && lockState == OPEN) return whisper(a, "The server is not locked.");
  JsonDocument d;
  d["type"] = 9;
  d["data"]["custom_id"] = lock ? "dolock:x" : unlock ? "dounlock:x" : "doleaves:x";
  d["data"]["title"] = lock ? "Lock down the server" : unlock ? "Unlock the server" : "Open the leave log";
  JsonObject label = d["data"]["components"].add<JsonObject>();
  label["type"] = 18;
  label["label"] = "Passcode";
  label["component"]["type"] = 4;
  label["component"]["custom_id"] = "code";
  label["component"]["style"] = 1;
  label["component"]["max_length"] = 64;
  respond(a, d);
}
bool checkCode(const Action &a) {  // call after think()
  if (!ownerId.length() || a.user != ownerId) { editReply(a, "Only the server owner can use this command."); return false; }
  if (codeWait && (int32_t)(millis() - codeWait) < 0) { editReply(a, "Too many wrong passcodes. Try again in a few minutes."); return false; }
  codeWait = 0;
  if (codeMatches(a.text)) { wrongCodes = 0; return true; }
  if (++wrongCodes >= 5) { wrongCodes = 0; codeWait = (millis() + 600000) | 1; }
  editReply(a, codeWait ? "❌ Wrong passcode. That was 5 wrong tries, so wait 10 minutes." : "❌ Wrong passcode.");
  postEmbed(modlogId, "🔐 Wrong passcode entered by <@" + a.user + ">", RED);
  return false;
}

// ---------- Leave log ----------
int leaveCount() {
  if (!LittleFS.exists("/leaves.bin")) return 0;
  File f = LittleFS.open("/leaves.bin", "r");
  int n = f ? f.size() / sizeof(LeaveRec) : 0;
  if (f) f.close();
  return n;
}
bool copyLeaves(int from, int count) {  // keeps only this part of the list
  File in = LittleFS.open("/leaves.bin", "r"), out = LittleFS.open("/leaves.tmp", "w");
  LeaveRec r;
  bool ok = in && out && in.seek(from * sizeof r);
  for (int i = 0; ok && i < count; i++) ok = in.read((uint8_t *)&r, sizeof r) == sizeof r && out.write((uint8_t *)&r, sizeof r) == sizeof r;
  if (in) in.close();
  if (out) out.close();
  return ok && LittleFS.rename("/leaves.tmp", "/leaves.bin");  // replaces the old file in one step
}
bool logLeave(const String &id, const String &name) {
  if (!fsOk) return false;
  int n = leaveCount();
  if (n >= MAX_LEAVES) copyLeaves(n - (MAX_LEAVES - 100), MAX_LEAVES - 100);
  LeaveRec r = {num(id), now(), ""};
  strlcpy(r.name, name.c_str(), sizeof r.name);
  File f = LittleFS.open("/leaves.bin", "a");
  if (!f) return false;
  bool ok = f.write((uint8_t *)&r, sizeof r) == sizeof r;
  f.close();
  if (!ok) Serial.println("a leave could not be saved");
  return ok;
}
String leaveLines(int page, int total) {  // newest first
  String text;
  File f = LittleFS.open("/leaves.bin", "r");
  if (!f) return text;
  for (int i = total - 1 - page * LEAVES_PAGE, k = 0; i >= 0 && k < LEAVES_PAGE; i--, k++) {
    LeaveRec r;
    if (!f.seek(i * sizeof r) || f.read((uint8_t *)&r, sizeof r) != sizeof r) break;
    r.name[sizeof r.name - 1] = 0;
    text += "`" + String(r.name) + "` <@" + str(r.id) + "> left <t:" + String(r.at) + ":f>\n";
  }
  f.close();
  return text;
}
void fillLeaves(JsonObject d, int page) {
  int total = leaveCount(), pages = max(1, (total + LEAVES_PAGE - 1) / LEAVES_PAGE);
  page = constrain(page, 0, pages - 1);
  JsonObject e = d["embeds"].add<JsonObject>();
  e["color"] = PURPLE;
  e["title"] = "🚪 Leave log";
  e["description"] = total ? leaveLines(page, total) : String("Nobody has left since this log was started.");
  e["footer"]["text"] = String(total) + (total == 1 ? " entry" : " entries") + ", page " + String(page + 1) + " of " + String(pages) + ". Only you can see this.";
  d["allowed_mentions"]["parse"].to<JsonArray>();
  d["components"].to<JsonArray>();
  if (pages > 1) {
    JsonArray row = buttonRow(d);
    button(row, 2, "Newer", "leaves:" + String(page - 1), nullptr, page == 0);
    button(row, 2, "Older", "leaves:" + String(page + 1), nullptr, page == pages - 1);
  }
}
void openLeaves(const Action &a) {
  if (!think(a) || !checkCode(a)) return;
  JsonDocument d;
  fillLeaves(d.to<JsonObject>(), 0);
  call("PATCH", "/webhooks/" + appId + "/" + a.token + "/messages/@original", &d);
}
void turnLeaves(const Action &a, int page) {  // the buttons only exist on the private answer, after the passcode
  if (!ownerId.length() || a.user != ownerId) return whisper(a, "Only the server owner can use this.");
  JsonDocument d;
  d["type"] = 7;
  fillLeaves(d["data"].to<JsonObject>(), page);
  respond(a, d);
}
void leaveTest() {  // "LEAVETEST" over USB: adds a pretend leave, reads it back and removes it again
  int before = leaveCount();
  bool added = logLeave("999", "leave_test");
  bool found = added && leaveCount() == before + 1 && leaveLines(0, before + 1).startsWith("`leave_test` <@999> left <t:");
  JsonDocument d;
  fillLeaves(d.to<JsonObject>(), 0);
  size_t size = measureJson(d);
  bool undone = added && (before ? copyLeaves(0, before) : LittleFS.remove("/leaves.bin")) && leaveCount() == before;
  Serial.printf("LEAVETEST added=%d found=%d undone=%d entries=%d size=%u\n", added, found, undone, leaveCount(), (unsigned)size);
}

void showLockChannel(JsonArray list, bool visible) {  // visible = everyone can read, nobody but admins can write
  uint64_t quiet = 1ULL << 6 | 1ULL << 11 | 1ULL << 35 | 1ULL << 36 | 1ULL << 38;  // reactions, messages, threads
  overwrite(list, cfg.guild, 0, visible ? str(P_VIEW | 1ULL << 16).c_str() : "0", str(visible ? quiet : quiet | P_VIEW).c_str());
}
int setLockChannel(bool visible) {
  JsonDocument d;
  showLockChannel(d["permission_overwrites"].to<JsonArray>(), visible);
  return call("PATCH", "/channels/" + prefs.getString("lockch", "0"), &d);
}

// Roles change the whole server at once, so they go first. Returns Discord's error, or "" if it worked.
String setRoles(bool visible) {
  JsonDocument roles, filter;
  filter[0]["id"] = filter[0]["permissions"] = true;
  if (call("GET", "/guilds/" + cfg.guild + "/roles", nullptr, &roles, &filter) != 200) return "I could not read the roles.";
  for (JsonObject r : roles.as<JsonArray>()) {
    uint64_t id = num(r["id"] | "0"), perms = num(r["permissions"] | "0");
    for (auto &x : hidden) if (!x.channel && x.id == id) {
      uint64_t want = visible ? perms | P_VIEW : perms & ~P_VIEW;
      if (want == perms) continue;
      JsonDocument d, error;
      d["permissions"] = str(want);
      int code = call("PATCH", "/guilds/" + cfg.guild + "/roles/" + str(id), &d, &error, nullptr, visible ? "Server unlocked" : "Server locked down");
      if (code != 200) return "Discord refused to change a role: " + String(error["message"] | "no reply");
    }
  }
  return "";
}

bool setChannel(uint64_t channel, bool visible) {
  JsonDocument ch, filter;
  filter["permission_overwrites"] = true;
  int code = call("GET", "/channels/" + str(channel), nullptr, &ch, &filter);
  if (code == 404) return true;  // deleted meanwhile
  if (code != 200) return false;
  bool change = false;
  for (JsonObject o : ch["permission_overwrites"].as<JsonArray>())
    for (auto &x : hidden) if (x.channel == channel && x.id == num(o["id"] | "0")) {
      uint64_t allow = num(o["allow"] | "0"), want = visible ? allow | P_VIEW : allow & ~P_VIEW;
      if (want != allow) { o["allow"] = str(want); change = true; }
    }
  return !change || call("PATCH", "/channels/" + str(channel), &ch, nullptr, nullptr, visible ? "Server unlocked" : "Server locked down") == 200;
}
void queueChannels() {
  lockQueue.clear();
  failed.clear();
  lockTries = 0;
  for (auto &x : hidden) if (x.channel && (lockQueue.empty() || lockQueue.back() != x.channel)) lockQueue.push_back(x.channel);
}

// Hides everything. Returns what went wrong, or "" if it worked; lockStep() then does the staff and ticket channels.
String lockNow() {
  hidden.clear();
  uint64_t lockCh = 0;
  {
    JsonDocument roles, filter;
    filter[0]["id"] = filter[0]["permissions"] = true;
    if (call("GET", "/guilds/" + cfg.guild + "/roles", nullptr, &roles, &filter) != 200) return "❌ I could not read the roles, so nothing was changed. Please try again.";
    for (JsonObject r : roles.as<JsonArray>()) {
      uint64_t perms = num(r["permissions"] | "0");
      if ((perms & P_VIEW) && !(perms & P_ADMIN)) hidden.push_back({0, num(r["id"] | "0")});
    }
  }
  {
    JsonDocument channels, filter;
    filter[0]["id"] = filter[0]["name"] = filter[0]["permission_overwrites"][0]["id"] = filter[0]["permission_overwrites"][0]["allow"] = true;
    if (call("GET", "/guilds/" + cfg.guild + "/channels", nullptr, &channels, &filter) != 200) return "❌ I could not read the channels, so nothing was changed. Please try again.";
    for (JsonObject ch : channels.as<JsonArray>()) {
      uint64_t id = num(ch["id"] | "0");
      if (String(ch["name"] | "").endsWith("server-locked-down")) { lockCh = id; continue; }
      for (JsonObject o : ch["permission_overwrites"].as<JsonArray>())  // staff channels and tickets
        if (num(o["allow"] | "0") & P_VIEW) hidden.push_back({id, num(o["id"] | "0")});
    }
  }
  if (lockCh) {
    prefs.putString("lockch", str(lockCh));
    if (setLockChannel(true) != 200) return "❌ I could not open the lockdown channel, so nothing was changed.";
  } else {
    JsonDocument d, made;
    d["name"] = "🔒・server-locked-down";
    d["type"] = 0;
    d["position"] = 0;
    d["topic"] = "The server is locked down. Updates will be posted here.";
    showLockChannel(d["permission_overwrites"].to<JsonArray>(), true);
    int code = call("POST", "/guilds/" + cfg.guild + "/channels", &d, &made);
    if (code != 201 && code != 200) return "❌ I could not create the lockdown channel, so nothing was changed.";
    prefs.putString("lockch", made["id"].as<String>());
  }
  if (!saveHidden()) { setLockChannel(false); return "❌ I could not save what to restore, so nothing was locked."; }
  setLock(LOCKING);
  String error = setRoles(false);
  if (error.length()) {
    if (setRoles(true).length()) return "❌ " + error + " I could not undo it either. Use `/unlock` in a minute.";
    setLockChannel(false);
    setLock(OPEN);
    hidden.clear();
    saveHidden();
    return "❌ " + error + " The server is not locked.";
  }
  postEmbed(prefs.getString("lockch"), "# 🔒 Server Locked Down\nAll channels are hidden for now. Please wait here for updates.", RED);
  queueChannels();
  return "";
}

void lockServer(const Action &a) {
  if (!think(a) || !checkCode(a)) return;
  if (lockState != OPEN) return editReply(a, "The server is already locked.");
  String error = lockNow();
  if (error.length()) return editReply(a, error);
  lockAction = a;
}

// ---------- Raid protection ----------
int64_t sentAt(uint64_t id) { return (int64_t)(id >> 22) + 1420070400000LL; }  // a Discord ID holds the time it was made
int64_t isoTime(const char *s) {  // "2026-12-26T18:04:05.123000+00:00" in ms, or 0
  int y, mo, d, h, mi, sec;
  if (!s || sscanf(s, "%d-%d-%dT%d:%d:%d", &y, &mo, &d, &h, &mi, &sec) != 6) return 0;
  y -= mo <= 2;  // days since 1970
  int64_t era = y / 400, yoe = y - era * 400, doy = (153 * (mo + (mo > 2 ? -3 : 9)) + 2) / 5 + d - 1;
  int64_t days = era * 146097 + yoe * 365 + yoe / 4 - yoe / 100 + doy - 719468;
  return (days * 86400 + h * 3600 + mi * 60 + sec) * 1000;
}
void raidSeen(const String &why) {
  if (!why.length() || raidWhy.length() || lockState != OPEN) return;
  raidWhy = why;
  raidTries = 0;
  raidWait = 0;
  Serial.printf("RAID: %s\n", why.c_str());
}
void raidJoin(JsonObject d) {  // from the gateway: memory only
  if (int64_t at = isoTime(d["joined_at"] | "")) raidSeen(raid.joined(at));
}
void raidMessage(JsonObject d) {
  if (d["guild_id"] != cfg.guild || d["type"] == 7 || d["author"]["id"] == appId) return;  // 7 = Discord's join message; our own posts don't count
  uint64_t id = num(d["id"] | "0");
  if (!id) return;
  int64_t at = sentAt(id), came = isoTime(d["member"]["joined_at"] | "");
  raidSeen(raid.message(at, num(d["channel_id"] | "0"), came && at - came < RAID_NEW_MS));
}
bool pauseInvites(bool pause) {  // nobody can join while paused; Discord allows 24 hours at most
  JsonDocument d;
  d["invites_disabled_until"] = nullptr;
  d["dms_disabled_until"] = nullptr;
  if (pause) {
    char until[32];
    time_t t = time(nullptr) + 86400 - 300;
    struct tm g;
    gmtime_r(&t, &g);
    strftime(until, sizeof until, "%Y-%m-%dT%H:%M:%SZ", &g);
    d["invites_disabled_until"] = until;
  }
  int code = call("PUT", "/guilds/" + cfg.guild + "/incident-actions", &d, nullptr, nullptr, pause ? "Raid protection" : "Server unlocked");
  if (code == 200) prefs.putBool("invpause", pause);
  return code == 200;
}
void raidLock() {
  String error = lockNow(), why = raidWhy;
  if (error.length() && lockState == OPEN && ++raidTries < 5) { raidWait = (millis() + 3000) | 1; return; }
  raidWhy = "";
  raid.clear();
  if (error.length()) {
    postEmbed(modlogId, "🚨 **This looks like a raid** (" + why + "), but I could not lock the server.\n" + error, RED);
    if (ownerId.length()) dmText(ownerId, "🚨 Raid: I could not lock the server", why + ".\n" + error + "\nPlease use `/lockdown`.", RED);
    return;
  }
  lockWhy = "Raid protection: " + why;
  bool paused = pauseInvites(true);
  joins.clear();
  if (ownerId.length()) dmText(ownerId, "🚨 Raid: the server is locked", "I locked the server because " + why + ".\n" + (paused ? "Invites are paused for 24 hours, so nobody new can join.\n" : "I could not pause invites, so people can still join.\n") + "When it is over, use `/unlock` in the server. That turns invites back on too.", RED);
}
// "RAIDTEST" over USB: pretend raids and pretend busy moments go through the same rules. Nothing on the server changes.
void raidTest() {
  int bad = 0;
  auto check = [&](const char *name, bool want, bool got) { if (want != got) bad++; Serial.printf("RAIDTEST %s raid=%d %s\n", name, got, want == got ? "ok" : "WRONG"); };
  auto run = [](int people, int64_t joinGap, int count, int64_t gap, int channels, bool fresh) {
    RaidWatch w;
    int64_t at = 1800000000000LL;
    bool hit = false;
    for (int i = 0; i < people; i++) { at += joinGap; hit |= w.joined(at).length() > 0; }
    for (int i = 0; i < count; i++) { at += gap; hit |= w.message(at, 100 + i % channels, fresh).length() > 0; }
    return hit;
  };
  check("join_flood", true, run(10, 500, 0, 0, 1, false));
  check("nine_joins", false, run(9, 100, 0, 0, 1, false));
  check("steady_joins", false, run(60, 5000, 0, 0, 1, false));
  check("spam_every_channel", true, run(0, 0, 30, 100, 10, false));
  check("busy_one_channel", false, run(0, 0, 200, 100, 1, false));
  check("busy_three_channels", false, run(0, 0, 200, 100, 3, false));
  check("normal_chat", false, run(3, 20000, 200, 1000, 6, false));
  check("new_people_spam", true, run(6, 3000, 12, 300, 1, true));
  check("new_people_chat", false, run(6, 3000, 60, 2000, 3, true));
  check("time_parsing", true, isoTime("2026-12-26T18:04:05.123000+00:00") == 1798308245000LL && isoTime("2024-02-29T00:00:00+00:00") == 1709164800000LL && sentAt(175928847299117063ULL) == 1462015105796LL);
  Serial.printf("RAIDTEST DONE wrong=%d owner=%d modlog=%d members_intent=%d lock=%d\n", bad, ownerId.length() > 0, modlogId.length() > 0, (intents & INTENT_MEMBERS) != 0, lockState);
}
void unlockServer(const Action &a) {
  if (!think(a) || !checkCode(a)) return;
  if (lockState == OPEN) return editReply(a, "The server is not locked.");
  setLock(UNLOCKING);
  String error = setRoles(true);
  if (error.length()) { setLock(LOCKED); return editReply(a, "❌ " + error + " The server is still locked. Please try `/unlock` again."); }
  lockAction = a;
  queueChannels();
}

void lockStep() {  // one channel per loop, so the bot stays responsive
  bool visible = lockState == UNLOCKING;
  if (lockResume) {
    if (setRoles(visible).length() && ++lockTries < 5) return delay(2000);
    lockResume = false;
    lockTries = 0;
  }
  if (!lockQueue.empty()) {
    uint64_t ch = lockQueue.front();
    lockQueue.pop_front();
    if (setChannel(ch, visible)) lockTries = 0;
    else if (++lockTries < 3) { lockQueue.push_front(ch); delay(500); }
    else {
      lockTries = 0;
      for (auto &x : hidden) if (x.channel == ch) failed.push_back(x);
    }
    return;
  }
  bool known = lockAction.token.length();  // not after a restart
  String who = known ? "\n**By:** <@" + lockAction.user + ">" : !visible && lockWhy.length() ? "\n**Why:** " + lockWhy : String("");
  int bad = 0;
  uint64_t last = 0;
  for (auto &x : failed) if (x.channel != last) { last = x.channel; bad++; }
  if (!visible) {
    setLock(LOCKED);
    String text = bad ? "⚠️ Locked, but " + String(bad) + " staff or ticket channels could not be hidden." : String("🔒 The server is locked. Use `/unlock` to open it again.");
    if (known) editReply(lockAction, text);
    postEmbed(modlogId, "🔒 **Server locked down**" + who, RED);
  } else {
    hidden = failed;  // keep only what still has to be restored
    saveHidden();
    if (bad) {
      setLock(LOCKED);
      if (known) editReply(lockAction, "⚠️ The public channels are back, but " + String(bad) + " staff or ticket channels are not. Please use `/unlock` again.");
    } else {
      bool tidy = setLockChannel(false) == 200;
      setLock(OPEN);
      raid.clear();
      if (prefs.getBool("invpause") && !pauseInvites(false)) postEmbed(modlogId, "⚠️ I could not turn invites back on. They come back by themselves within 24 hours, or turn them on in Server Settings, Invites.", RED);
      if (known) editReply(lockAction, String("🔓 The server is unlocked and every channel is back.") + (tidy ? "" : " I could not hide the lockdown channel, so please hide it by hand."));
      postEmbed(modlogId, "🔓 **Server unlocked**" + who, PURPLE);
    }
  }
  failed.clear();
  lockWhy = "";
  lockAction = Action();
}

// ---------- Reports and questions ----------
// Anyone can report a message: right-click it, Apps, Report Message, or /report. The bot reads it itself (judge() in brain.h).
// If it is clearly bad, the bot deletes it and times out or bans the writer by how bad it is, then staff check it in reports.
// Only the message counts, never what the reporter says, so a made-up report cannot get anyone punished.
bool adminRole(const String &id);
const char *const AI_NOTE = "I'm an AI bot, so this could be wrong. Staff will check it.";
bool digitsOnly(const String &s) {
  if (s.length() < 15 || s.length() > 20) return false;
  for (char c : s) if (!isDigit(c)) return false;
  return true;
}
// 200 = found. safe = staff and studio leads: the bot never punishes them by itself. until = when a running timeout ends.
int lookUp(const String &user, bool &safe, long &until) {
  JsonDocument m, filter;
  filter["roles"] = filter["communication_disabled_until"] = true;
  int code = call("GET", "/guilds/" + cfg.guild + "/members/" + user, nullptr, &m, &filter);
  if (code != 200) return code;
  JsonObject o = m.as<JsonObject>();
  safe = user == ownerId || isStaff(o) || isCoFounder(o) || hasRole(o, leadDevRole);
  for (JsonVariant r : o["roles"].as<JsonArray>()) if (adminRole(r.as<String>())) safe = true;
  until = isoTime(m["communication_disabled_until"] | "");
  return code;
}
int timeOutFor(const String &user, long minutes, const String &why) {
  JsonDocument d;
  if (minutes > 0) {
    time_t until = time(nullptr) + minutes * 60;
    char stamp[32];
    strftime(stamp, sizeof stamp, "%Y-%m-%dT%H:%M:%SZ", gmtime(&until));
    d["communication_disabled_until"] = stamp;
  } else d["communication_disabled_until"] = nullptr;
  return call("PATCH", "/guilds/" + cfg.guild + "/members/" + user, &d, nullptr, nullptr, why);
}
bool worked(int code) { return code >= 200 && code < 300; }

std::deque<std::pair<uint64_t, uint32_t>> reporters;  // who reported when: one report every 30 seconds
std::deque<uint64_t> reportedIds;                     // the newest reported messages, so one message is handled once
void report(const Action &in) {
  Action a = in;
  if (!reportsId.length()) return whisper(a, "I could not find the reports channel. Please open a support ticket instead.");
  if (a.target == a.user) return whisper(a, "You can't report yourself.");
  if (a.target == appId) return whisper(a, "That's me. If I did something wrong, please open a support ticket.");
  while (!reporters.empty() && millis() - reporters.front().second > 30000) reporters.pop_front();
  for (auto &r : reporters) if (r.first == num(a.user)) return whisper(a, "Please wait 30 seconds between reports.");
  if (!think(a)) return;
  if (a.link.length()) {  // /report with a message link: https://discord.com/channels/server/channel/message
    int at = a.link.indexOf("/channels/");
    String rest = at < 0 ? String("") : a.link.substring(at + 10);
    rest.trim();
    rest.replace("/", ":");
    a.quoteChannel = part(rest, 1);
    a.quoteId = part(rest, 2);
    if (part(rest, 0) != cfg.guild || !digitsOnly(a.quoteChannel) || !digitsOnly(a.quoteId)) return editReply(a, "That is not a message link from this server. Right-click the message (hold it on a phone) and choose **Copy Message Link**, or use **Apps → Report Message** there.");
    JsonDocument m, filter;
    filter["content"] = filter["author"]["id"] = filter["attachments"][0]["id"] = true;
    if (call("GET", "/channels/" + a.quoteChannel + "/messages/" + a.quoteId, nullptr, &m, &filter) != 200) return editReply(a, "I could not find that message. It may be deleted already. You can still send `/report` without the link.");
    if (m["author"]["id"] != a.target) return editReply(a, "That message was written by someone else. Please check the person or the link.");
    a.quote = m["content"] | "";
    a.quoteFiles = m["attachments"].size();
  }
  if (a.quoteId.length()) {
    if (std::find(reportedIds.begin(), reportedIds.end(), num(a.quoteId)) != reportedIds.end()) return editReply(a, "Thanks! Someone already reported that message, and staff have it.");
  }

  Verdict v = judge(a.quote);
  bool safe = false, here = false, deleted = false;
  long until = 0;
  int found = a.targetBot ? 0 : lookUp(a.target, safe, until);
  here = found == 200;
  String did, undo;
  if (v.level && (safe || a.targetBot)) did = "Nothing. I never act on staff or bots by myself.";
  else if (v.level && !here && found != 404) did = "Nothing. I could not check who this is.";
  else if (v.level) {
    String why = "AI bot (could be wrong, staff will check): " + v.why;
    deleted = worked(call("DELETE", "/channels/" + a.quoteChannel + "/messages/" + a.quoteId, nullptr, nullptr, nullptr, why));
    did = deleted ? "Deleted the message" : "⚠️ Could not delete the message";
    long minutes = LEVEL_MINUTES[v.level];
    String what = LEVEL_TEXT[v.level];
    if (minutes > 0 && !here) did += ". They already left the server, so no timeout";
    else if (minutes > 0 && until > (long)now() + minutes * 60) did += ". They already have a longer timeout";
    else {
      String text = "**What happened:** " + String(minutes < 0 ? "you were banned" : "you got a " + what) + " and your message was " + (deleted ? "deleted" : "reported") + ".\n**Reason:** " + v.why + "\n\n⚠️ " + AI_NOTE;
      if (minutes < 0) text += " If I got it wrong, they will lift the ban and you can come back with https://discord.gg/vMtu6utgzp";
      else text += (places[1].id.length() ? " If I got it wrong, tell them in <#" + places[1].id + "> when the timeout ends." : String(""));
      bool told = false;
      if (minutes < 0 && here) told = dmText(a.target, "🤖 Automatic moderation", text, RED);  // after a ban the DM can't arrive
      JsonDocument ban;
      ban["delete_message_seconds"] = 0;
      int code = minutes < 0 ? call("PUT", "/guilds/" + cfg.guild + "/bans/" + a.target, &ban, nullptr, nullptr, why) : timeOutFor(a.target, minutes, why);
      if (worked(code)) {
        if (minutes > 0) told = dmText(a.target, "🤖 Automatic moderation", text, RED);
        undo = minutes < 0 ? "ban" : "time";
        did += " and gave a **" + what + "**" + (told ? "" : " (their DMs are closed, so they were not told why)");
      } else did += ". ⚠️ The " + what + " failed (error " + String(code) + ")";
    }
  } else did = "Nothing. " + String(!a.quoteId.length() ? "No message was attached, so I could not check it." : !a.quote.length() ? "There is no text in it that I can read." : v.why.length() ? "I'm not sure: " + v.why + "." : "I did not see anything clearly bad.") + " Please have a look.";

  JsonDocument m;
  m["content"] = "<@&" + cfg.mod + ">" + (leadModRole.length() ? " <@&" + leadModRole + ">" : String(""));
  m["allowed_mentions"]["roles"].add(cfg.mod);
  if (leadModRole.length()) m["allowed_mentions"]["roles"].add(leadModRole);
  JsonObject e = m["embeds"].add<JsonObject>();
  e["color"] = v.level ? RED : 0xF59E0B;
  e["title"] = v.level ? "🚨 Report: " + v.why : String("🚨 New report");
  e["description"] = cut(a.quote.length() ? a.quote : a.quoteId.length() ? String("(no text)") : String("(no message attached)"), 3000);
  JsonArray fs = e["fields"].to<JsonArray>();
  addField(fs, "Reported", "<@" + a.target + "> (" + a.targetName + ")", true);
  addField(fs, "Reported by", "<@" + a.user + "> (" + a.name + ")", true);
  if (a.quoteId.length()) addField(fs, "Where", "<#" + a.quoteChannel + ">" + (deleted ? String("") : " [Open the message](https://discord.com/channels/" + cfg.guild + "/" + a.quoteChannel + "/" + a.quoteId + ")"), true);
  if (a.quoteFiles) addField(fs, "Files", String(a.quoteFiles) + (deleted ? " (deleted with the message)" : " (I can't check these)"), true);
  if (a.text.length()) addField(fs, "What they said about it", cut(a.text, 900), false);
  addField(fs, "What I did", did, false);
  e["footer"]["text"] = "I'm an AI bot and can be wrong. Please check this.";
  JsonArray row = buttonRow(m.as<JsonVariant>());
  if (undo.length()) button(row, 3, undo == "ban" ? "Wrong, lift the ban" : "Wrong, end the timeout", "repundo:" + undo + ":" + a.target, nullptr);
  if (a.quoteId.length() && !deleted) button(row, 2, "Delete message", "repdel:" + a.quoteChannel + ":" + a.quoteId, "🗑️");
  if (!a.targetBot && !undo.length()) button(row, 2, "Timeout 1 hour", "reptime:" + a.target, "⏳");
  if (undo != "ban") button(row, 4, "Ban", "repban:" + a.target, "🔨");
  button(row, 1, "Handled", "repdone:x", "✅");
  int code = call("POST", "/channels/" + reportsId + "/messages", &m);
  bool posted = code == 200;
  if (undo.length()) postEmbed(modlogId, "🤖 **Automatic " + String(LEVEL_TEXT[v.level]) + "** <@" + a.target + "> (" + a.targetName + ")\n**By:** Vortex Bot, after a report\n**Reason:** " + v.why + "\n" + AI_NOTE, RED);
  if (!posted && !deleted) return editReply(a, "❌ I could not send your report (error " + String(code) + "). Please open a support ticket.");
  reporters.push_back({num(a.user), (uint32_t)millis()});
  if (reporters.size() > 50) reporters.pop_front();
  if (a.quoteId.length()) reportedIds.push_back(num(a.quoteId));
  if (reportedIds.size() > 50) reportedIds.pop_front();
  editReply(a, "✅ Thanks, staff have your report. Only they can see who sent it." + String(deleted ? " I removed the message." : "") + (a.quoteId.length() ? "" : "\nTip: right-click a message (hold it on a phone), then **Apps → Report Message**, and I can check it right away."));
}

// The buttons under a report. Same limits as the slash commands: only an admin can act on staff.
void reportButton(const Action &a, const String &verb, const String &arg) {
  if (!a.staff) return whisper(a, "Only staff can do that.");
  bool boss = a.perms & P_ADMIN;
  if (verb == "repdone") {
    JsonDocument ack;
    ack["type"] = 6;
    if (respond(a, ack)) markDone(a, "Handled by " + a.name, "✅");
    return;
  }
  uint64_t need = verb == "repdel" ? P_MESSAGES : verb == "repban" || arg.startsWith("ban:") ? P_BAN : P_TIMEOUT;
  if (!(a.perms & need) && !boss) return whisper(a, "You do not have permission to do that.");
  if (!think(a)) return;
  String user = verb == "repundo" ? part(arg, 1) : arg, who = "<@" + user + ">", by = " by <@" + a.user + ">", why = "After a report (by " + a.name + ")", done;
  int code;
  if (verb == "repdel") {
    code = call("DELETE", "/channels/" + part(arg, 0) + "/messages/" + part(arg, 1), nullptr, nullptr, nullptr, why);
    if (code == 404) return editReply(a, "That message is already gone.");
    done = "🗑️ Message **deleted**" + by;
  } else if (verb == "repundo") {
    bool ban = arg.startsWith("ban:");
    code = ban ? call("DELETE", "/guilds/" + cfg.guild + "/bans/" + user, nullptr, nullptr, nullptr, why) : timeOutFor(user, 0, why);
    if (ban && code == 404) return editReply(a, "They are not banned any more.");
    done = String(ban ? "🔓 Ban lifted" : "⌛ Timeout ended") + " for " + who + by + ". The bot got it wrong.";
  } else {
    bool safe = false;
    long until = 0;
    int found = lookUp(user, safe, until);
    if (found != 200 && found != 404) return editReply(a, "❌ I could not check who that is. Please try again.");
    if (safe && !boss) return editReply(a, "Only an admin can use this on a staff member.");
    if (user == a.user) return editReply(a, "You cannot use this on yourself.");
    if (verb == "reptime") {
      if (until > (long)now() + 3600) return editReply(a, "They already have a longer timeout.");
      code = timeOutFor(user, 60, why);
      done = "⏳ " + who + " **timed out** for 1 hour" + by;
    } else {
      JsonDocument d;
      d["delete_message_seconds"] = 0;
      code = call("PUT", "/guilds/" + cfg.guild + "/bans/" + user, &d, nullptr, nullptr, why);
      done = "🔨 " + who + " **banned**" + by;
    }
  }
  if (!worked(code)) return editReply(a, code == 403 ? "❌ Discord would not let me do that." : code == 404 ? "❌ They are not in the server any more." : "❌ That did not work (error " + String(code) + "). Please try again.");
  editReply(a, "✅ Done.");
  staffNote(a, done, GREY);
  if (verb != "repdel") postEmbed(modlogId, done + "\n**Reason:** a report", RED);
}

// Questions: someone mentions the bot. It only answers about this server, from the list in brain.h.
String answerFor(int topic) {
  String s = topic < 0 ? NO_ANSWER : !strcmp(TOPICS[topic].key, "mod") && !modOpen ? MOD_CLOSED : TOPICS[topic].answer;
  for (auto &p : places) s.replace("{" + String(p.name) + "}", p.id.length() ? "<#" + p.id + ">" : "#" + String(p.name));
  return s;
}
void onMention(JsonObject d) {  // from the gateway: memory only
  if (d["guild_id"] != cfg.guild || (d["author"]["bot"] | false) || !d["webhook_id"].isNull() || lockState != OPEN || asks.size() >= 4) return;
  const char *text = d["content"] | "";
  if (!strstr(text, ("<@" + appId + ">").c_str()) && !strstr(text, ("<@!" + appId + ">").c_str())) return;
  static std::deque<std::pair<uint64_t, uint32_t>> askers;  // one answer every 8 seconds per person
  while (!askers.empty() && millis() - askers.front().second > 8000) askers.pop_front();
  uint64_t me = num(d["author"]["id"] | "0");
  for (auto &x : askers) if (x.first == me) return;
  askers.push_back({me, (uint32_t)millis()});
  asks.push_back({d["channel_id"] | "", d["id"] | "", d["author"]["id"] | "", String(text).substring(0, 400)});
}
void answer(const Ask &q) {
  int t = wordsOf(q.text).empty() ? NTOPICS - 2 : topicFor(q.text);  // only a mention = hello
  JsonDocument m;
  m["content"] = answerFor(t);
  m["message_reference"]["message_id"] = q.message;
  m["message_reference"]["fail_if_not_exists"] = false;
  m["allowed_mentions"]["parse"].to<JsonArray>();
  m["allowed_mentions"]["replied_user"] = true;
  int code = call("POST", "/channels/" + q.channel + "/messages", &m);
  Serial.printf("question answered with %s: HTTP %d\n", t < 0 ? "none" : TOPICS[t].key, code);
}
void brainTest() {
  int bad = 0;
  for (auto &c : ASK_CASES) {
    int t = topicFor(c.text);
    String got = t < 0 ? "" : TOPICS[t].key;
    if (got != c.want) { bad++; Serial.printf("WRONG ask \"%s\": got %s, want %s\n", c.text, got.c_str(), c.want); }
  }
  for (auto &c : JUDGE_CASES) {
    Verdict v = judge(c.text);
    if (v.level != c.want) { bad++; Serial.printf("WRONG judge \"%s\": got %d (%s), want %d\n", c.text, v.level, v.why.c_str(), c.want); }
  }
  int linked = 0;
  for (auto &p : places) if (p.id.length()) linked++;
  Serial.printf("BRAINTEST DONE wrong=%d of %d, reports=%d, channels=%d/%d\n", bad, (int)(sizeof ASK_CASES / sizeof ASK_CASES[0] + sizeof JUDGE_CASES / sizeof JUDGE_CASES[0]), reportsId.length() > 0, linked, (int)(sizeof places / sizeof places[0]));
}
void handle(const Action &a) {
  if (a.command.length()) {
    Serial.printf("command %s, free heap %lu\n", a.command.c_str(), (unsigned long)ESP.getFreeHeap());
    const String &c = a.command;
    if (c == "ban" || c == "unban") moderate(a, P_BAN);
    else if (c == "kick") moderate(a, P_KICK);
    else if (c == "timeout" || c == "untimeout" || c == "warn") moderate(a, P_TIMEOUT);
    else if (c == "clear") moderate(a, P_MESSAGES);
    else if (c == "lockdown" || c == "unlock" || c == "leaves") askCode(a);
    else if (c == "rank") showRank(a);
    else if (c == "leaderboard") showBoard(a);
    else if (c == "xp") changeXp(a);
    else if (c == "add") addToTicket(a);
    else if (c == "remove") removeFromTicket(a);
    else if (c == "suggest") suggest(a);
    else if (c == "invites") showInvites(a);
    else if (c == "report" || c == "Report Message") report(a);
    return;
  }
  int colon = a.custom.indexOf(':');
  String verb = a.custom.substring(0, colon), arg = a.custom.substring(colon + 1);
  Serial.printf("action %s, free heap %lu\n", verb.c_str(), (unsigned long)ESP.getFreeHeap());
  if (verb == "open" && arg == "join" && appsId.length()) applyStart(a);  // the old ticket button now opens the form
  else if (verb == "open") { for (auto &t : TYPES) if (arg == t.key) return openTicket(a, t); }
  else if (verb == "apply") applyStart(a);
  else if (verb == "applyform") applySubmit(a);
  else if (verb == "modapply") modStart(a);
  else if (verb == "modform") modSubmit(a);
  else if (verb == "appok") applyAccept(a, arg);
  else if (verb == "appno") applyDenyAsk(a, arg);
  else if (verb == "appnoform") applyDeny(a, arg);
  else if (verb == "appchat") { bool mod = a.channel == modAppsId; if (canDecide(a, mod)) openTicket(a, TYPES[4], arg, mod ? leadModRole : leadDevRole); }
  else if (verb == "rulesedit") rulesEdit(a);
  else if (verb == "rulessave") rulesSave(a, arg);
  else if (verb == "work") workStart(a);
  else if (verb == "workform") workSubmit(a);
  else if (verb == "testpings") togglePings(a);
  else if (verb == "rmpick" || verb == "rmwho" || verb == "rmst") roadmapAction(a, verb, arg);
  else if (verb == "claim") claimTicket(a, arg);
  else if (verb == "unclaim") unclaimTicket(a, arg);
  else if (verb == "pass") passAsk(a, arg);
  else if (verb == "passto") passTicket(a, arg);
  else if (verb == "close") askClose(a, arg);
  else if (verb == "closeyes") closeTicket(a, arg);
  else if (verb == "delete") deleteTicket(a);
  else if (verb == "dolock") lockServer(a);
  else if (verb == "dounlock") unlockServer(a);
  else if (verb == "doleaves") openLeaves(a);
  else if (verb == "leaves") turnLeaves(a, arg.toInt());
  else if (verb.startsWith("rep")) reportButton(a, verb, arg);
}

// ---------- Gateway ----------
void beat() {
  String s = seq < 0 ? String("{\"op\":1,\"d\":null}") : "{\"op\":1,\"d\":" + String(seq) + "}";
  ws.sendTXT(s);
  lastBeat = millis();
}

void identify() {
  JsonDocument d;
  d["op"] = 2;
  JsonObject x = d["d"].to<JsonObject>();
  x["token"] = cfg.token;
  x["intents"] = intents;
  x["properties"]["os"] = "freertos";
  x["properties"]["browser"] = "vortex-tickets";
  x["properties"]["device"] = "esp32";
  JsonObject p = x["presence"].to<JsonObject>();
  p["since"] = nullptr;
  p["status"] = "online";
  p["afk"] = false;
  JsonObject act = p["activities"].add<JsonObject>();
  act["name"] = "support tickets";
  act["type"] = 3;
  String s;
  serializeJson(d, s);
  ws.sendTXT(s);
  identified = true;
}

bool isManager(JsonObject member) {
  if (num(member["permissions"] | "0") & P_ADMIN) return true;
  for (JsonVariant r : member["roles"].as<JsonArray>()) if (r == cfg.manager) return true;
  return false;
}
bool hasRole(JsonObject member, const String &role) {
  if (!role.length()) return false;
  for (JsonVariant r : member["roles"].as<JsonArray>()) if (r == role) return true;
  return false;
}
bool isCoFounder(JsonObject member) {
  for (const String &r : CO_FOUNDER_ROLES) if (hasRole(member, r)) return true;
  return false;
}

bool isStaff(JsonObject member) {
  if (num(member["permissions"] | "0") & P_ADMIN) return true;
  for (JsonVariant r : member["roles"].as<JsonArray>()) if (r == cfg.mod || r == cfg.manager || (leadModRole.length() && r == leadModRole)) return true;
  return false;
}

void onInteraction(JsonObject d) {
  int type = d["type"] | 0;
  if ((type != 2 && type != 3 && type != 5) || d["guild_id"] != cfg.guild || actions.size() >= 8) return;
  if (type == 2) cmdsSince++;
  JsonObject member = d["member"], data = d["data"];
  Action a;
  a.id = d["id"].as<String>();
  a.token = d["token"].as<String>();
  a.user = member["user"]["id"].as<String>();
  a.name = member["user"]["username"].as<String>();
  a.channel = d["channel_id"].as<String>();
  a.channelName = d["channel"]["name"] | "";
  a.perms = num(member["permissions"] | "0");
  a.staff = isStaff(member);
  a.manager = isManager(member);
  a.team = hasRole(member, teamRole);
  a.testPings = hasRole(member, testPingRole);
  a.boss = (ownerId.length() && a.user == ownerId) || isCoFounder(member);
  a.devDecider = a.boss || hasRole(member, leadDevRole);
  a.modDecider = a.boss || hasRole(member, leadModRole);
  for (JsonVariant v : data["values"].as<JsonArray>())  // menu choices; bots can't be given tasks
    if (a.picks.size() < 5 && !(data["resolved"]["users"][v.as<String>()]["bot"] | false)) a.picks.push_back(v.as<String>());
  for (JsonVariant r : member["roles"].as<JsonArray>()) a.topPos = max(a.topPos, posOf(r.as<String>()));
  a.joined = member["joined_at"] | "";
  a.message = d["message"]["id"] | "";
  if (type != 2) a.custom = data["custom_id"].as<String>();
  if (a.custom.startsWith("passto:") && a.picks.size()) {  // who a ticket is passed to
    a.target = a.picks[0];
    a.targetName = data["resolved"]["users"][a.target]["username"] | "unknown";
    JsonObject who = data["resolved"]["members"][a.target];
    a.targetStaff = !who.isNull() && (isStaff(who) || (a.channelName.startsWith("apply-") && hasRole(who, leadDevRole)));
  }
  if (type == 5) {  // a pop-up form: the passcode, a deny reason, or an application
    a.text = data["components"][0]["component"]["value"] | "";
    if (a.custom.startsWith("applyform") || a.custom.startsWith("modform") || a.custom.startsWith("rulessave") || a.custom.startsWith("workform")) serializeJson(data["components"], a.form);
  }
  if (type == 2) {
    a.command = data["name"].as<String>();
    if (data["type"] == 3) {  // right-click on a message, Apps, Report Message: Discord sends the message along
      a.quoteId = data["target_id"] | "";
      JsonObject q = data["resolved"]["messages"][a.quoteId];
      a.quote = q["content"] | "";
      a.quoteChannel = q["channel_id"] | a.channel.c_str();
      a.quoteFiles = q["attachments"].size();
      a.target = q["author"]["id"] | "";
      a.targetName = q["author"]["username"] | "unknown";
      a.targetBot = (q["author"]["bot"] | false) || !q["webhook_id"].isNull();
    }
    for (JsonObject o : data["options"].as<JsonArray>()) {
      int kind = o["type"] | 0;
      if (kind == 6) {
        a.target = o["value"].as<String>();
        a.targetName = data["resolved"]["users"][a.target]["username"] | "unknown";
        JsonObject who = data["resolved"]["members"][a.target];
        a.targetHere = !who.isNull();
        a.targetBot = data["resolved"]["users"][a.target]["bot"] | false;
        a.targetStaff = a.targetHere && isStaff(who);
      } else if (kind == 4) a.number = o["value"] | -1L;
      else if (o["name"] == "user_id") a.custom = o["value"].as<String>();
      else if (o["name"] == "message") a.link = o["value"].as<String>();
      else a.text = o["value"].as<String>();
    }
  }
  actions.push_back(a);
}

void onGateway(WStype_t type, uint8_t *data, size_t len) {
  if (type == WStype_CONNECTED) {
    seq = -1;
    acked = true;
    identified = false;
  } else if (type == WStype_DISCONNECTED) {
    if (ready) gwDrops++;
    if (ready || beatEvery) {
      Serial.println("gateway disconnected");
      if (identified && !ready) refused++;
      backoff = ready ? 5000 : min<uint32_t>(backoff * 2, 600000);  // slow down if Discord keeps refusing us
      ws.setReconnectInterval(backoff);
    }
    ready = identified = false;
    beatEvery = 0;
  } else if (type == WStype_TEXT) {
    JsonDocument filter;
    filter["op"] = filter["s"] = filter["t"] = true;
    JsonObject f = filter["d"].to<JsonObject>();
    for (const char *k : {"heartbeat_interval", "id", "type", "token", "guild_id", "channel_id"}) f[k] = true;
    f["application"]["id"] = true;
    f["data"]["custom_id"] = f["data"]["name"] = f["data"]["options"] = f["data"]["components"] = true;
    f["data"]["values"] = f["data"]["type"] = f["data"]["target_id"] = true;
    JsonObject q = f["data"]["resolved"]["messages"]["*"].to<JsonObject>();  // a reported message
    q["content"] = q["channel_id"] = q["webhook_id"] = q["attachments"][0]["id"] = true;
    q["author"]["id"] = q["author"]["username"] = q["author"]["bot"] = true;
    f["content"] = true;  // only used when the bot is mentioned
    f["data"]["resolved"]["users"]["*"]["username"] = f["data"]["resolved"]["users"]["*"]["bot"] = true;
    f["data"]["resolved"]["members"]["*"]["roles"] = f["data"]["resolved"]["members"]["*"]["permissions"] = true;
    f["channel"]["name"] = true;
    f["member"]["roles"] = true;
    f["member"]["permissions"] = true;
    f["member"]["user"]["id"] = true;
    f["member"]["user"]["username"] = true;
    f["member"]["joined_at"] = true;
    f["message"]["id"] = true;
    f["joined_at"] = true;  // when a new member joined
    f["user"]["id"] = f["user"]["bot"] = f["user"]["username"] = true;      // new members
    f["code"] = f["uses"] = f["max_uses"] = f["max_age"] = true;  // new invites
    f["inviter"]["id"] = f["inviter"]["username"] = f["inviter"]["bot"] = true;
    f["author"]["id"] = f["author"]["bot"] = f["webhook_id"] = true;  // messages, for XP
    JsonDocument m;
    // A reported message with buttons, or a forwarded one, is nested deeper than the usual limit of 10, even in parts we skip.
    DeserializationError bad = deserializeJson(m, data, len, DeserializationOption::Filter(filter), DeserializationOption::NestingLimit(30));
    if (bad) { Serial.printf("gateway JSON %s, %u bytes\n", bad.c_str(), (unsigned)len); return; }
    if (!m["s"].isNull()) seq = m["s"];
    int op = m["op"] | -1;
    if (op == 10) {
      beatEvery = m["d"]["heartbeat_interval"];
      lastBeat = millis() - beatEvery / 2;
      identify();
    } else if (op == 11) {
      acked = true;
      if (beatSent) pingMs = millis() - beatSent;  // Discord's reply time, shown on the dashboard
    }
    else if (op == 1) beat();
    else if (op == 7 || op == 9) ws.disconnect();
    else if (op == 0 && m["t"] == "READY") {
      appId = m["d"]["application"]["id"].as<String>();
      ready = true;
      invSync = true;
      refused = 0;
      lastReady = millis();
      backoff = 5000;
      ws.setReconnectInterval(backoff);
      Serial.println("ONLINE");
    } else if (op == 0 && m["t"] == "INTERACTION_CREATE") onInteraction(m["d"]);
    else if (op == 0 && m["t"] == "MESSAGE_CREATE") { raidMessage(m["d"]); onMessage(m["d"]); onMention(m["d"]); }
    else if (op == 0 && m["t"] == "GUILD_MEMBER_ADD" && m["d"]["guild_id"] == cfg.guild && !(m["d"]["user"]["bot"] | false)) {
      joinsSince++;
      raidJoin(m["d"]);
      onComing(m["d"], false);
      if (joins.size() < 5) joins.push_back(m["d"]["user"]["id"].as<String>());  // extra joins are skipped, so a raid cannot flood the chat
    } else if (op == 0 && m["t"] == "GUILD_MEMBER_REMOVE" && m["d"]["guild_id"] == cfg.guild && !(m["d"]["user"]["bot"] | false)) {
      leavesSince++;
      logLeave(m["d"]["user"]["id"].as<String>(), m["d"]["user"]["username"] | "");
      onComing(m["d"], true);
    } else if (op == 0 && (m["t"] == "INVITE_CREATE" || m["t"] == "INVITE_DELETE")) onInviteEvent(m["d"], m["t"] == "INVITE_CREATE");
  }
}

// ---------- Start-up ----------
// Asking for a privileged intent that is switched off gets the bot refused, so only ask for the ones that are on.
bool readIntents() {
  JsonDocument d, filter;
  filter["id"] = filter["flags"] = true;
  if (call("GET", "/applications/@me", nullptr, &d, &filter) != 200) return false;
  appId = d["id"].as<String>();
  uint32_t flags = d["flags"] | 0UL;
  intents = (flags & (1UL << 14 | 1UL << 15) ? INTENT_MEMBERS : 0) | INTENT_MESSAGES | INTENT_INVITES;
  return true;
}

// Where each role sits in the server's role list (higher = more senior). Used to stop people applying for a role they
// already have or are above. Read at start and every 10 minutes, so dragging roles is picked up.
struct RolePos { uint64_t id; int pos; bool admin; };
std::vector<RolePos> rolePos;
uint32_t lastRoles = 0;
bool adminRole(const String &id) {
  uint64_t n = num(id);
  for (auto &r : rolePos) if (r.id == n) return r.admin;
  return false;
}
int posOf(const String &id) {
  uint64_t n = num(id);
  for (auto &r : rolePos) if (r.id == n) return r.pos;
  return -1;
}
void readRolePositions() {
  JsonDocument filter, roles;
  filter[0]["id"] = filter[0]["position"] = filter[0]["permissions"] = true;
  if (call("GET", "/guilds/" + cfg.guild + "/roles", nullptr, &roles, &filter) != 200) return;
  rolePos.clear();
  for (JsonObject r : roles.as<JsonArray>()) rolePos.push_back({num(r["id"] | "0"), r["position"] | 0, (num(r["permissions"] | "0") & P_ADMIN) != 0});
}
// True if they have this role or any role above it. Unknown role: false, so nobody is wrongly turned away.
bool atOrAbove(const Action &a, const String &role) {
  int p = posOf(role);
  return p > 0 && a.topPos >= p;
}

// Finds our channels. The last good IDs are kept in flash, so a failed lookup does not switch features off.
void discover() {
  String staffGroup;
  bool channelsRead = false;
  generalId = prefs.getString("general", "");
  welcomeId = prefs.getString("welcome", "");
  rulesId = prefs.getString("rules", "");
  modlogId = prefs.getString("modlog", "");
  ownerId = prefs.getString("owner", "");
  {
    JsonDocument filter, channels;
    filter[0]["id"] = filter[0]["name"] = filter[0]["type"] = true;
    int code = call("GET", "/guilds/" + cfg.guild + "/channels", nullptr, &channels, &filter);
    Serial.printf("channel list: HTTP %d, %u channels\n", code, (unsigned)channels.size());
    if (code == 200)
      for (JsonObject c : channels.as<JsonArray>()) {
        String name = c["name"] | "";
        for (auto &p : places) if (c["type"] != 4 && name.endsWith("・" + String(p.name))) p.id = c["id"].as<String>();
        if (c["type"] == 0 && name.endsWith("・reports")) reportsId = c["id"].as<String>();
        if (c["type"] == 4 && name.indexOf("STAFF") >= 0) staffGroup = c["id"].as<String>();
        if (c["type"] == 0 && name.endsWith("mod-log")) modlogId = c["id"].as<String>();
        if (c["type"] == 0 && name.endsWith("general")) generalId = c["id"].as<String>();
        if (c["type"] == 0 && name.endsWith("welcome")) welcomeId = c["id"].as<String>();
        if (c["type"] == 0 && name.endsWith("apply-to-join")) applyId = c["id"].as<String>();
        if (c["type"] == 0 && name.endsWith("applications")) (name.endsWith("mod-applications") ? modAppsId : appsId) = c["id"].as<String>();
        if (c["type"] == 0 && name.endsWith("team-chat")) teamChatId = c["id"].as<String>();
        if (c["type"] == 0 && name.endsWith("level-ups")) levelsId = c["id"].as<String>();
        if (c["type"] == 0 && name.endsWith("invite-log")) inviteLogId = c["id"].as<String>();
        if (c["type"] == 0 && name.endsWith("sneak-peeks")) peeksId = c["id"].as<String>();
        if (c["type"] == 0 && name.endsWith("work-log")) workLogId = c["id"].as<String>();
        if (c["type"] == 0 && name.endsWith("owners-chat")) ownersId = c["id"].as<String>();
        if (c["type"] == 0 && name.endsWith("roadmap")) roadmapId = c["id"].as<String>();
        if (c["type"] == 15 && name.endsWith("suggestions")) ideasId = c["id"].as<String>();
      }
    channelsRead = code == 200;
    if (code == 200) {  // dev applications: make the two channels if they are missing
      String devHub, community;
      for (JsonObject c : channels.as<JsonArray>()) {
        String name = c["name"] | "";
        if (c["type"] == 4 && name.indexOf("DEV HUB") >= 0) devHub = c["id"].as<String>();
        if (c["type"] == 4 && name.indexOf("COMMUNITY") >= 0) community = c["id"].as<String>();
      }
      addDividers(channels);
      if (!applyId.length()) applyId = makeChannel("📝・apply-to-join", devHub, "Want to make Roblox games with us? Press Apply.", false);
      if (!levelsId.length()) levelsId = makeChannel("🏆・level-ups", community, "Level-ups and new level roles. Use /rank and /leaderboard anywhere.", false);
      if (!inviteLogId.length()) inviteLogId = makeChannel("📨・invite-log", community, "Who invited who, and the rewards for inviting people. Type /invites to see yours.", false, 99);
    }
  }
  {
    JsonDocument filter, roles;
    filter[0]["id"] = filter[0]["name"] = true;
    if (call("GET", "/guilds/" + cfg.guild + "/roles", nullptr, &roles, &filter) == 200) {
      for (JsonObject r : roles.as<JsonArray>()) {
        String name = r["name"] | "", id = r["id"] | "";
        for (int i = 0; i < NINV; i++) if (name.endsWith(" " + String(INV_NEED[i]) + " Invites")) invRole[i] = id;
        if (name.endsWith(" Vortex Team")) teamRole = id;
        if (name.endsWith(" Lead Moderator")) leadModRole = id;
        if (name.endsWith(" Lead Developer")) leadDevRole = id;
        if (name.endsWith(" Playtest Pings")) testPingRole = id;
        if (name.endsWith(" Developer") && !name.endsWith("Lead Developer")) devRole = id;
        for (int i = 0; i < NSKILLS; i++) if (SKILLS[i].roleEnd && name.endsWith(SKILLS[i].roleEnd)) skillRole[i] = id;
        for (int i = 0; i < NTIERS; i++) if (name.endsWith(String(TIER_NAME[i]).substring(String(TIER_NAME[i]).indexOf(" ")))) tierRole[i] = id;
      }
    for (int i = 0; i < NTIERS; i++) if (!tierRole[i].length()) {  // make the level roles once
      JsonDocument d, made, f2;
      d["name"] = TIER_NAME[i];
      d["color"] = TIER_COLOR[i];
      d["permissions"] = "0";
      f2["id"] = true;
      if (call("POST", "/guilds/" + cfg.guild + "/roles", &d, &made, &f2, "Level roles") == 200) tierRole[i] = made["id"].as<String>();
    }
    for (int i = 0; i < NINV; i++) if (!invRole[i].length()) {
      JsonDocument d, made, f2;
      d["name"] = INV_NAME[i];
      d["color"] = INV_COLOR[i];
      d["permissions"] = "0";
      f2["id"] = true;
      if (call("POST", "/guilds/" + cfg.guild + "/roles", &d, &made, &f2, "Invite roles") == 200) invRole[i] = made["id"].as<String>();
    }
    }  // only when the role list could be read, so a failed read never makes doubles
  }
  readRolePositions();
  // After the roles, so Lead Moderators get access too. Not while locked: a new channel would not be hidden.
  if (channelsRead && !reportsId.length() && leadModRole.length() && lockState == OPEN)
    reportsId = makeChannel("🚨・reports", staffGroup, "Messages that members reported, and what the bot did about them. Staff only.", true, 99);
  applyPanel();
  pingPanel();
  invitePanel();
  startRoadmap();
  JsonDocument g, guildFilter;
  guildFilter["rules_channel_id"] = guildFilter["system_channel_flags"] = guildFilter["owner_id"] = true;
  if (call("GET", "/guilds/" + cfg.guild, nullptr, &g, &guildFilter) == 200) {
    rulesId = g["rules_channel_id"] | "";
    ownerId = g["owner_id"] | "";
    // Our welcome replaces Discord's own join message. Done once, so it can be switched back by hand.
    if ((intents & INTENT_MEMBERS) && welcomeTo().length() && !prefs.getBool("nojoin")) {
      JsonDocument d;
      d["system_channel_flags"] = (g["system_channel_flags"] | 0) | 1;
      if (call("PATCH", "/guilds/" + cfg.guild, &d, nullptr, nullptr, "Vortex Bot now posts the welcome messages") == 200) prefs.putBool("nojoin", true);
    }
  }
  if (prefs.getString("general", "") != generalId) prefs.putString("general", generalId);
  if (prefs.getString("welcome", "") != welcomeId) prefs.putString("welcome", welcomeId);
  if (prefs.getString("rules", "") != rulesId) prefs.putString("rules", rulesId);
  if (prefs.getString("modlog", "") != modlogId) prefs.putString("modlog", modlogId);
  if (prefs.getString("owner", "") != ownerId) prefs.putString("owner", ownerId);
  if (prefs.getUInt("cmdver") != COMMANDS_VERSION) {
    JsonDocument cmds;
    DeserializationError bad = deserializeJson(cmds, COMMANDS);
    int code = bad ? -1 : call("PUT", "/applications/" + appId + "/guilds/" + cfg.guild + "/commands", &cmds);
    if (code == 200) prefs.putUInt("cmdver", COMMANDS_VERSION);
    Serial.printf("slash commands: %s\n", code == 200 ? "registered" : "FAILED");
  }
}

void printFeatures() {
  Serial.printf("INVITES log=%d roles=%d known=%d watching=%u records=%u rewarded=%u waiting=%u\n", inviteLogId.length() > 0, (int)std::count_if(invRole, invRole + NINV, [](const String &s) { return s.length() > 0; }), invKnown, (unsigned)invites.size(), (unsigned)invRecs.size(), (unsigned)invPaid.size(), (unsigned)comings.size());
  Serial.printf("FEATURES members_intent=%d general=%d welcome=%d modlog=%d apply=%d dev_applications=%d mod_applications=%d lead_mod=%d lead_dev=%d team_role=%d dev_role=%d levels=%d level_roles=%d storage=%d xp_members=%u commands=%d owner=%d passcode=%d lock=%d suggestions=%d peeks=%d ping_role=%d ping_panel=%d dividers=%d question=%u roadmap=%d roadmap_left=%lu tasks_changed=%u sd_size=%luMB sd_free=%luMB\n", (intents & INTENT_MEMBERS) != 0, generalId.length() > 0, welcomeId.length() > 0, modlogId.length() > 0, applyId.length() > 0, appsId.length() > 0, modAppsId.length() > 0, leadModRole.length() > 0, leadDevRole.length() > 0, teamRole.length() > 0, devRole.length() > 0, levelsId.length() > 0, (int)std::count_if(tierRole, tierRole + NTIERS, [](const String &s) { return s.length() > 0; }), fsOk, (unsigned)xpList.size(), prefs.getUInt("cmdver") == COMMANDS_VERSION, ownerId.length() > 0, prefs.isKey("code"), lockState, ideasId.length() > 0, peeksId.length() > 0, testPingRole.length() > 0, prefs.isKey("pingmsg"), prefs.getBool("dividers"), (unsigned)prefs.getUInt("qnext"), roadmapId.length() > 0, (unsigned long)rmDirty, (unsigned)tasks.size(), (unsigned long)sdSizeMB, (unsigned long)sdFreeMB);
}

void start() {
  lastStart = millis();
  if (time(nullptr) < 1700000000) {  // certificates need the date
    configTime(0, 0, "pool.ntp.org", "time.cloudflare.com");
    for (int i = 0; time(nullptr) < 1700000000 && i < 100; i++) delay(100);
  }
  setenv("TZ", "UTC0", 1);  // the server's time zone, for the question of the day
  tzset();
  if (readIntents()) discover();
  else if (++startTries < 3) return;  // try again shortly; after that, run tickets without the extras
  printFeatures();
  ws.beginSslWithBundle("gateway.discord.gg", 443, "/?v=10&encoding=json", crtStart, crtEnd - crtStart, "");
  ws.onEvent(onGateway);
  ws.setReconnectInterval(backoff);
  started = true;
}

// ---------- Dashboard ----------
const char *resetName() {
  switch (esp_reset_reason()) {
    case ESP_RST_POWERON: return "power on (plugged in or power cut)";
    case ESP_RST_SW: return "software restart";
    case ESP_RST_PANIC: return "crash";
    case ESP_RST_INT_WDT: case ESP_RST_TASK_WDT: case ESP_RST_WDT: return "froze (watchdog)";
    case ESP_RST_BROWNOUT: return "power dip (brownout)";
    case ESP_RST_EXT: return "reset button";
    default: return "unknown";
  }
}

void fetchCounts() {  // member and online counts for the dashboard, every 5 minutes
  JsonDocument filter, g;
  filter["approximate_member_count"] = filter["approximate_presence_count"] = true;
  if (call("GET", "/guilds/" + cfg.guild + "?with_counts=true", nullptr, &g, &filter) == 200) {
    members = g["approximate_member_count"] | -1L;
    presence = g["approximate_presence_count"] | -1L;
  }
}

// Memory that can really be used. ESP.getFreeHeap() also counts ~40 KB of instruction memory that normal data can't go in,
// so it said 92 KB free while secure connections were failing (certificate error 0x4290 = out of memory, 2026-12-31).
const uint32_t REAL_RAM = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
uint32_t realFree() { return heap_caps_get_free_size(REAL_RAM); }
uint32_t realBlock() { return heap_caps_get_largest_free_block(REAL_RAM); }
uint32_t realLowest() { return heap_caps_get_minimum_free_size(REAL_RAM); }
const uint32_t REPORT_EVERY = 90000;  // a report holds everything else up for ~3 s, so not every minute; the site's alarm goes off after 180 s
uint32_t reportMs = 0;  // how long the last report took

void sendReport(bool updating = false) {
  lastReport = millis();
  if (!dashUrl.length() || WiFi.status() != WL_CONNECTED || time(nullptr) < 1700000000) return;
  // Three secure connections at once (gateway, Discord calls, this one) don't fit in memory. Close the one for Discord
  // calls while the report goes out; the main loop opens it again right after. The gateway stays connected.
  if (tls.connected() && (reportFails || realFree() < 75000)) {
    tls.stop();
    lastWarm = millis() - 60000;
  }
  if (realBlock() < 17000 || realFree() < 45000) {
    reportSkips++;
    lastReport = millis() - (REPORT_EVERY - 15000);  // try again in 15 seconds
    Serial.printf("dashboard report skipped: low memory (largest block %lu, free %lu)\n", (unsigned long)realBlock(), (unsigned long)realFree());
    return;
  }
  uint32_t began = millis();
  JsonDocument d;
  d["up"] = millis() / 1000;
  d["online"] = ready;
  if (updating) d["updating"] = true;  // the dashboard holds back offline alerts while new firmware loads
  d["off"] = ready ? 0 : (millis() - lastReady) / 1000;
  d["heap"] = realFree();
  d["minHeap"] = realLowest();
  d["block"] = realBlock();
  d["sdSize"] = sdSizeMB;  // micro SD card in MB, 0 = no card or not readable
  d["sdFree"] = sdFreeMB;
  d["rssi"] = WiFi.RSSI();
  d["ping"] = pingMs;
  d["slot"] = esp_ota_get_running_partition()->label;
  d["fw"] = __DATE__ " " __TIME__;
  d["boot"] = bootWhy;
  d["gwDrops"] = gwDrops;
  d["wifiDrops"] = wifiDrops;
  if (members >= 0) { d["members"] = members; d["presence"] = presence; }
  int open = 0, waiting = 0, top = 0;
  for (auto &t : tickets) if (t.user) open++;
  for (auto &x : apps) if (x.user && x.state == 1) waiting++;
  for (auto &r : xpList) top = max(top, levelOf(r.xp));
  d["tickets"] = open;
  d["ticketTotal"] = counter;
  d["apps"] = waiting;
  d["xpMembers"] = xpList.size();
  d["topLevel"] = top;
  d["lock"] = lockState;
  d["modApps"] = modOpen;
  d["dm"] = msgsSince;
  d["dj"] = joinsSince;
  d["dl"] = leavesSince;
  d["dc"] = cmdsSince;
  d["fails"] = reportFails;
  d["skips"] = reportSkips;
  d["lastFail"] = lastFailCode;
  JsonObject f = d["features"].to<JsonObject>();
  f["Members intent"] = (intents & INTENT_MEMBERS) != 0;
  f["Welcome channel"] = welcomeId.length() > 0;
  f["General channel"] = generalId.length() > 0;
  f["Mod log"] = modlogId.length() > 0;
  f["Applications"] = applyId.length() > 0 && appsId.length() > 0 && modAppsId.length() > 0;
  f["Level-ups channel"] = levelsId.length() > 0;
  f["XP storage"] = fsOk;
  f["SD card"] = sdSizeMB > 0;
  f["Slash commands"] = prefs.getUInt("cmdver") == COMMANDS_VERSION;
  f["Lockdown passcode"] = prefs.isKey("code");
  String body;
  serializeJson(d, body);
  int code = -100;  // -100: could not start the request
  if (dashHttp.begin(dashTls, dashUrl)) {
    dashHttp.setUserAgent("VortexBot/1.0");
    dashHttp.addHeader("Authorization", "Bearer " + dashKey);
    dashHttp.addHeader("Content-Type", "application/json");
    code = dashHttp.POST(body);
    String reply;
    if (code > 0 && code != 204) reply = dashHttp.getString();
    dashHttp.end();
    // The site answers with the dashboard's settings, e.g. {"modApps":false}
    JsonDocument s;
    if (code == 200 && !deserializeJson(s, reply) && s["modApps"].is<bool>() && s["modApps"].as<bool>() != modOpen) {
      modOpen = s["modApps"];
      prefs.putBool("modapps", modOpen);
      panelDirty = true;
      Serial.printf("moderator applications %s (dashboard)\n", modOpen ? "opened" : "closed");
    }
  }
  dashTls.stop();  // frees the connection's memory until the next report
  reportMs = millis() - began;
  if (code >= 200 && code < 300) {
    msgsSince = joinsSince = leavesSince = cmdsSince = 0;
    reportFails = reportSkips = 0;
    lastFailCode = 0;
    lastGoodReport = millis();
    stuckRestartOk = true;
  } else {
    reportFails++;
    lastFailCode = code;
    lastReport = millis() - (REPORT_EVERY - 15000);  // try again in 15 seconds
    Serial.printf("dashboard report: HTTP %d\n", code);
  }
}

// Discord fine but no report has got through for 15 minutes: memory is probably too broken up for a
// secure connection, which only a restart fixes. Done once; again only after a report gets through.
void checkReportsStuck() {
  if (!dashUrl.length() || !ready || !stuckRestartOk || WiFi.status() != WL_CONNECTED) return;
  // lastGoodReport is 0 before the first report, so this counts from boot
  if (millis() - lastGoodReport < 900000 || (reportFails + reportSkips) < 5) return;
  restartFor("dashboard reports stuck, restarted itself");
}

// ---------- Firmware update over USB ----------
// The PC sends "UPDATE <size> <md5>", then the file in 1 KB pieces, waiting for "UPDATE ACK" after each.
// It goes into the other firmware slot and is checked before the board switches to it, so a bad transfer changes nothing.
void serialUpdate(String args) {
  args.trim();
  int sp = args.indexOf(' ');
  size_t size = args.substring(0, sp).toInt();
  String md5 = args.substring(sp + 1);
  sendReport(true);
  if (!size || md5.length() != 32 || !Update.begin(size)) { Serial.printf("UPDATE FAILED start: %s\n", Update.errorString()); return; }
  Update.setMD5(md5.c_str());
  saveXp();
  Serial.println("UPDATE READY");
  static uint8_t buf[1024];
  size_t got = 0;
  uint32_t last = millis();
  while (got < size) {
    size_t want = min((size_t)sizeof buf, size - got), n = 0;
    while (n < want && millis() - last < 10000) {
      int avail = Serial.available();
      if (avail <= 0) { delay(1); continue; }
      n += Serial.read(buf + n, min((size_t)avail, want - n));
      last = millis();
    }
    if (n < want) { Update.abort(); Serial.println("UPDATE FAILED: nothing arrived for 10 seconds"); return; }
    if (Update.write(buf, n) != n) { Serial.printf("UPDATE FAILED write: %s\n", Update.errorString()); Update.abort(); return; }
    got += n;
    Serial.printf("UPDATE ACK %u\n", (unsigned)got);
  }
  if (!Update.end(true)) { Serial.printf("UPDATE FAILED check: %s\n", Update.errorString()); return; }
  Serial.println("UPDATE OK, restarting");
  delay(100);
  restartFor("firmware update");
}

// ---------- Setup over USB ----------
void loadConfig(const String &json) {
  JsonDocument d;
  if (deserializeJson(d, json)) return;
  cfg = {d["ssid"] | "", d["pass"] | "", d["token"] | "", d["guild"] | "", d["open"] | "", d["archive"] | "", d["mod"] | "", d["manager"] | ""};
}
bool configured() { return cfg.ssid.length() && cfg.token.length() && cfg.guild.length() && cfg.open.length() && cfg.archive.length() && cfg.mod.length() && cfg.manager.length(); }

void readSerial() {
  while (Serial.available()) {
    char c = Serial.read();
    if (c != '\n') { if (line.length() < 9000) line += c; continue; }
    line.trim();
    if (line.startsWith("CFG ")) {
      loadConfig(line.substring(4));
      if (configured()) {
        prefs.putString("cfg", line.substring(4));
        Serial.println("CFG OK");
        restartFor("new Wi-Fi or token");
      }
      Serial.println("CFG BAD");
    } else if (line.startsWith("PASSCODE ")) {  // set or reset; only possible with the board in hand
      String code = line.substring(9);
      Serial.println(code.length() >= 6 && code.length() <= 64 && setCode(code) ? "PASSCODE OK" : "PASSCODE BAD");
    } else if (line.startsWith("API ")) {  // "API <METHOD> <path> [json]": a Discord call for admin jobs from the PC; {guild} = our server
      String rest = line.substring(4);
      rest.trim();
      int a = rest.indexOf(' ');
      String method = a > 0 ? rest.substring(0, a) : rest, tail = a > 0 ? rest.substring(a + 1) : "";
      int b = tail.indexOf(' ');
      String path = b > 0 ? tail.substring(0, b) : tail, body = b > 0 ? tail.substring(b + 1) : "";
      path.replace("{guild}", cfg.guild);
      JsonDocument in, out;
      bool hasBody = body.length() && !deserializeJson(in, body);
      bool wantsReply = method == "GET" || method == "POST" || method == "PATCH";  // PUT and DELETE answer 204 with no body
      int code = call(method.c_str(), path, hasBody ? &in : nullptr, wantsReply ? &out : nullptr, nullptr, "Requested by the owner over USB");
      String text;
      if (wantsReply) serializeJson(out, text);
      Serial.printf("API %d %s\n", code, text.substring(0, 12000).c_str());
    } else if (line.startsWith("DASH ")) {  // "DASH <report url> <key>" or "DASH OFF"
      String args = line.substring(5);
      args.trim();
      int sp = args.indexOf(' ');
      if (args == "OFF") {
        prefs.remove("durl");
        prefs.remove("dkey");
        dashUrl = dashKey = "";
        Serial.println("DASH OK off");
      } else if (sp > 0 && args.startsWith("https://") && args.length() - sp > 16) {
        dashUrl = args.substring(0, sp);
        dashKey = args.substring(sp + 1);
        prefs.putString("durl", dashUrl);
        prefs.putString("dkey", dashKey);
        Serial.println("DASH OK");
        lastReport = millis() - (REPORT_EVERY - 5000);  // first report in about 5 seconds
      } else Serial.println("DASH BAD");
    } else if (line.startsWith("UPDATE ")) {
      String args = line.substring(7);
      line = "";
      screenUpdating = true;
      serialUpdate(args);  // only comes back if it failed
      screenUpdating = false;
    } else if (line.startsWith("INVTEST ")) {
      inviteTest(line.substring(8));
    } else if (line == "WORKTEST" || line == "WORKTEST POST") {  // the last 7 days up to now: printed here, or really posted in owners-chat
      bool ok = workLogId.length() && ownersId.length() && workSummary(now() - 7 * 86400, now() + 60, line.endsWith("POST"));
      Serial.printf("WORKTEST DONE ok=%d last=%lu next=%lu minutes=%d/%d/%d\n", ok, (unsigned long)prefs.getUInt("worksum", 0), (unsigned long)(lastSunday(0) + 7 * 86400), minutesOf("2 h 30 min"), minutesOf("1.5 hours"), minutesOf("a while"));
    } else if (line.startsWith("ASK ")) {
      int t = topicFor(line.substring(4));
      Serial.printf("ASK %s: %s\n", t < 0 ? "none" : TOPICS[t].key, answerFor(t).c_str());
    } else if (line.startsWith("JUDGE ")) {
      Verdict v = judge(line.substring(6));
      Serial.printf("JUDGE level=%d (%s) %s\n", v.level, LEVEL_TEXT[v.level], v.why.c_str());
    } else if (line == "BRAINTEST") {
      brainTest();
    } else if (line == "REMINDTEST") {
      remindTest();
    } else if (line == "LEAVETEST") {
      leaveTest();
    } else if (line == "RAIDREAL LOCK") {  // a real drill: 10 pretend joins through the live detector, so it REALLY locks the server
      if (!ready || lockState != OPEN) Serial.println("RAIDREAL BAD");
      else {
        for (int i = 0; i < RAID_JOINS; i++) raidSeen(raid.joined((int64_t)time(nullptr) * 1000));
        if (raidWhy.length()) raidWhy += " (this is a planned test, not a real raid)";
        Serial.println("RAIDREAL STARTED");
      }
    } else if (line == "RAIDTEST") {
      raidTest();
    } else if (line == "SDTEST") {
      bool ok = sdWriteTest();
      sdCheck();
      Serial.printf("SDTEST DONE ok=%d size=%luMB free=%luMB\n", ok, (unsigned long)sdSizeMB, (unsigned long)sdFreeMB);
    } else if (line == "SDFORMAT ERASE") {
      sdFormat();
    } else if (line == "STATUS") {
      Serial.printf("STATUS configured=%d wifi=%d online=%d heap=%lu block=%lu uptime=%lus slot=%s dashboard=%d reportFails=%lu reportSkips=%lu lastFail=%d boot=%s\n", configured(), WiFi.status() == WL_CONNECTED, ready, (unsigned long)ESP.getFreeHeap(), (unsigned long)ESP.getMaxAllocHeap(), millis() / 1000, esp_ota_get_running_partition()->label, dashUrl.length() > 0, (unsigned long)reportFails, (unsigned long)reportSkips, lastFailCode, bootWhy.c_str());
      printFeatures();
      Serial.printf("MEMORY real_free=%lu real_block=%lu real_lowest=%lu report_ms=%lu last_good_report=%lus ago gateway_drops=%lu\n", (unsigned long)realFree(), (unsigned long)realBlock(), (unsigned long)realLowest(), (unsigned long)reportMs, (unsigned long)((millis() - lastGoodReport) / 1000), (unsigned long)gwDrops);
      Serial.printf("REMINDERS waiting=%u lowest_heap=%lu storage_used=%u of %u\n", (unsigned)waits.size(), (unsigned long)ESP.getMinFreeHeap(), (unsigned)LittleFS.usedBytes(), (unsigned)LittleFS.totalBytes());
      Serial.printf("SCREEN addr=0x%02X swapped=%d text=%s\n", screenAddr, screenSwapped, screenState());
    }
    line = "";
  }
}

void setup() {
  Serial.setRxBufferSize(2048);
  Serial.begin(115200);
  pinMode(LED, OUTPUT);
  digitalWrite(LED, LOW);  // the light stays off; the dashboard and ntfy alerts show the state now
  startScreen();
  prefs.begin("vortex");
  modOpen = prefs.getBool("modapps", true);
  bootWhy = esp_reset_reason() == ESP_RST_SW && whyMagic == 0x57485921 ? String(whyText) : String(resetName());
  whyMagic = 0;
  stuckRestartOk = !bootWhy.startsWith("dashboard reports stuck");  // never restart for this twice in a row
  dashUrl = prefs.getString("durl", "");
  dashKey = prefs.getString("dkey", "");
  if (prefs.isKey("cfg")) loadConfig(prefs.getString("cfg"));
  if (prefs.isKey("tickets")) prefs.getBytes("tickets", tickets, sizeof tickets);
  counter = prefs.getUInt("counter", 0);
  if (prefs.getBytesLength("apps") == sizeof apps) prefs.getBytes("apps", apps, sizeof apps);
  if (!prefs.getBool("appsv2")) {  // once: older records are all dev ones, and their 7-day wait after a deny is now 3 days
    for (auto &x : apps) {
      x.kind = DEV_APP;
      if (x.state == 2 && x.until > 4 * 86400) x.until -= 4 * 86400;
    }
    saveApps();
    prefs.putBool("appsv2", true);
  }
  fsOk = LittleFS.begin(true);  // formats the storage the first time
  if (fsOk) { loadXp(); loadTasks(); loadInvites(); loadWaits(); }
  sdCheck();
  Serial.printf("storage %s, %u members with XP\n", fsOk ? "ok" : "FAILED", (unsigned)xpList.size());
  lockState = prefs.getUChar("lock", OPEN);
  if (prefs.isKey("hidden")) {
    hidden.resize(prefs.getBytesLength("hidden") / sizeof(Hidden));
    prefs.getBytes("hidden", hidden.data(), hidden.size() * sizeof(Hidden));
  }
  if (lockState == LOCKING || lockState == UNLOCKING) {  // power was lost halfway: finish the job
    queueChannels();
    lockResume = true;
  }
  if (!configured()) { Serial.println("NEEDS CONFIG"); return; }

  WiFi.mode(WIFI_STA);
  WiFi.setSleep(false);
  WiFi.setAutoReconnect(true);
  WiFi.begin(cfg.ssid.c_str(), cfg.pass.c_str());
  for (int i = 0; WiFi.status() != WL_CONNECTED && i < 300; i++) { delay(100); readSerial(); }
  if (WiFi.status() != WL_CONNECTED) Serial.println("WIFI FAILED (wrong name/password, or a 5 GHz network)");
  else Serial.println("WIFI OK");

  tls.setCACertBundle(crtStart, crtEnd - crtStart);
  tls.setTimeout(8000);
  http.setReuse(true);
  http.setTimeout(8000);
  dashTls.setCACertBundle(crtStart, crtEnd - crtStart);
  dashTls.setTimeout(5000);
  dashHttp.setReuse(false);  // closed after each report: holding it open cost ~40 KB, leaving too little for Discord reconnects
  dashHttp.setTimeout(5000);
}

void loop() {
  loopSeen = millis();
  readSerial();
  if (!configured()) { delay(5); return; }
  if (ready) lastReady = millis();
  else if (millis() - lastReady > 1800000) restartFor("off Discord for 30 min, restarted itself");  // start fresh
  static bool wifiWasUp = false;
  bool wifiUp = WiFi.status() == WL_CONNECTED;
  if (wifiWasUp && !wifiUp) wifiDrops++;
  wifiWasUp = wifiUp;
  if (millis() - lastReport >= REPORT_EVERY && actions.empty()) sendReport();  // also while off Discord, so the dashboard can tell why
  checkReportsStuck();
  if (!started) {
    if (WiFi.status() == WL_CONNECTED && (!lastStart || millis() - lastStart > 10000)) start();
    return;
  }
  if (WiFi.status() == WL_CONNECTED) ws.loop();
  if (beatEvery && millis() - lastBeat >= beatEvery) {
    if (!acked) { Serial.println("no heartbeat reply"); acked = true; ws.disconnect(); }
    else { acked = false; beatSent = millis(); beat(); }
  }
  static int checked = 0;
  if (!refused) checked = 0;
  else if (refused >= 2 && refused != checked) {  // an intent was probably switched off: keep tickets alive
    checked = refused;
    readIntents();
    if (refused >= 5) intents = INTENT_MESSAGES | INTENT_INVITES;
    Serial.println("refused by Discord, intents re-checked");
    printFeatures();
  }
  if (raidWhy.length() && lockState != OPEN) raidWhy = "";
  if (ready && raidWhy.length() && (!raidWait || (int32_t)(millis() - raidWait) >= 0)) {  // before anything else
    raidLock();
    lastWarm = millis();
    return;
  }
  if (!actions.empty()) {
    Action a = actions.front();
    actions.pop_front();
    handle(a);
    lastWarm = millis();
    return;
  }
  if (!ready) return;
  if (!asks.empty()) {
    Ask q = asks.front();
    asks.pop_front();
    answer(q);
    lastWarm = millis();
    return;
  }
  if (lockState == LOCKING || lockState == UNLOCKING) {
    lockStep();
    lastWarm = millis();
    return;
  }
  if (panelDirty) {  // moderator applications were opened or closed from the dashboard
    panelDirty = false;
    applyPanel();
    lastWarm = millis();
    return;
  }
  if (rmDirty && (!rmWait || (int32_t)(millis() - rmWait) >= 0)) {  // the roadmap changed
    roadmapStep();
    lastWarm = millis();
    return;
  }
  if (!levelUps.empty()) {
    LevelUp u = levelUps.front();
    levelUps.pop_front();
    announceLevel(u);
    lastWarm = millis();
    return;
  }
  if (xpDirty && millis() - lastSave > 120000) saveXp();  // at most every 2 minutes, to spare the flash
  if ((invSync || !comings.empty()) && (!invWait || (int32_t)(millis() - invWait) >= 0)) {
    inviteStep();
    lastWarm = millis();
    return;
  }
  if (!joins.empty() && millis() - lastWelcome > 3000) {
    String user = joins.front();
    joins.pop_front();
    if (welcomeTo().length() && lockState == OPEN) welcome(user);
    lastWelcome = lastWarm = millis();
    return;
  }
  if (remindStep()) {
    lastWarm = millis();
    return;
  }
  if (summaryStep()) {
    lastWarm = millis();
    return;
  }
  if (questionDue()) {
    askQuestion();
    lastWarm = millis();
    return;
  }
  if (millis() - lastRoles > 600000) {
    uint32_t low0 = realLowest();
    readRolePositions();
    uint32_t low1 = realLowest();
    tls.stop();  // mounting the card needs memory too: with the connection open it nearly ran out (2.8 KB left, 2026-12-31)
    sdCheck();  // notices a card that was taken out or put in
    Serial.printf("ten-minute check: lowest memory %lu, after roles %lu, after card %lu\n", (unsigned long)low0, (unsigned long)low1, (unsigned long)realLowest());
    lastRoles = millis();
    lastWarm = millis() - 60000;  // open the connection again right away
    return;
  }
  if (!lastCounts || millis() - lastCounts > 300000) {
    fetchCounts();
    lastCounts = lastWarm = millis();
    return;
  }
  if (millis() - lastWarm > 45000) {  // keep the HTTPS connection open so replies beat Discord's 3 s limit
    call("GET", "/gateway");
    lastWarm = millis();
  }
}
