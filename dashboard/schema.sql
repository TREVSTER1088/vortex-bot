-- Vortex Bot dashboard storage (Cloudflare D1).
CREATE TABLE IF NOT EXISTS kv (k TEXT PRIMARY KEY, v TEXT);
-- One row per board report (about one a minute), kept 30 days.
CREATE TABLE IF NOT EXISTS samples (
  t INTEGER PRIMARY KEY, online INTEGER, heap INTEGER, rssi INTEGER, ping INTEGER,
  members INTEGER, presence INTEGER, dm INTEGER, dj INTEGER, dl INTEGER, dc INTEGER
);
-- offline = no reports from the board; discord = board reporting but not connected to Discord; restart = board started up.
CREATE TABLE IF NOT EXISTS events (
  id INTEGER PRIMARY KEY AUTOINCREMENT, kind TEXT NOT NULL, start INTEGER NOT NULL, end INTEGER, note TEXT
);
CREATE INDEX IF NOT EXISTS events_start ON events (start);
CREATE INDEX IF NOT EXISTS events_open ON events (kind, end);
