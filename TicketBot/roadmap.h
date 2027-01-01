// The Ukishima roadmap shown in 🗺️・roadmap. Raise ROADMAP_VERSION after changing anything here, so the posts are rewritten.
// Who is assigned and the status are saved on the board under the task's number: never reuse or renumber an existing one.
// Task text: 95 characters at most (it is also a menu option). At most 25 tasks per phase.
#pragma once
const uint32_t ROADMAP_VERSION = 1;
enum : uint8_t { TODO = 0, DOING = 1, DONE = 2 };
struct RoadTask { uint16_t id; const char *text; uint8_t start; };  // start = its status until someone changes it
struct RoadPhase { const char *title, *goal; const RoadTask *tasks; int count; };
struct TaskRec { uint64_t who[3]; uint16_t id; uint8_t status; };  // what is saved for a task: up to 3 people and its status

const RoadTask RM1[] = {
  {101, "Four islands joined by bridges", DONE},
  {102, "Downtown based on the real Shibuya", DONE},
  {103, "Signs, lighting and loading screen", DONE},
  {104, "First lag cleanup", DONE},
  {105, "Check the back streets, Meiji-dori and the east station", TODO},
  {106, "Test on a phone and a weak PC, and fix what lags", TODO},
  {107, "Decide how big the safe zone is", TODO},
  {108, "Clear the old map backups out of the game file", TODO},
  {109, "Add the OpenStreetMap credit to the game", TODO},
};
const RoadTask RM2[] = {
  {201, "Decide what to keep from the first combat version", TODO},
  {202, "Basic combo: 4 hits that feel good", TODO},
  {203, "Block, parry and dash", TODO},
  {204, "Combat animations", TODO},
  {205, "Hit effects and sounds", TODO},
  {206, "Katami: Umbrella (shield and glide)", TODO},
  {207, "Katami: Wind Chime (wind blades)", TODO},
  {208, "Katami: Bicycle Bell (hits that repeat)", TODO},
  {209, "Omokage ultimates for the first 3 Katami", TODO},
  {210, "Tune the Fade meter so nobody can spam powers", TODO},
  {211, "Fix the odd crouched pose", TODO},
  {212, "Phone buttons", TODO},
};
const RoadTask RM3[] = {
  {301, "Katami rolling and the Katami dealer", TODO},
  {302, "Katami: Kendama (bouncing strikes)", TODO},
  {303, "Katami: Baseball Bat (heavy knockback)", TODO},
  {304, "Katami: Train Pass (dash along rail lines)", TODO},
  {305, "Katami: Fishing Reel (grapples and pulls)", TODO},
  {306, "Katami: Calligraphy Brush (ink blades and walls)", TODO},
  {307, "Levels up to 100 and the 3 stats (Body, Combat, Katami)", TODO},
  {308, "Yen: how you earn it and what you spend it on", TODO},
  {309, "Quest board with quick quests (2 to 4 minutes each)", TODO},
  {310, "Strays: models and attacks for the umbrella crow and vending-machine crab", TODO},
  {311, "Test saving in the published game", TODO},
};
const RoadTask RM4[] = {
  {401, "Duel button: challenge anyone to a 1v1", TODO},
  {402, "Arena on Station Island", TODO},
  {403, "Scale everyone to the same level in the arena", TODO},
  {404, "Bounties and the bounty board", TODO},
  {405, "Safe zone and PvP rules", TODO},
};
const RoadTask RM5[] = {
  {501, "Main screen: health, Fade and Resolve bars", TODO},
  {502, "Menus: stats, Katami and quests", TODO},
  {503, "Music for each island", TODO},
  {504, "World sounds: trains, wind and crowds", TODO},
  {505, "Settings menu: graphics and sound", TODO},
  {506, "Characters for the dealer, quests and streets", TODO},
};
const RoadTask RM6[] = {
  {601, "Short tutorial for new players", TODO},
  {602, "Run a closed playtest with the Discord", TODO},
  {603, "Fix the biggest bugs from the playtest", TODO},
  {604, "Balance all 8 Katami", TODO},
  {605, "Check for cheats and exploits", TODO},
  {606, "Test a full server", TODO},
};
const RoadTask RM7[] = {
  {701, "Game passes and shop (show the odds if rolls are sold)", TODO},
  {702, "Game icon and thumbnails", TODO},
  {703, "Game page text and the Roblox content questionnaire", TODO},
  {704, "TikTok teasers", TODO},
  {705, "Launch announcement for the Discord", TODO},
  {706, "Make the game public", TODO},
};
const RoadTask RM8[] = {
  {801, "Stray raids: co-op waves", TODO},
  {802, "Low Wards: the island where PvP is always on", TODO},
  {803, "Bigger map with more of the real Tokyo", TODO},
  {804, "The other 6 Katami", TODO},
  {805, "Ranked seasons", TODO},
  {806, "Story quests from the manga", TODO},
};
#define PHASE(title, goal, list) {title, goal, list, sizeof list / sizeof list[0]}
const RoadPhase PHASES[] = {
  PHASE("🗺️ Phase 1: Finish the map", "the game runs smoothly on a phone.", RM1),
  PHASE("⚔️ Phase 2: Make fighting fun", "friends duel and ask for a rematch.", RM2),
  PHASE("📿 Phase 3: Katami and levelling", "a new player can reach level 30 in about an hour.", RM3),
  PHASE("🏟️ Phase 4: PvP", "a new player can beat a veteran in the arena with skill.", RM4),
  PHASE("🎨 Phase 5: UI, sound and characters", "nothing on screen looks like a placeholder.", RM5),
  PHASE("🧪 Phase 6: Playtest", "a full server plays with no game-breaking bugs.", RM6),
  PHASE("🚀 Phase 7: Launch", "the game is public.", RM7),
  PHASE("🌊 Phase 8: After launch", "this one never ends.", RM8),
};
const int NPHASES = sizeof PHASES / sizeof PHASES[0];
