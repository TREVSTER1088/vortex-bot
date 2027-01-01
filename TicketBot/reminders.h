// Ticket reminders: nobody claimed a ticket for 30 minutes = one ping to the moderators in that ticket.
// Unclaiming starts the 30 minutes again. Application chats are left out: a staff member opened those.
// Only tickets still waiting are in the list. It is saved in LittleFS, so a restart doesn't forget them.
#pragma once
const uint32_t REMIND_SECONDS = 30 * 60;
struct TicketWait { uint64_t channel; uint32_t due, spare; };
std::vector<TicketWait> waits;

void saveWaits() {
  if (!fsOk) return;
  File f = LittleFS.open("/waits.bin", "w");
  if (f && waits.size()) f.write((const uint8_t *)waits.data(), waits.size() * sizeof(TicketWait));
  if (f) f.close();
}
void loadWaits() {
  waits.clear();
  if (!LittleFS.exists("/waits.bin")) return;
  File f = LittleFS.open("/waits.bin", "r");
  TicketWait w;
  while (f && waits.size() < MAX_TICKETS && f.read((uint8_t *)&w, sizeof w) == sizeof w) waits.push_back(w);
  if (f) f.close();
}
void stopWaiting(uint64_t channel) {  // claimed, closed or reminded
  size_t before = waits.size();
  waits.erase(std::remove_if(waits.begin(), waits.end(), [&](const TicketWait &w) { return w.channel == channel; }), waits.end());
  if (waits.size() != before) saveWaits();
}
void startWaiting(uint64_t channel, uint32_t due) {
  waits.erase(std::remove_if(waits.begin(), waits.end(), [&](const TicketWait &w) { return w.channel == channel; }), waits.end());
  if (waits.size() >= MAX_TICKETS) waits.erase(waits.begin());
  waits.push_back({channel, due, 0});
  saveWaits();
}
uint64_t overdue(uint32_t at) {  // a ticket that has waited long enough, or 0
  for (auto &w : waits) if (at >= w.due) return w.channel;
  return 0;
}

int sendReminder(const String &channel, bool ping, JsonDocument *made = nullptr) {
  JsonDocument m;
  m["content"] = "<@&" + cfg.mod + ">" + (leadModRole.length() ? " <@&" + leadModRole + ">" : String("")) + " Nobody has claimed this ticket for " + String(REMIND_SECONDS / 60) + " minutes. Can someone take it?";
  m["allowed_mentions"]["parse"].to<JsonArray>();
  if (ping) {
    m["allowed_mentions"]["roles"].add(cfg.mod);
    if (leadModRole.length()) m["allowed_mentions"]["roles"].add(leadModRole);
  }
  return call("POST", "/channels/" + channel + "/messages", &m, made);
}

bool remindStep() {  // true if it did something
  if (waits.empty() || lockState != OPEN) return false;
  uint32_t t = (uint32_t)time(nullptr);
  if (t < 1700000000) return false;
  uint64_t id = overdue(t);
  if (!id) return false;
  JsonDocument ch, filter;
  filter["parent_id"] = true;
  int code = call("GET", "/channels/" + str(id), nullptr, &ch, &filter);
  bool open = code == 200 && ch["parent_id"] == cfg.open;
  if (open) code = sendReminder(str(id), true);
  if ((code >= 200 && code < 300) || code == 403 || code == 404) stopWaiting(id);  // reminded, or closed or deleted by hand
  else startWaiting(id, t + 300);  // Discord trouble: try again in 5 minutes
  Serial.printf("ticket reminder: open=%d HTTP %d\n", open, code);
  return true;
}

// "REMINDTEST" over USB. Uses a pretend ticket; the one message goes to owners-chat without pinging and is deleted right away.
void remindTest() {
  const uint64_t fake = 1;
  uint32_t t = (uint32_t)time(nullptr);
  std::vector<TicketWait> real = waits;
  waits.clear();
  int bad = 0;
  auto check = [&](const char *what, bool ok) { if (!ok) bad++; Serial.printf("  %s: %s\n", what, ok ? "ok" : "WRONG"); };
  startWaiting(fake, t + REMIND_SECONDS);
  check("quiet at 29 minutes", overdue(t + 29 * 60) == 0);
  check("due at 30 minutes", overdue(t + 30 * 60) == fake);
  waits.clear();
  loadWaits();
  check("remembered after a restart", waits.size() == 1 && waits[0].channel == fake && waits[0].due == t + REMIND_SECONDS);
  stopWaiting(fake);
  check("quiet once claimed", overdue(t + 86400) == 0);
  startWaiting(fake, t + 60 + REMIND_SECONDS);
  startWaiting(fake, t + 120 + REMIND_SECONDS);
  check("unclaiming starts over, one entry", waits.size() == 1 && overdue(t + 60 + REMIND_SECONDS) == 0);
  stopWaiting(fake);
  if (ownersId.length()) {
    startWaiting(num(ownersId), t - 1);  // a real channel that is not an open ticket: must be dropped without a message
    remindStep();
    check("skips a channel that is not an open ticket", waits.empty());
    JsonDocument made;
    int code = sendReminder(ownersId, false, &made);
    check("message can be sent", code == 200);
    if (code == 200) check("test message deleted", call("DELETE", "/channels/" + ownersId + "/messages/" + made["id"].as<String>()) == 204);
  }
  waits = real;
  saveWaits();
  Serial.printf("REMINDTEST DONE wrong=%d\n", bad);
}