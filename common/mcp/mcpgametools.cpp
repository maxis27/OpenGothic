#include "mcpgametools.h"

#include <Tempest/Application>
#include <Tempest/Log>
#include <Tempest/MemWriter>
#include <Tempest/SystemApi>
#include <Tempest/TextCodec>

#include <rapidjson/stringbuffer.h>
#include <rapidjson/writer.h>

#include <algorithm>
#include <cctype>
#include <cmath>

#include "world/objects/npc.h"
#include "physics/dynamicworld.h"
#include "camera.h"
#include "world/objects/item.h"
#include "world/objects/interactive.h"
#include "world/world.h"
#include "world/waypoint.h"
#include "world/waypath.h"
#include "world/aiqueue.h"
#include "game/aistate.h"
#include "utils/fileutil.h"
#include "utils/string_frm.h"
#include "mainwindow.h"
#include "commandline.h"
#include "gothic.h"

using namespace Tempest;

using JsonWriter = rapidjson::Writer<rapidjson::StringBuffer>;

static constexpr size_t   MaxMessages      = 50;
static constexpr uint64_t ScreenshotTimeout = 5000;

static const struct {
  const char*      name;
  KeyCodec::Action action;
  } gameActions[] = {
  {"Forward",       KeyCodec::Forward},
  {"Back",          KeyCodec::Back},
  {"Left",          KeyCodec::Left},
  {"Right",         KeyCodec::Right},
  {"RotateL",       KeyCodec::RotateL},
  {"RotateR",       KeyCodec::RotateR},
  {"Jump",          KeyCodec::Jump},
  {"ActionGeneric", KeyCodec::ActionGeneric},
  {"ActionLeft",    KeyCodec::ActionLeft},
  {"ActionRight",   KeyCodec::ActionRight},
  {"Parade",        KeyCodec::Parade},
  {"Walk",          KeyCodec::Walk},
  {"Sneak",         KeyCodec::Sneak},
  {"Weapon",        KeyCodec::Weapon},
  {"Inventory",     KeyCodec::Inventory},
  {"Status",        KeyCodec::Status},
  {"Log",           KeyCodec::Log},
  {"Map",           KeyCodec::Map},
  {"Heal",          KeyCodec::Heal},
  {"Potion",        KeyCodec::Potion},
  {"LookBack",      KeyCodec::LookBack},
  {"FirstPerson",   KeyCodec::FirstPerson},
  };

static const struct {
  const char*            name;
  Event::KeyType key;
  } keyNames[] = {
  {"Escape", Event::K_ESCAPE},   {"Esc",      Event::K_ESCAPE},
  {"Return", Event::K_Return},   {"Enter",    Event::K_Return},
  {"Space",  Event::K_Space},    {"Tab",      Event::K_Tab},
  {"Back",   Event::K_Back},     {"Backspace",Event::K_Back},
  {"Delete", Event::K_Delete},   {"Insert",   Event::K_Insert},
  {"Home",   Event::K_Home},     {"End",      Event::K_End},
  {"PageUp", Event::K_PageUp},   {"PageDown", Event::K_PageDown},
  {"Up",     Event::K_Up},       {"Down",     Event::K_Down},
  {"Left",   Event::K_Left},     {"Right",    Event::K_Right},
  {"LShift", Event::K_LShift},   {"RShift",   Event::K_RShift},
  {"Shift",  Event::K_LShift},
  {"LCtrl",  Event::K_LControl}, {"RCtrl",    Event::K_RControl},
  {"Ctrl",   Event::K_LControl},
  {"LAlt",   Event::K_LAlt},     {"RAlt",     Event::K_RAlt},
  {"Alt",    Event::K_LAlt},
  };

static const char* bodyStateNames[] = {
  "STAND", "WALK", "SNEAK", "RUN", "SPRINT", "SWIM", "CRAWL", "DIVE", "JUMP", "CLIMB", "FALL", "SIT", "LIE",
  "INVENTORY", "ITEMINTERACT", "MOBINTERACT", "MOBINTERACT_INTERRUPT", "TAKEITEM", "DROPITEM", "THROWITEM",
  "PICKPOCKET", "STUMBLE", "UNCONSCIOUS", "DEAD", "AIMNEAR", "AIMFAR", "HIT", "PARADE", "CASTING", "PETRIFIED",
  "CONTROLLING", "MAX",
  };

// Daedalus scripts store text in the Windows code page of their localization; JSON needs UTF-8.
static const uint16_t cp1250[128] = {
  0x20AC, 0xFFFD, 0x201A, 0xFFFD, 0x201E, 0x2026, 0x2020, 0x2021,
  0xFFFD, 0x2030, 0x0160, 0x2039, 0x015A, 0x0164, 0x017D, 0x0179,
  0xFFFD, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014,
  0xFFFD, 0x2122, 0x0161, 0x203A, 0x015B, 0x0165, 0x017E, 0x017A,
  0x00A0, 0x02C7, 0x02D8, 0x0141, 0x00A4, 0x0104, 0x00A6, 0x00A7,
  0x00A8, 0x00A9, 0x015E, 0x00AB, 0x00AC, 0x00AD, 0x00AE, 0x017B,
  0x00B0, 0x00B1, 0x02DB, 0x0142, 0x00B4, 0x00B5, 0x00B6, 0x00B7,
  0x00B8, 0x0105, 0x015F, 0x00BB, 0x013D, 0x02DD, 0x013E, 0x017C,
  0x0154, 0x00C1, 0x00C2, 0x0102, 0x00C4, 0x0139, 0x0106, 0x00C7,
  0x010C, 0x00C9, 0x0118, 0x00CB, 0x011A, 0x00CD, 0x00CE, 0x010E,
  0x0110, 0x0143, 0x0147, 0x00D3, 0x00D4, 0x0150, 0x00D6, 0x00D7,
  0x0158, 0x016E, 0x00DA, 0x0170, 0x00DC, 0x00DD, 0x0162, 0x00DF,
  0x0155, 0x00E1, 0x00E2, 0x0103, 0x00E4, 0x013A, 0x0107, 0x00E7,
  0x010D, 0x00E9, 0x0119, 0x00EB, 0x011B, 0x00ED, 0x00EE, 0x010F,
  0x0111, 0x0144, 0x0148, 0x00F3, 0x00F4, 0x0151, 0x00F6, 0x00F7,
  0x0159, 0x016F, 0x00FA, 0x0171, 0x00FC, 0x00FD, 0x0163, 0x02D9,
  };

static const uint16_t cp1251[128] = {
  0x0402, 0x0403, 0x201A, 0x0453, 0x201E, 0x2026, 0x2020, 0x2021,
  0x20AC, 0x2030, 0x0409, 0x2039, 0x040A, 0x040C, 0x040B, 0x040F,
  0x0452, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014,
  0xFFFD, 0x2122, 0x0459, 0x203A, 0x045A, 0x045C, 0x045B, 0x045F,
  0x00A0, 0x040E, 0x045E, 0x0408, 0x00A4, 0x0490, 0x00A6, 0x00A7,
  0x0401, 0x00A9, 0x0404, 0x00AB, 0x00AC, 0x00AD, 0x00AE, 0x0407,
  0x00B0, 0x00B1, 0x0406, 0x0456, 0x0491, 0x00B5, 0x00B6, 0x00B7,
  0x0451, 0x2116, 0x0454, 0x00BB, 0x0458, 0x0405, 0x0455, 0x0457,
  0x0410, 0x0411, 0x0412, 0x0413, 0x0414, 0x0415, 0x0416, 0x0417,
  0x0418, 0x0419, 0x041A, 0x041B, 0x041C, 0x041D, 0x041E, 0x041F,
  0x0420, 0x0421, 0x0422, 0x0423, 0x0424, 0x0425, 0x0426, 0x0427,
  0x0428, 0x0429, 0x042A, 0x042B, 0x042C, 0x042D, 0x042E, 0x042F,
  0x0430, 0x0431, 0x0432, 0x0433, 0x0434, 0x0435, 0x0436, 0x0437,
  0x0438, 0x0439, 0x043A, 0x043B, 0x043C, 0x043D, 0x043E, 0x043F,
  0x0440, 0x0441, 0x0442, 0x0443, 0x0444, 0x0445, 0x0446, 0x0447,
  0x0448, 0x0449, 0x044A, 0x044B, 0x044C, 0x044D, 0x044E, 0x044F,
  };

static const uint16_t cp1252[128] = {
  0x20AC, 0xFFFD, 0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021,
  0x02C6, 0x2030, 0x0160, 0x2039, 0x0152, 0xFFFD, 0x017D, 0xFFFD,
  0xFFFD, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014,
  0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0xFFFD, 0x017E, 0x0178,
  0x00A0, 0x00A1, 0x00A2, 0x00A3, 0x00A4, 0x00A5, 0x00A6, 0x00A7,
  0x00A8, 0x00A9, 0x00AA, 0x00AB, 0x00AC, 0x00AD, 0x00AE, 0x00AF,
  0x00B0, 0x00B1, 0x00B2, 0x00B3, 0x00B4, 0x00B5, 0x00B6, 0x00B7,
  0x00B8, 0x00B9, 0x00BA, 0x00BB, 0x00BC, 0x00BD, 0x00BE, 0x00BF,
  0x00C0, 0x00C1, 0x00C2, 0x00C3, 0x00C4, 0x00C5, 0x00C6, 0x00C7,
  0x00C8, 0x00C9, 0x00CA, 0x00CB, 0x00CC, 0x00CD, 0x00CE, 0x00CF,
  0x00D0, 0x00D1, 0x00D2, 0x00D3, 0x00D4, 0x00D5, 0x00D6, 0x00D7,
  0x00D8, 0x00D9, 0x00DA, 0x00DB, 0x00DC, 0x00DD, 0x00DE, 0x00DF,
  0x00E0, 0x00E1, 0x00E2, 0x00E3, 0x00E4, 0x00E5, 0x00E6, 0x00E7,
  0x00E8, 0x00E9, 0x00EA, 0x00EB, 0x00EC, 0x00ED, 0x00EE, 0x00EF,
  0x00F0, 0x00F1, 0x00F2, 0x00F3, 0x00F4, 0x00F5, 0x00F6, 0x00F7,
  0x00F8, 0x00F9, 0x00FA, 0x00FB, 0x00FC, 0x00FD, 0x00FE, 0x00FF,
  };

static bool isUtf8(std::string_view s) {
  for(size_t i=0; i<s.size();) {
    const uint8_t c = uint8_t(s[i]);
    size_t        n = 0;
    if(c<0x80)
      n = 0;
    else if((c&0xE0)==0xC0 && c>=0xC2)
      n = 1;
    else if((c&0xF0)==0xE0)
      n = 2;
    else if((c&0xF8)==0xF0 && c<=0xF4)
      n = 3;
    else
      return false;
    if(i+n>=s.size() && n>0)
      return false;
    for(size_t k=1; k<=n; ++k)
      if((uint8_t(s[i+k])&0xC0)!=0x80)
        return false;
    i += n+1;
    }
  return true;
  }

static std::string gameText(std::string_view s) {
  if(isUtf8(s))
    return std::string(s);

  const uint16_t* table = cp1250;
  switch(ScriptLang(Gothic::inst().settingsGetI("GAME", "language"))) {
    case ScriptLang::RU:
      table = cp1251;
      break;
    case ScriptLang::FR:
    case ScriptLang::ES:
    case ScriptLang::IT:
      table = cp1252;
      break;
    default:
      // PL, CZ, and DE/EN (their letters are the same in 1250 and 1252)
      break;
    }

  std::string ret;
  ret.reserve(s.size()+s.size()/2);
  for(char ch:s) {
    const uint8_t c = uint8_t(ch);
    if(c<0x80) {
      ret.push_back(ch);
      continue;
      }
    const uint32_t u = table[c-0x80];
    if(u<0x800) {
      ret.push_back(char(0xC0 | (u>>6)));
      ret.push_back(char(0x80 | (u&0x3F)));
      } else {
      ret.push_back(char(0xE0 | (u>>12)));
      ret.push_back(char(0x80 | ((u>>6)&0x3F)));
      ret.push_back(char(0x80 | (u&0x3F)));
      }
    }
  return ret;
  }

static bool iequals(std::string_view a, std::string_view b) {
  if(a.size()!=b.size())
    return false;
  for(size_t i=0; i<a.size(); ++i)
    if(std::tolower(uint8_t(a[i]))!=std::tolower(uint8_t(b[i])))
      return false;
  return true;
  }

static bool icontains(std::string_view str, std::string_view sub) {
  auto it = std::search(str.begin(), str.end(), sub.begin(), sub.end(), [](char a, char b) {
    return std::tolower(uint8_t(a))==std::tolower(uint8_t(b));
    });
  return it!=str.end();
  }

static std::string_view weaponStateName(WeaponState ws) {
  switch(ws) {
    case WeaponState::NoWeapon: return "none";
    case WeaponState::Fist:     return "fist";
    case WeaponState::W1H:      return "1h";
    case WeaponState::W2H:      return "2h";
    case WeaponState::Bow:      return "bow";
    case WeaponState::CBow:     return "crossbow";
    case WeaponState::Mage:     return "magic";
    }
  return "none";
  }

static std::string_view symbolName(World& world, size_t id) {
  if(auto s = world.script().findSymbol(id))
    return s->name();
  return "";
  }

static void writeStr(JsonWriter& w, std::string_view s) {
  const auto u = gameText(s);
  w.String(u.data(), rapidjson::SizeType(u.size()));
  }

static void writeVec(JsonWriter& w, const Vec3& v) {
  w.StartArray();
  w.Int(int(std::lround(v.x)));
  w.Int(int(std::lround(v.y)));
  w.Int(int(std::lround(v.z)));
  w.EndArray();
  }

// what the player can see: within sight range, on screen, and no wall between the player's eyes and the point
static constexpr float SightRange = 4000.f;

static bool canSeePoint(const Npc& pl, const Vec3& p, float stopShort) {
  auto world  = Gothic::inst().world();
  auto camera = Gothic::inst().camera();
  if(world==nullptr || camera==nullptr)
    return false;
  if((p-pl.position()).length()>SightRange)
    return false;
  // project without the perspective divide first: a point behind the camera has w<=0,
  // and dividing by it would flip x, y and z and put the point back on screen
  Vec4 sp(p.x, p.y, p.z, 1.f);
  camera->viewProj().project(sp);
  if(sp.w<=0.f)
    return false;
  if(std::abs(sp.x/sp.w)>1.f || std::abs(sp.y/sp.w)>1.f || sp.z<0.f)
    return false;
  // stop short of the target: its own collision mesh (chest, door) would block the ray
  const Vec3  eye = pl.mapHeadBone();
  const Vec3  d   = p-eye;
  const float len = d.length();
  if(len<=stopShort)
    return true;
  return !world->physic()->ray(eye, eye + d*((len-stopShort)/len)).hasCol;
  }

static bool canSee(const Npc& pl, const Npc& npc) {
  if(&pl==&npc)
    return true;
  if(canSeePoint(pl, npc.centerPosition(), 30.f))
    return true;
  return canSeePoint(pl, npc.mapHeadBone(), 10.f);
  }

static bool canSee(const Npc& pl, const Item& it) {
  return canSeePoint(pl, it.midPosition(), 10.f);
  }

static bool canSee(const Npc& pl, const Interactive& m) {
  if(pl.interactive()==&m)
    return true;
  return canSeePoint(pl, m.position()+Vec3(0, 60, 0), 80.f);
  }

// angle from the player's facing to the point; positive is to the left, as turn 'degrees'
static int bearing(const Npc& pl, const Vec3& p) {
  const Vec3 d = p-pl.position();
  // the same angle as Npc::setDirection(Vec3)
  const float dir = (d.x!=0.f || d.z!=0.f) ? 180.f*std::atan2(d.z, d.x)/float(M_PI) : pl.rotation();
  return int(std::lround(std::remainder(dir-pl.rotation(), 360.f)));
  }

static void writeNpcBase(JsonWriter& w, World& world, Npc& npc) {
  w.Key("name");      writeStr(w, npc.displayName());
  w.Key("instance");  writeStr(w, symbolName(world, npc.instanceSymbol()));
  w.Key("position");  writeVec(w, npc.position());
  w.Key("rotation");  w.Int(int(std::lround(std::remainder(npc.rotation(), 360.f))));
  w.Key("hp");        w.Int(npc.attribute(ATR_HITPOINTS));
  w.Key("hpMax");     w.Int(npc.attribute(ATR_HITPOINTSMAX));
  w.Key("level");     w.Int(npc.level());
  w.Key("guild");     w.Uint(npc.guild());
  w.Key("weapon");    writeStr(w, weaponStateName(npc.weaponState()));
  w.Key("bodyState"); writeStr(w, bodyStateNames[uint32_t(npc.bodyState()) & 0x1F]);
  w.Key("aiState");   writeStr(w, npc.aiStateFn().isValid() ? world.script().aiState(npc.aiStateFn()).name() : "");
  w.Key("dead");      w.Bool(npc.isDead());
  w.Key("unconscious"); w.Bool(npc.isUnconscious());
  }

// an NPC as the player sees it: no internal names, exact health, level, guild or AI state
static void writeNpcSeen(JsonWriter& w, const Npc& pl, Npc& npc, bool focused) {
  w.Key("name");      writeStr(w, npc.displayName());
  w.Key("bearing");   w.Int(bearing(pl, npc.position()));
  w.Key("weapon");    writeStr(w, weaponStateName(npc.weaponState()));
  w.Key("dead");      w.Bool(npc.isDead());
  w.Key("unconscious"); w.Bool(npc.isUnconscious());
  if(focused) {
    // the health bar of the focused NPC
    const int hpMax = std::max(1, npc.attribute(ATR_HITPOINTSMAX));
    w.Key("healthPercent"); w.Int(std::clamp(100*npc.attribute(ATR_HITPOINTS)/hpMax, 0, 100));
    }
  }

bool McpGameTools::knowsMap() const {
  if(!sightOnly())
    return true;
  auto world = Gothic::inst().world();
  auto pl    = Gothic::inst().player();
  if(world==nullptr || pl==nullptr)
    return false;
  for(auto it = pl->inventory().iterator(Inventory::T_Inventory); it.isValid(); ++it) {
    const auto name = symbolName(*world, it->clsId());
    if(icontains(name, "ITWR") && icontains(name, "MAP"))
      return true;
    }
  return false;
  }

void McpGameTools::needMap(std::string_view what) const {
  if(!knowsMap())
    throw McpServer::Refusal(std::string(what) + " needs a map in the inventory with the tool set " +
                             McpServer::tierName(server.tier()) + " (the player knows only what they can see)");
  }

McpGameTools::McpGameTools(MainWindow& owner, uint16_t port)
  :owner(owner), server(port) {
  marvin.print.bind(this, &McpGameTools::onMarvinPrint);
  Gothic::inst().onPrint      .bind(this, &McpGameTools::onPrint);
  Gothic::inst().onPrintScreen.bind(this, &McpGameTools::onPrintScreen);
  Gothic::inst().onStartLoading.bind(this, &McpGameTools::onStartLoading);
  setupTools();
  const auto tools = CommandLine::inst().mcpTools();
  if(tools=="all")
    server.setMaxTier(McpServer::Tier::All);
  else if(tools=="inspect")
    server.setMaxTier(McpServer::Tier::Inspect);
  else if(tools=="assist")
    server.setMaxTier(McpServer::Tier::Assist);
  else if(tools=="input")
    server.setMaxTier(McpServer::Tier::Input);
  else {
    Log::e("MCP: unknown -mcp-tools \"", std::string(tools), "\" (expected input, assist, inspect or all); using input");
    server.setMaxTier(McpServer::Tier::Input);
    }
  server.setCallLog("mcp-calls.jsonl");
  server.start();
  }

McpGameTools::~McpGameTools() {
  if(mcpPaused)
    Gothic::inst().popPause();
  Gothic::inst().onPrint      .ubind(this, &McpGameTools::onPrint);
  Gothic::inst().onPrintScreen.ubind(this, &McpGameTools::onPrintScreen);
  Gothic::inst().onStartLoading.ubind(this, &McpGameTools::onStartLoading);
  }

void McpGameTools::onStartLoading() {
  messages.clear();
  shown.clear();
  }

void McpGameTools::tick() {
  // Marvin mode (typed in the menu, or on by default in debug builds) gives cheat keys such as F8
  if(server.tier()!=McpServer::Tier::All && Gothic::inst().isMarvinEnabled())
    Gothic::inst().setMarvinEnabled(false);
  server.poll();
  updatePause();
  }

void McpGameTools::updatePause() {
  // game time runs only while a tool call that needs it (wait, walk_to, press_keys, ...) is in progress
  const bool want = holdPause && !server.hasPending() && Gothic::inst().world()!=nullptr;
  if(want==mcpPaused)
    return;
  if(want)
    Gothic::inst().pushPause(); else
    Gothic::inst().popPause();
  mcpPaused = want;
  }

void McpGameTools::pause(McpServer::Call& c) {
  auto v = c.arg("paused");
  if(v==nullptr || !v->IsBool())
    return c.error("'paused' must be true or false");
  holdPause = v->GetBool();
  updatePause();
  c.text(holdPause ? "paused: the game runs only during wait, walk_to, press_keys and other calls that take time"
                   : "running");
  }

void McpGameTools::setupTools() {
  using Tier = McpServer::Tier;
  // input: only what a human player has - the screen, keyboard and mouse (plus pause and call counts);
  // assist: player actions done for the client, knowing only what the player can see (the rest of the tools);
  // inspect: game rules are kept, but with full knowledge (NPCs through walls, coordinates, waypoints, game state);
  // all: what the game itself offers beyond normal play (console, Marvin mode)
  static const char* inputTools[] = {
    "screenshot", "press_keys", "mouse_move", "pause", "wait",
    };
  static const char* allTools[] = {
    "console",
    };
  auto tierOf = [](std::string_view name) {
    for(auto i:inputTools)
      if(name==i)
        return Tier::Input;
    for(auto i:allTools)
      if(name==i)
        return Tier::All;
    return Tier::Assist;
    };

  auto add = [this, tierOf](const char* name, const char* desc, const char* schema, void (McpGameTools::*fn)(McpServer::Call&)) {
    McpServer::Tool t;
    t.name        = name;
    t.description = desc;
    t.inputSchema = schema;
    t.tier        = tierOf(name);
    t.run         = [this, fn](McpServer::Call& c) { (this->*fn)(c); };
    server.addTool(std::move(t));
    };

  static const char* noArgs = R"({"type":"object","properties":{}})";

  add("game_status",
      "Game state: menu/loading/video/in_game, open UI (main menu, dialog with its choices, inventory, document), "
      "world name, game time, FPS and recent on-screen messages. With the tool set assist it reports only what is "
      "on screen now: the day and time only while the log screen is open, and only messages still displayed.",
      noArgs, &McpGameTools::gameStatus);
  add("get_player",
      "Player character: position, rotation, attributes, experience, weapon mode, body state, focused object.",
      noArgs, &McpGameTools::getPlayer);
  add("list_npcs",
      "NPCs near the player, nearest first. The returned id can be passed to get_inventory and turn; "
      "ids change when NPCs are added or removed (spawn, death), so list again after that.",
      R"({"type":"object","properties":{)"
      R"("radius":{"type":"number","description":"Search radius in cm, default 3000"},)"
      R"("name":{"type":"string","description":"Case-insensitive substring of display name or instance name"},)"
      R"("limit":{"type":"integer","description":"Maximum number of NPCs, default 30"}}})",
      &McpGameTools::listNpcs);
  add("get_inventory",
      "Inventory of the player, or of an NPC given its id from list_npcs.",
      R"({"type":"object","properties":{"npc":{"type":"integer","description":"NPC id from list_npcs; player when omitted"}}})",
      &McpGameTools::getInventory);
  add("screenshot",
      "Captures the next rendered frame, including HUD and menus.",
      R"({"type":"object","properties":{)"
      R"("max_width":{"type":"integer","description":"Downscale to this width, default 1024"},)"
      R"("format":{"type":"string","enum":["jpg","png"],"description":"Default jpg"}}})",
      &McpGameTools::screenshot);
  add("console",
      "Runs a Marvin console command, as typed in the F2 console (e.g. 'goto waypoint NW_CITY_HABOUR_01', "
      "'insert ItMw_1h_Bau_Mace', 'set time 12 0', 'cheat god', 'goto pos 0 0 0').",
      R"({"type":"object","properties":{"command":{"type":"string"}},"required":["command"]})",
      &McpGameTools::console);
  add("press_keys",
      "Presses keys together, holds them, then releases them in reverse order. A key is either a game action "
      "(Forward, Back, Left, Right, RotateL, RotateR, Jump, ActionGeneric, ActionLeft, ActionRight, Parade, Walk, "
      "Sneak, Weapon, Inventory, Status, Log, Map, Heal, Potion, LookBack, FirstPerson) mapped through the "
      "player's key bindings, or a physical key (A-Z, 0-9, F1-F12, Escape, Return, Space, Tab, Back, Delete, "
      "Up, Down, Left, Right, LShift, LCtrl, LAlt, MouseLeft, MouseRight, MouseMiddle). Prefix with 'key:' to "
      "force the physical key when the name is also an action (e.g. 'key:Left'). Menus and dialogs use Up, "
      "Down, Return and Escape. Fighting: 'Weapon' draws or sheathes; with a weapon drawn, "
      "['ActionGeneric','Forward'] attacks forward, ['ActionGeneric','Left'/'Right'] swings sideways, "
      "['ActionGeneric','Back'] or 'Parade' blocks. A bow needs ActionGeneric held to aim, then released.",
      R"({"type":"object","properties":{)"
      R"("keys":{"type":"array","items":{"type":"string"}},)"
      R"("hold_ms":{"type":"integer","description":"How long to hold, default 100, max 30000"}},"required":["keys"]})",
      &McpGameTools::pressKeys);
  add("mouse_move",
      "Moves the mouse like a player does, through the game's own mouse handling: dx turns the player and camera "
      "(positive turns right), dy tilts the camera. Units are mouse counts, so the angle depends on the game's mouse "
      "sensitivity; turning is limited to 720 degrees per second. Needs mouse control enabled in the game settings.",
      R"({"type":"object","properties":{)"
      R"("dx":{"type":"number","description":"Horizontal movement, e.g. 100"},)"
      R"("dy":{"type":"number","description":"Vertical movement, default 0"},)"
      R"("ms":{"type":"integer","description":"Spread the movement over this time, default 200, max 5000"}}})",
      &McpGameTools::mouseMove);
  add("turn",
      "Turns the player: by a relative angle, to an absolute angle, towards an NPC, or towards a position.",
      R"({"type":"object","properties":{)"
      R"("degrees":{"type":"number","description":"Relative turn, positive turns left, counter-clockwise seen from above"},)"
      R"("angle":{"type":"number","description":"Absolute rotation as reported by get_player"},)"
      R"("npc":{"type":"integer","description":"NPC id from list_npcs"},)"
      R"("x":{"type":"number"},"z":{"type":"number"}}})",
      &McpGameTools::turn);
  add("new_game",
      "Starts a new game, like New Game in the main menu.",
      R"({"type":"object","properties":{"world":{"type":"string","description":"World file, default from game settings, e.g. newworld.zen"}}})",
      &McpGameTools::newGame);
  add("load_game",
      "Loads a save slot (1-20, or 0 for the quick save).",
      R"({"type":"object","properties":{"slot":{"type":"integer"}},"required":["slot"]})",
      &McpGameTools::loadGame);
  add("save_game",
      "Saves the game to a slot (1-20, or 0 for the quick save).",
      R"({"type":"object","properties":{"slot":{"type":"integer"},"name":{"type":"string"}},"required":["slot"]})",
      &McpGameTools::saveGame);
  add("pause",
      "Pauses the game between tool calls. While paused, game time runs only during calls that take time "
      "(wait, walk_to, press_keys, use_item, take_item, ...), so nothing happens while you think.",
      R"({"type":"object","properties":{"paused":{"type":"boolean"}},"required":["paused"]})",
      &McpGameTools::pause);
  add("wait",
      "Lets the game run, for a time or until a condition: 'in_game' (world loaded, no loading screen or video) "
      "or 'idle' (no loading or saving in progress). Intro videos need Escape (press_keys) to be skipped.",
      R"({"type":"object","properties":{)"
      R"("ms":{"type":"integer","description":"Time to wait, or timeout when 'until' is set. Default 1000 (60000 with 'until'), max 120000"},)"
      R"("until":{"type":"string","enum":["in_game","idle"]}}})",
      &McpGameTools::wait);
  add("find_waypoints",
      "Waypoints of the world's waynet, nearest first: by name substring and/or around a position "
      "(the player when x/z are omitted). Distance is 3D around the player or when y is given, else 2D. "
      "Waypoint names work with walk_to and path_to.",
      R"({"type":"object","properties":{)"
      R"("name":{"type":"string","description":"Case-insensitive substring"},)"
      R"("x":{"type":"number"},"y":{"type":"number","description":"Height, optional"},"z":{"type":"number"},)"
      R"("radius":{"type":"number","description":"In cm, default 5000; ignored when only 'name' is given"},)"
      R"("limit":{"type":"integer","description":"Default 30"}}})",
      &McpGameTools::findWaypoints);
  add("path_to",
      "Route over the waynet from the player to a waypoint, an NPC, an item or the waypoint nearest to x/y/z, "
      "as a list of waypoints with positions. Does not move the player.",
      R"({"type":"object","properties":{)"
      R"("waypoint":{"type":"string"},"npc":{"type":"integer","description":"NPC id from list_npcs"},)"
      R"("item":{"type":"integer","description":"Item id from list_items"},)"
      R"("x":{"type":"number"},"y":{"type":"number","description":"Height, optional; without it the nearest waypoint is found in 2D"},"z":{"type":"number"}}})",
      &McpGameTools::pathTo);
  add("walk_to",
      "Walks the player along the waynet to a waypoint, an NPC, an item (close enough for take_item) or the "
      "waypoint nearest to x/y/z, like NPC AI. First leaves a chest, bench or bed the player is at. Returns when "
      "arrived or interrupted: dialog started, player took damage, stuck, or timeout.",
      R"({"type":"object","properties":{)"
      R"("waypoint":{"type":"string"},"npc":{"type":"integer","description":"NPC id from list_npcs"},)"
      R"("item":{"type":"integer","description":"Item id from list_items"},)"
      R"("mob":{"type":"integer","description":"Object id from list_mobs; walks to its nearest waypoint"},)"
      R"("x":{"type":"number"},"y":{"type":"number","description":"Height, optional; without it the nearest waypoint is found in 2D"},"z":{"type":"number"},)"
      R"("timeout_ms":{"type":"integer","description":"Default 120000, max 600000"}}})",
      &McpGameTools::walkTo);
  add("list_items",
      "Items lying in the world near the player, nearest first. The id can be passed to take_item; "
      "ids shift when items are taken or dropped, so list again after that.",
      R"({"type":"object","properties":{)"
      R"("radius":{"type":"number","description":"In cm, default 2000"},)"
      R"("name":{"type":"string","description":"Case-insensitive substring of name or instance"},)"
      R"("limit":{"type":"integer","description":"Default 30"}}})",
      &McpGameTools::listItems);
  add("take_item",
      "Picks up an item from the ground: by id (from list_items or get_player focus), or the nearest visible "
      "one of an instance. The player must stand within 300 cm with nothing in between; walk_to with 'item' "
      "gets there. A drawn weapon is put away first.",
      R"({"type":"object","properties":{"item":{"type":"integer"},)"
      R"("instance":{"type":"string","description":"e.g. ItPl_Health_Herb_01; used when 'item' is omitted"}}})",
      &McpGameTools::takeItem);
  add("loot_npc",
      "Takes the items of a dead or unconscious NPC within 300 cm, like the ransack screen: all of them, or one instance.",
      R"({"type":"object","properties":{"npc":{"type":"integer","description":"NPC id from list_npcs"},)"
      R"("instance":{"type":"string"}},"required":["npc"]})",
      &McpGameTools::lootNpc);
  add("list_mobs",
      "Interactive objects near the player, nearest first: chests, doors, beds, levers, ladders, workbenches. "
      "Shows whether a chest or door is locked for the player (no key) and its owner (taking from it is theft).",
      R"({"type":"object","properties":{)"
      R"("radius":{"type":"number","description":"In cm, default 1500"},)"
      R"("name":{"type":"string","description":"Case-insensitive substring of name or scheme, e.g. CHESTBIG"},)"
      R"("limit":{"type":"integer","description":"Default 30"}}})",
      &McpGameTools::listMobs);
  add("use_mob",
      "Uses an interactive object within 300 cm like the action key: opens a chest (lists its items) or starts "
      "lock picking when it is locked, opens a door, pulls a lever, lies in a bed. The weapon must be put away.",
      R"({"type":"object","properties":{"mob":{"type":"integer","description":"Object id from list_mobs"}},"required":["mob"]})",
      &McpGameTools::useMob);
  add("take_from_mob",
      "Takes items from the chest opened with use_mob: all, or one instance. Closes the chest after taking all, "
      "keeps it open after one instance; 'close' overrides. When closing, answers once the player stands next to "
      "the chest again.",
      R"({"type":"object","properties":{"instance":{"type":"string"},"close":{"type":"boolean"}}})",
      &McpGameTools::takeFromMob);
  add("dialog",
      "Advances an open dialog: optionally picks a choice (index into dialogChoices of game_status, from 0), "
      "then plays the lines, skipping each one, until the next choice menu, a trade screen or the end. "
      "Returns the lines said and the new choices.",
      R"({"type":"object","properties":{"choice":{"type":"integer"}}})",
      &McpGameTools::dialog);
  add("use_item",
      "Uses an item from the player's inventory by instance name, as from the inventory screen: drinks a potion, "
      "eats food, reads a scroll, equips or unequips a weapon or armor. A drawn weapon is put away first "
      "to drink or eat. Returns an error when the item had no effect.",
      R"({"type":"object","properties":{"instance":{"type":"string","description":"e.g. ItPo_Health_01"}},"required":["instance"]})",
      &McpGameTools::useItem);
  }

void McpGameTools::gameStatus(McpServer::Call& c) {
  auto&      g  = Gothic::inst();
  const auto ld = g.checkLoading();

  rapidjson::StringBuffer buf;
  JsonWriter              w(buf);
  w.StartObject();
  w.Key("state");
  if(ld==Gothic::LoadState::Loading || ld==Gothic::LoadState::Finalize)
    w.String("loading");
  else if(ld==Gothic::LoadState::Saving)
    w.String("saving");
  else if(owner.video.isActive())
    w.String("video");
  else if(g.world()==nullptr)
    w.String("menu");
  else
    w.String("in_game");

  w.Key("menuOpen");      w.Bool(owner.rootMenu.isActive());
  w.Key("paused");        w.Bool(g.isPause());
  w.Key("mcpPause");      w.Bool(holdPause);
  w.Key("inventoryOpen"); w.Bool(owner.inventory.isActive());
  if(owner.inventory.isActive()) {
    static const char* invStates[] = {"closed", "equip", "chest", "trade", "ransack", "lockpicking"};
    w.Key("inventoryState"); w.String(invStates[size_t(owner.inventory.isOpen())]);
    }
  w.Key("documentOpen");  w.Bool(owner.document.isActive());
  w.Key("chapterOpen");   w.Bool(owner.chapter.isActive());
  w.Key("fps");           w.Double(owner.fps.get());
  w.Key("window");
  w.StartArray(); w.Int(owner.w()); w.Int(owner.h()); w.EndArray();

  // below inspect: only what the player knows now - the world they are in, the day and time only while
  // the log screen shows them, and only messages still displayed
  const bool screenOnly = server.tier()<McpServer::Tier::Inspect;
  if(auto world = g.world()) {
    w.Key("world"); writeStr(w, world->name());
    }
  if(auto world = g.world(); world!=nullptr && (!screenOnly || owner.rootMenu.showsGameTime())) {
    const auto t = world->time();
    w.Key("day");   w.Int64(t.day());
    w.Key("time");  writeStr(w, string_frm(int(t.hour()), ":", (t.minute()<10 ? "0" : ""), int(t.minute())));
    }

  w.Key("dialogOpen"); w.Bool(owner.dialogs.isActive());
  if(owner.dialogs.isActive() && owner.dialogs.isChoiceMenuActive()) {
    w.Key("dialogChoices");
    w.StartArray();
    for(auto& ch:owner.dialogs.choices())
      writeStr(w, ch.title);
    w.EndArray();
    w.Key("dialogSelected"); w.Uint64(owner.dialogs.selectedChoice());
    }

  w.Key("messages");
  w.StartArray();
  if(screenOnly) {
    const uint64_t now = Application::tickCount();
    shown.erase(std::remove_if(shown.begin(), shown.end(), [now](const Shown& m){ return m.until<=now; }), shown.end());
    for(auto& m:shown)
      writeStr(w, m.text);
    } else {
    for(auto& m:messages)
      writeStr(w, m);
    }
  w.EndArray();
  w.EndObject();
  c.text(std::string_view(buf.GetString(), buf.GetSize()));
  }

void McpGameTools::getPlayer(McpServer::Call& c) {
  auto world = Gothic::inst().world();
  auto pl    = Gothic::inst().player();
  if(world==nullptr || pl==nullptr)
    return c.error("no player: game is not running");

  const bool sight = sightOnly();
  const bool map   = knowsMap();

  rapidjson::StringBuffer buf;
  JsonWriter              w(buf);
  w.StartObject();
  if(!sight) {
    writeNpcBase(w, *world, *pl);
    } else {
    // the character screen: no coordinates or compass without a map
    w.Key("name");      writeStr(w, pl->displayName());
    if(map) {
      w.Key("position"); writeVec(w, pl->position());
      w.Key("rotation"); w.Int(int(std::lround(std::remainder(pl->rotation(), 360.f))));
      }
    w.Key("hp");        w.Int(pl->attribute(ATR_HITPOINTS));
    w.Key("hpMax");     w.Int(pl->attribute(ATR_HITPOINTSMAX));
    w.Key("level");     w.Int(pl->level());
    w.Key("weapon");    writeStr(w, weaponStateName(pl->weaponState()));
    w.Key("bodyState"); writeStr(w, bodyStateNames[uint32_t(pl->bodyState()) & 0x1F]);
    w.Key("dead");      w.Bool(pl->isDead());
    w.Key("unconscious"); w.Bool(pl->isUnconscious());
    }
  w.Key("mana");      w.Int(pl->attribute(ATR_MANA));
  w.Key("manaMax");   w.Int(pl->attribute(ATR_MANAMAX));
  w.Key("strength");  w.Int(pl->attribute(ATR_STRENGTH));
  w.Key("dexterity"); w.Int(pl->attribute(ATR_DEXTERITY));
  if(auto h = pl->handlePtr()) {
    w.Key("exp");     w.Int(h->exp);
    w.Key("expNext"); w.Int(h->exp_next);
    w.Key("lp");      w.Int(h->lp);
    }
  w.Key("gold"); w.Uint64(pl->inventory().goldCount());
  if(!sight) {
    w.Key("world"); writeStr(w, world->name());
    }
  if(sight) {
    w.Key("hasMap"); w.Bool(map);
    }
  if(auto wp = map ? world->findWayPoint(pl->position()) : nullptr) {
    w.Key("nearestWaypoint"); writeStr(w, wp->name);
    w.Key("nearestWaypointDistance"); w.Int(int(std::lround((wp->position()-pl->position()).length())));
    }
  if(auto mob = pl->interactive()) {
    w.Key("interactive"); writeStr(w, mob->displayName());
    }
  if(auto fc = owner.player.focus()) {
    w.Key("focus");
    w.StartObject();
    w.Key("name"); writeStr(w, fc.displayName());
    if(fc.npc!=nullptr) {
      w.Key("type"); w.String("npc");
      w.Key("id");   w.Uint(world->npcId(fc.npc));
      }
    else if(fc.item!=nullptr) {
      w.Key("type");     w.String("item");
      w.Key("id");       w.Uint(world->itmId(&fc.item->handle()));
      w.Key("instance"); writeStr(w, symbolName(*world, fc.item->clsId()));
      }
    else if(fc.interactive!=nullptr) {
      w.Key("type"); w.String("interactive");
      w.Key("id");   w.Uint(world->mobsiId(fc.interactive));
      }
    w.EndObject();
    }
  w.EndObject();
  c.text(std::string_view(buf.GetString(), buf.GetSize()));
  }

void McpGameTools::listNpcs(McpServer::Call& c) {
  auto world = Gothic::inst().world();
  auto pl    = Gothic::inst().player();
  if(world==nullptr || pl==nullptr)
    return c.error("no world: game is not running");

  const bool   sight  = sightOnly();
  const float  radius = float(c.num("radius", 3000));
  const auto   filter = c.str("name");
  const size_t limit  = size_t(std::max(1.0, c.num("limit", 30)));
  const Vec3   at     = pl->position();

  std::vector<std::pair<float,uint32_t>> found;
  for(uint32_t i=0; i<world->npcCount(); ++i) {
    auto npc = world->npcById(i);
    if(npc==nullptr || npc==pl)
      continue;
    const float dist = (npc->position()-at).length();
    if(dist>radius)
      continue;
    if(sight && !canSee(*pl, *npc))
      continue;
    if(!filter.empty() && !icontains(npc->displayName(), filter) &&
       !icontains(symbolName(*world, npc->instanceSymbol()), filter))
      continue;
    found.emplace_back(dist, i);
    }
  std::sort(found.begin(), found.end());
  if(found.size()>limit)
    found.resize(limit);

  rapidjson::StringBuffer buf;
  JsonWriter              w(buf);
  w.StartArray();
  for(auto& [dist, id]:found) {
    auto npc = world->npcById(id);
    w.StartObject();
    w.Key("id");       w.Uint(id);
    w.Key("distance"); w.Int(int(std::lround(dist)));
    if(sight)
      writeNpcSeen(w, *pl, *npc, owner.player.focus().npc==npc); else
      writeNpcBase(w, *world, *npc);
    w.EndObject();
    }
  w.EndArray();
  c.text(std::string_view(buf.GetString(), buf.GetSize()));
  }

Npc* McpGameTools::npcArg(McpServer::Call& c, std::string_view name) {
  auto world = Gothic::inst().world();
  if(world==nullptr)
    return nullptr;
  auto v = c.arg(name);
  if(v==nullptr)
    return Gothic::inst().player();
  if(!v->IsUint() || v->GetUint()>=world->npcCount())
    return nullptr;
  auto npc = world->npcById(v->GetUint());
  auto pl  = Gothic::inst().player();
  if(npc!=nullptr && pl!=nullptr && sightOnly() && !canSee(*pl, *npc))
    throw McpServer::Refusal("the player can't see that NPC from here (tool set " +
                             std::string(McpServer::tierName(server.tier())) + ": only what is on screen)");
  return npc;
  }

void McpGameTools::getInventory(McpServer::Call& c) {
  auto world = Gothic::inst().world();
  if(sightOnly() && c.arg("npc")!=nullptr)
    return c.error("with the tool set " + std::string(McpServer::tierName(server.tier())) +
                   " only the player's inventory is shown; others are seen when looting or trading");
  auto npc   = npcArg(c, "npc");
  if(world==nullptr || npc==nullptr)
    return c.error("no such NPC, or game is not running");

  rapidjson::StringBuffer buf;
  JsonWriter              w(buf);
  w.StartObject();
  w.Key("owner"); writeStr(w, npc->displayName());
  w.Key("items");
  w.StartArray();
  for(auto it = npc->inventory().iterator(Inventory::T_Inventory); it.isValid(); ++it) {
    w.StartObject();
    w.Key("instance"); writeStr(w, symbolName(*world, it->clsId()));
    w.Key("name");     writeStr(w, it->displayName());
    w.Key("count");    w.Uint64(it.count());
    if(it.isEquipped()) {
      w.Key("equipped"); w.Bool(true);
      }
    w.EndObject();
    }
  w.EndArray();
  w.EndObject();
  c.text(std::string_view(buf.GetString(), buf.GetSize()));
  }

void McpGameTools::screenshot(McpServer::Call& c) {
  if(shotCall!=nullptr)
    return c.error("another screenshot is in progress");
  shotCall  = &c;
  shotDone  = false;
  shotWidth = uint32_t(std::clamp(c.num("max_width", 1024), 64.0, 8192.0));
  shotPng   = c.str("format")=="png";
  c.pending = [this](McpServer::Call& c) {
    if(shotDone) {
      shotCall = nullptr;
      return true;
      }
    if(Application::tickCount()-c.startTime>ScreenshotTimeout) {
      shotCall = nullptr;
      c.error("no frame was rendered (is the window minimized?)");
      return true;
      }
    return false;
    };
  }

void McpGameTools::onFrameSubmitted() {
  if(shotCall==nullptr || shotDone)
    return;

  auto sw = uint32_t(owner.swapchain.w());
  auto sh = uint32_t(owner.swapchain.h());
  if(sw==0 || sh==0)
    return;

  try {
    captureFrame(sw, sh);
    }
  catch(const std::exception& e) {
    shotCall->error(std::string("screenshot failed: ") + e.what());
    }
  shotDone = true;
  }

void McpGameTools::captureFrame(uint32_t sw, uint32_t sh) {
  auto& device = owner.device;
  // the frame we just submitted uses the same per-frame resources
  owner.fence[owner.cmdId].wait();

  auto img = device.attachment(TextureFormat::RGBA8, sw, sh);
  {
    CommandBuffer cmd;
    {
    auto enc = cmd.startEncoding(device);
    owner.renderer.draw(img, enc, owner.cmdId, owner.uiMesh[owner.cmdId], owner.numMesh[owner.cmdId],
                        owner.inventory, owner.video);
    }
    device.submit(cmd).wait();
  }
  auto src = device.readPixels(textureCast<const Texture2d&>(img));

  // box-filter downscale; also forces opaque alpha
  const uint32_t dw = std::min(shotWidth, sw);
  const uint32_t dh = std::max(1u, uint32_t(uint64_t(sh)*dw/sw));
  Pixmap         dst(dw, dh, TextureFormat::RGBA8);
  auto           s  = reinterpret_cast<const uint8_t*>(src.data());
  auto           d  = reinterpret_cast<uint8_t*>(dst.data());
  for(uint32_t y=0; y<dh; ++y) {
    const uint32_t y0 = y*sh/dh, y1 = std::max(y0+1, (y+1)*sh/dh);
    for(uint32_t x=0; x<dw; ++x) {
      const uint32_t x0 = x*sw/dw, x1 = std::max(x0+1, (x+1)*sw/dw);
      uint32_t sum[3] = {};
      for(uint32_t yy=y0; yy<y1; ++yy)
        for(uint32_t xx=x0; xx<x1; ++xx) {
          auto p = s + (size_t(yy)*sw + xx)*4;
          sum[0] += p[0];
          sum[1] += p[1];
          sum[2] += p[2];
          }
      const uint32_t n = (y1-y0)*(x1-x0);
      auto           o = d + (size_t(y)*dw + x)*4;
      o[0] = uint8_t(sum[0]/n);
      o[1] = uint8_t(sum[1]/n);
      o[2] = uint8_t(sum[2]/n);
      o[3] = 255;
      }
    }

  std::vector<uint8_t> data;
  MemWriter            wr(data);
  dst.save(wr, shotPng ? "png" : "jpg");
  shotCall->image(data, shotPng ? "image/png" : "image/jpeg");
  }

void McpGameTools::console(McpServer::Call& c) {
  const auto cmd = c.str("command");
  if(cmd.empty())
    return c.error("missing command");
  marvinOut.clear();
  const bool ok = marvin.exec(cmd);
  if(!ok)
    return c.error(marvinOut.empty() ? std::string("unknown or invalid command") : gameText(marvinOut));
  c.text(marvinOut.empty() ? std::string("ok") : gameText(marvinOut));
  }

void McpGameTools::onMarvinPrint(std::string_view s) {
  if(!marvinOut.empty())
    marvinOut += '\n';
  marvinOut += s;
  }

void McpGameTools::onPrint(std::string_view s) {
  messageSeq++;
  messages.emplace_back(s);
  if(messages.size()>MaxMessages)
    messages.pop_front();

  // DialogMenu keeps the last 3 Print lines and scrolls one out every 1.5 s
  if(s.empty())
    return;
  size_t prints = 0;
  for(auto i=shown.rbegin(); i!=shown.rend();) {
    if(i->x<0 && ++prints>=3) {
      i = decltype(i)(shown.erase(std::next(i).base()));
      continue;
      }
    ++i;
    }
  shown.push_back(Shown{std::string(s), Application::tickCount()+4500});
  }

void McpGameTools::onPrintScreen(std::string_view s, int x, int y, int time, const GthFont&) {
  messageSeq++;
  messages.emplace_back(s);
  if(messages.size()>MaxMessages)
    messages.pop_front();

  // DialogMenu replaces a PrintScreen at the same position and shows it for 'time' seconds
  if(x>=0 && y>=0)
    shown.erase(std::remove_if(shown.begin(), shown.end(), [&](const Shown& m){ return m.x==x && m.y==y; }), shown.end());
  shown.push_back(Shown{std::string(s), Application::tickCount()+uint64_t(std::max(time, 0))*1000, std::max(x, 0), std::max(y, 0)});
  }

std::string McpGameTools::keyName(const Key& k) {
  if(k.button==Event::ButtonLeft)  return "MouseLeft";
  if(k.button==Event::ButtonRight) return "MouseRight";
  if(k.button==Event::ButtonMid)   return "MouseMiddle";
  if(k.button!=Event::ButtonNone)  return "MouseButton" + std::to_string(int(k.button));
  if(Event::K_A<=k.key && k.key<=Event::K_Z)
    return std::string(1, char('A'+(k.key-Event::K_A)));
  if(Event::K_0<=k.key && k.key<=Event::K_9)
    return std::string(1, char('0'+(k.key-Event::K_0)));
  if(Event::K_F1<=k.key && k.key<=Event::K_F24)
    return "F" + std::to_string(1+k.key-Event::K_F1);
  for(auto& n:keyNames)
    if(n.key==k.key)
      return n.name;
  return "Key" + std::to_string(int(k.key));
  }

bool McpGameTools::parseKey(std::string_view name, Key& k) const {
  bool physical = false;
  if(name.substr(0, 4)=="key:") {
    name.remove_prefix(4);
    physical = true;
    }

  if(!physical) {
    for(auto& a:gameActions) {
      if(!iequals(name, a.name))
        continue;
      for(uint8_t i=Event::K_NoKey+1; i<Event::K_Last; ++i) {
        // keys without a Gothic key code match any unbound action slot
        if(KeyCodec::keyToCode(Event::KeyType(i))==0)
          continue;
        if(owner.keycodec.tr(KeyEvent(Event::KeyType(i)))==a.action) {
          k.key = Event::KeyType(i);
          return true;
          }
        }
      for(uint8_t i=Event::ButtonLeft; i<Event::ButtonLast; ++i) {
        if(KeyCodec::keyToCode(Event::MouseButton(i))==0)
          continue;
        if(owner.keycodec.tr(MouseEvent(0, 0, Event::MouseButton(i)))==a.action) {
          k.button = Event::MouseButton(i);
          return true;
          }
        }
      return false;
      }
    }

  if(iequals(name, "MouseLeft"))   { k.button = Event::ButtonLeft;  return true; }
  if(iequals(name, "MouseRight"))  { k.button = Event::ButtonRight; return true; }
  if(iequals(name, "MouseMiddle")) { k.button = Event::ButtonMid;   return true; }
  for(auto& n:keyNames) {
    if(iequals(name, n.name)) {
      k.key = n.key;
      return true;
      }
    }
  if(name.size()==1 && std::isalpha(uint8_t(name[0]))) {
    k.key = Event::KeyType(Event::K_A + (std::toupper(uint8_t(name[0]))-'A'));
    return true;
    }
  if(name.size()==1 && std::isdigit(uint8_t(name[0]))) {
    k.key = Event::KeyType(Event::K_0 + (name[0]-'0'));
    return true;
    }
  if(name.size()>=2 && (name[0]=='F' || name[0]=='f')) {
    const int n = std::atoi(std::string(name.substr(1)).c_str());
    if(1<=n && n<=12) {
      k.key = Event::KeyType(Event::K_F1 + n - 1);
      return true;
      }
    }
  return false;
  }

namespace {
// Tempest's input dispatch is protected; it is what the OS window feeds real input into.
// Going through it (instead of calling MainWindow's handlers) delivers keys to overlays and
// the focused widget first, e.g. the save-name dialog, exactly like a physical key press.
struct InputDispatch : Tempest::SystemApi {
  static void keyDown  (Tempest::Window& w, KeyEvent& e, uint32_t code) { SystemApi::dispatchKeyDown(w, e, code); }
  static void keyUp    (Tempest::Window& w, KeyEvent& e, uint32_t code) { SystemApi::dispatchKeyUp  (w, e, code); }
  static void mouseDown(Tempest::Window& w, MouseEvent& e)              { SystemApi::dispatchMouseDown(w, e); }
  static void mouseUp  (Tempest::Window& w, MouseEvent& e)              { SystemApi::dispatchMouseUp  (w, e); }
  };
}

void McpGameTools::keyEvent(const Key& k, bool down) {
  if(k.button!=Event::ButtonNone) {
    MouseEvent e(owner.w()/2, owner.h()/2, k.button, Event::M_NoModifier, 0, 0, down ? Event::MouseDown : Event::MouseUp);
    if(down)
      InputDispatch::mouseDown(owner, e); else
      InputDispatch::mouseUp(owner, e);
    return;
    }
  // a scan code of our own per key, apart from real ones: the dispatcher pairs key up with key down by it
  const uint32_t scancode = 0x10000u + uint32_t(k.key);
  // the character a keyboard sends with the key: text fields (the save name) read it
  uint32_t ch = 0;
  if(Event::K_A<=k.key && k.key<=Event::K_Z)
    ch = uint32_t('a' + (k.key-Event::K_A));
  else if(Event::K_0<=k.key && k.key<=Event::K_9)
    ch = uint32_t('0' + (k.key-Event::K_0));
  else if(k.key==Event::K_Space)
    ch = ' ';
  KeyEvent e(k.key, ch, Event::M_NoModifier, down ? Event::KeyDown : Event::KeyUp);
  if(down)
    InputDispatch::keyDown(owner, e, scancode); else
    InputDispatch::keyUp(owner, e, scancode);
  }

void McpGameTools::pressKeys(McpServer::Call& c) {
  auto keys = c.arg("keys");
  if(keys==nullptr || !keys->IsArray() || keys->Empty())
    return c.error("'keys' must be a non-empty array of key names");

  std::vector<Key> parsed;
  std::string      names = "pressed:";
  for(auto& v:keys->GetArray()) {
    Key k;
    if(!v.IsString() || !parseKey(std::string_view(v.GetString(), v.GetStringLength()), k))
      return c.error(std::string("unknown or unbound key: ") + (v.IsString() ? v.GetString() : "?"));
    parsed.push_back(k);
    const auto key = keyName(k);
    names += ' ';
    names += v.GetString();
    if(!iequals(key, v.GetString()))
      names += " (" + key + ")";
    }

  const uint64_t hold = uint64_t(std::clamp(c.num("hold_ms", 100), 0.0, 30000.0));
  for(auto& k:parsed)
    keyEvent(k, true);

  c.pending = [this, parsed, hold, names](McpServer::Call& c) {
    if(Application::tickCount()-c.startTime<hold)
      return false;
    for(auto i=parsed.rbegin(); i!=parsed.rend(); ++i)
      keyEvent(*i, false);
    c.text(names);
    return true;
    };
  }

void McpGameTools::turn(McpServer::Call& c) {
  auto world = Gothic::inst().world();
  auto pl    = Gothic::inst().player();
  if(world==nullptr || pl==nullptr)
    return c.error("no player: game is not running");

  if(auto v = c.arg("degrees"); v!=nullptr && v->IsNumber()) {
    pl->setDirection(pl->rotation() + float(v->GetDouble()));
    }
  else if(auto a = c.arg("angle"); a!=nullptr && a->IsNumber()) {
    needMap("an absolute angle");
    pl->setDirection(float(a->GetDouble()));
    }
  else if(c.arg("npc")!=nullptr) {
    auto npc = npcArg(c, "npc");
    if(npc==nullptr)
      return c.error("no such NPC");
    pl->setDirection(npc->position()-pl->position());
    }
  else if(c.arg("x")!=nullptr && c.arg("z")!=nullptr) {
    needMap("turning to coordinates");
    const Vec3 to(float(c.num("x", 0)), 0, float(c.num("z", 0)));
    pl->setDirection(to-pl->position());
    }
  else {
    return c.error("give 'degrees', 'angle', 'npc', or 'x' and 'z'");
    }
  const float r = std::remainder(pl->rotation(), 360.f);
  pl->setDirection(r);
  if(knowsMap())
    c.text(string_frm("rotation: ", int(std::lround(r)))); else
    c.text("turned");
  }

void McpGameTools::mouseMove(McpServer::Call& c) {
  if(Gothic::inst().settingsGetI("GAME","enableMouse")==0)
    return c.error("mouse control is off in the game settings (GAME.enableMouse)");
  const double dx = c.num("dx", 0);
  const double dy = c.num("dy", 0);
  if(dx==0 && dy==0)
    return c.error("give 'dx' and/or 'dy'");
  const uint64_t ms = uint64_t(std::clamp(c.num("ms", 200), 0.0, 5000.0));

  // fed into MainWindow::dMouse a share per frame, as mouse events would be; tickMouse applies it
  struct State { double dx, dy; int sentX = 0, sentY = 0; };
  auto st = std::make_shared<State>(State{dx, dy});
  c.pending = [this, st, ms](McpServer::Call& c) {
    // the same conditions under which MainWindow::tickMouse drops mouse movement
    auto camera = Gothic::inst().camera();
    if(owner.dialogs.hasContent() || Gothic::inst().isPause() || camera==nullptr || camera->isCutscene()) {
      c.error("the game ignores the mouse right now (menu, dialog, chapter screen or cutscene)");
      return true;
      }
    const uint64_t t    = Application::tickCount()-c.startTime;
    const double   k    = ms==0 ? 1.0 : std::min(1.0, double(t)/double(ms));
    const int      wantX = int(std::lround(st->dx*k));
    const int      wantY = int(std::lround(st->dy*k));
    owner.dMouse += Point(wantX-st->sentX, wantY-st->sentY);
    st->sentX = wantX;
    st->sentY = wantY;
    if(k<1.0)
      return false;
    c.text(string_frm("moved ", st->sentX, ", ", st->sentY));
    return true;
    };
  }

void McpGameTools::newGame(McpServer::Call& c) {
  auto& g     = Gothic::inst();
  auto  world = std::string(c.str("world", g.defaultWorld()));
  g.onStartGame(world);
  owner.rootMenu.closeAll();
  c.text("starting new game in " + world + "; use wait with until='in_game'");
  }

void McpGameTools::loadGame(McpServer::Call& c) {
  const int  slot  = int(c.num("slot", -1));
  if(slot<0 || slot>20)
    return c.error("slot must be 0..20");
  string_frm fname("save_slot_", slot, ".sav");
  if(!FileUtil::exists(TextCodec::toUtf16(fname.c_str())))
    return c.error(std::string("save file not found: ") + fname.c_str());
  Gothic::inst().load(fname);
  owner.rootMenu.closeAll();
  c.text(std::string("loading ") + fname.c_str() + "; use wait with until='in_game'");
  }

void McpGameTools::saveGame(McpServer::Call& c) {
  const int slot = int(c.num("slot", -1));
  if(slot<0 || slot>20)
    return c.error("slot must be 0..20");
  if(!Gothic::inst().isInGame())
    return c.error("game is not running");
  string_frm fname("save_slot_", slot, ".sav");
  Gothic::inst().save(fname, c.str("name", "MCP"));
  c.text(std::string("saving ") + fname.c_str() + "; use wait with until='idle'");
  }

void McpGameTools::wait(McpServer::Call& c) {
  const auto until = std::string(c.str("until"));
  if(!until.empty() && until!="in_game" && until!="idle")
    return c.error("'until' must be 'in_game' or 'idle'");
  const uint64_t ms = uint64_t(std::clamp(c.num("ms", until.empty() ? 1000 : 60000), 0.0, 120000.0));

  c.pending = [this, until, ms](McpServer::Call& c) {
    auto&      g    = Gothic::inst();
    const bool idle = g.checkLoading()==Gothic::LoadState::Idle;
    if(until=="idle" && idle) {
      c.text("idle");
      return true;
      }
    if(until=="in_game" && idle && g.world()!=nullptr && !owner.video.isActive()) {
      c.text("in game");
      return true;
      }
    if(Application::tickCount()-c.startTime<ms)
      return false;
    if(until.empty())
      c.text("ok");
    else if(owner.video.isActive())
      c.text("timed out waiting for " + until + ": a video is playing, press Escape to skip it");
    else
      c.text("timed out waiting for " + until);
    return true;
    };
  }

// collects waypoints through the nearest-point search: a filter that rejects every point sees all of them
static void forEachWayPoint(World& world, const std::function<void(const WayPoint&)>& f) {
  world.findWayPoint(Vec3(), [&f](const WayPoint& wp) {
    f(wp);
    return false;
    });
  }

static float dist2d(const Vec3& a, const Vec3& b) {
  return std::hypot(a.x-b.x, a.z-b.z);
  }

void McpGameTools::findWaypoints(McpServer::Call& c) {
  auto world = Gothic::inst().world();
  auto pl    = Gothic::inst().player();
  if(world==nullptr || pl==nullptr)
    return c.error("no world: game is not running");
  needMap("find_waypoints");

  const auto   filter  = c.str("name");
  const bool   hasPos  = c.arg("x")!=nullptr && c.arg("z")!=nullptr;
  const bool   is3d    = !hasPos || c.arg("y")!=nullptr;
  const Vec3   at      = hasPos ? Vec3(float(c.num("x", 0)), float(c.num("y", 0)), float(c.num("z", 0))) : pl->position();
  const float  radius  = (filter.empty() || hasPos || c.arg("radius")!=nullptr) ? float(c.num("radius", 5000)) : 1e9f;
  const size_t limit   = size_t(std::max(1.0, c.num("limit", 30)));

  std::vector<std::pair<float,const WayPoint*>> found;
  forEachWayPoint(*world, [&](const WayPoint& wp) {
    const float d = is3d ? (wp.position()-at).length() : dist2d(wp.position(), at);
    if(d>radius)
      return;
    if(!filter.empty() && !icontains(wp.name, filter))
      return;
    found.emplace_back(d, &wp);
    });
  std::sort(found.begin(), found.end(), [](auto& a, auto& b){ return a.first<b.first; });
  if(found.size()>limit)
    found.resize(limit);

  rapidjson::StringBuffer buf;
  JsonWriter              w(buf);
  w.StartArray();
  for(auto& [d, wp]:found) {
    w.StartObject();
    w.Key("name");     writeStr(w, wp->name);
    w.Key("position"); writeVec(w, wp->position());
    w.Key("distance"); w.Int(int(std::lround(d)));
    w.EndObject();
    }
  w.EndArray();
  c.text(std::string_view(buf.GetString(), buf.GetSize()));
  }

auto McpGameTools::targetWaypoint(McpServer::Call& c, std::string& err) -> const WayPoint* {
  auto world = Gothic::inst().world();
  if(auto name = c.str("waypoint"); !name.empty()) {
    needMap("a waypoint name");
    auto wp = world->findPoint(name);
    if(wp==nullptr)
      err = "no such waypoint: " + std::string(name);
    return wp;
    }
  if(c.arg("npc")!=nullptr) {
    auto npc = npcArg(c, "npc");
    if(npc==nullptr) {
      err = "no such NPC";
      return nullptr;
      }
    return world->findWayPoint(npc->position());
    }
  if(c.arg("item")!=nullptr) {
    auto it = itemArg(c);
    if(it==nullptr) {
      err = "no such item";
      return nullptr;
      }
    return world->findWayPoint(it->position());
    }
  if(c.arg("mob")!=nullptr) {
    auto mob = mobArg(c);
    if(mob==nullptr) {
      err = "no such object";
      return nullptr;
      }
    return world->findWayPoint(mob->position());
    }
  if(c.arg("x")!=nullptr && c.arg("z")!=nullptr)
    needMap("a target given by coordinates");
  if(c.arg("x")!=nullptr && c.arg("y")!=nullptr && c.arg("z")!=nullptr)
    return world->findWayPoint(Vec3(float(c.num("x", 0)), float(c.num("y", 0)), float(c.num("z", 0))));
  if(c.arg("x")!=nullptr && c.arg("z")!=nullptr) {
    const Vec3      at(float(c.num("x", 0)), 0, float(c.num("z", 0)));
    const WayPoint* ret  = nullptr;
    float           best = 0;
    forEachWayPoint(*world, [&](const WayPoint& wp) {
      const float d = dist2d(wp.position(), at);
      if(ret==nullptr || d<best) {
        ret  = &wp;
        best = d;
        }
      });
    return ret;
    }
  err = "give 'waypoint', 'npc', 'item', or 'x' and 'z'";
  return nullptr;
  }

void McpGameTools::pathTo(McpServer::Call& c) {
  auto world = Gothic::inst().world();
  auto pl    = Gothic::inst().player();
  if(world==nullptr || pl==nullptr)
    return c.error("no world: game is not running");
  needMap("path_to");

  std::string err;
  auto        end = targetWaypoint(c, err);
  if(end==nullptr)
    return c.error(err);

  auto path = world->wayTo(*pl, *end);
  Vec3 prev = pl->position();
  int  len  = 0;

  rapidjson::StringBuffer buf;
  JsonWriter              w(buf);
  w.StartObject();
  w.Key("target"); writeStr(w, end->name);
  w.Key("waypoints");
  w.StartArray();
  while(auto wp = path.pop()) {
    len += int(std::lround((wp->position()-prev).length()));
    prev = wp->position();
    w.StartObject();
    w.Key("name");     writeStr(w, wp->name);
    w.Key("position"); writeVec(w, wp->position());
    w.EndObject();
    }
  w.EndArray();
  w.Key("length"); w.Int(len);
  w.EndObject();
  c.text(std::string_view(buf.GetString(), buf.GetSize()));
  }

// the player has left any chest, bench or bed and the stand-up animation is over
static bool isFree(const Npc& pl) {
  return pl.interactive()==nullptr && pl.isStanding();
  }

// game time a tool waits for the player to leave an object (chest closing, stand-up animation)
static constexpr uint64_t LeaveTimeout = 5000;

static std::string leaveError(const Npc& pl) {
  if(pl.interactive()!=nullptr)
    return "the player can't leave the current interaction (still at " + gameText(pl.interactive()->displayName()) + ")";
  return "the player left the object but isn't standing yet";
  }

void McpGameTools::walkTo(McpServer::Call& c) {
  auto world = Gothic::inst().world();
  auto pl    = Gothic::inst().player();
  if(world==nullptr || pl==nullptr)
    return c.error("no world: game is not running");

  Npc* npc = nullptr;
  if(c.arg("npc")!=nullptr && (npc = npcArg(c, "npc"))==nullptr)
    return c.error("no such NPC");
  Item* item = nullptr;
  if(npc==nullptr && c.arg("item")!=nullptr && (item = itemArg(c))==nullptr)
    return c.error("no such item");
  Interactive* mob = nullptr;
  if(npc==nullptr && item==nullptr && c.arg("mob")!=nullptr && (mob = mobArg(c))==nullptr)
    return c.error("no such object");

  std::string err;
  auto        wp = npc==nullptr ? targetWaypoint(c, err) : nullptr;
  if(npc==nullptr && wp==nullptr)
    return c.error(err);
  // still at a chest, bench or bed (also right after closing a chest, or after loading a save made there):
  // leave it like the player does and let the stand-up animation finish before walking
  const bool leaving = pl->interactive()!=nullptr;
  pl->setInteraction(nullptr);

  auto start = [world, npc, wp, item](Npc& pl) {
    pl.clearAiQueue();
    if(npc!=nullptr) {
      // aiGoToNpc walks straight at the NPC; follow the waynet to the NPC's nearest waypoint first
      if(auto near = world->findWayPoint(npc->position()))
        pl.aiPush(AiQueue::aiGoToPoint(*near));
      pl.aiPush(AiQueue::aiGoToNpc(npc));
      } else {
      pl.aiPush(AiQueue::aiGoToPoint(*wp));
      if(item!=nullptr)
        pl.aiPush(AiQueue::aiGotoItem(*item));
      }
    };
  if(!leaving)
    start(*pl);

  struct State {
    bool     leaving  = false;
    std::function<void(Npc&)> start;
    uint64_t timeout  = 0;
    int32_t  hp       = 0;
    Vec3     lastPos;
    uint64_t lastMove = 0;
    Vec3     itemPos;
    bool     toItem   = false;
    Vec3     targetPos;
    bool     toMob    = false;
    bool     approach = false;
    uint64_t approachStart = 0;
    Key      forward;
    };
  auto st = std::make_shared<State>();
  st->leaving  = leaving;
  st->start    = start;
  st->timeout  = uint64_t(std::clamp(c.num("timeout_ms", 120000), 1000.0, 600000.0));
  st->hp       = pl->attribute(ATR_HITPOINTS);
  st->lastPos  = pl->position();
  st->lastMove = Application::tickCount();
  st->toItem   = item!=nullptr;
  if(item!=nullptr)
    st->itemPos = item->position();
  st->targetPos = npc!=nullptr ? npc->position() : item!=nullptr ? item->position() :
                  mob!=nullptr ? mob->position() : wp->position();
  st->toMob     = mob!=nullptr && parseKey("Forward", st->forward);
  const std::string target = npc!=nullptr  ? std::string(npc->displayName()) :
                             item!=nullptr ? std::string(item->displayName()) :
                             mob!=nullptr  ? std::string(mob->displayName()) : wp->name;

  c.pending = [this, st, target](McpServer::Call& c) {
    auto world = Gothic::inst().world();
    auto pl    = Gothic::inst().player();
    if(world==nullptr || pl==nullptr) {
      c.error("world was unloaded");
      return true;
      }
    const uint64_t now = Application::tickCount();
    if(st->leaving) {
      if(!isFree(*pl)) {
        pl->setInteraction(nullptr);
        if(now-c.startTime<LeaveTimeout)
          return false;
        c.error(leaveError(*pl));
        return true;
        }
      st->leaving  = false;
      st->lastPos  = pl->position();
      st->lastMove = now;
      st->start(*pl);
      }
    auto finish = [&](std::string_view why, bool stop) {
      if(st->approach)
        keyEvent(st->forward, false);
      if(stop)
        pl->clearAiQueue();
      auto p = pl->position();
      if(knowsMap()) {
        string_frm msg(why, " (target ", target, ", position ", int(p.x), " ", int(p.y), " ", int(p.z), ")");
        c.text(gameText(msg));
        } else {
        string_frm msg(why, " (target ", target, ")");
        c.text(gameText(msg));
        }
      return true;
      };

    // go-to-item may keep the player shuffling on the spot after reaching it
    if(st->toItem && dist2d(st->itemPos, pl->position())<100.f && std::abs(st->itemPos.y-pl->position().y)<250.f)
      return finish("arrived", true);
    if(pl->isAiQueueEmpty()) {
      // the waynet ends at the nearest waypoint: walk the rest straight at the object, like the player
      const float left = dist2d(st->targetPos, pl->position());
      if(st->toMob && left>180.f && !st->approach && !owner.dialogs.isActive()) {
        st->approach      = true;
        st->approachStart = now;
        keyEvent(st->forward, true);
        }
      if(st->approach && left>180.f && now-st->approachStart<6000) {
        pl->setDirection(st->targetPos-pl->position());
        } else {
        return finish(string_frm("arrived, ", int((st->targetPos-pl->position()).length()), " cm from the target"), false);
        }
      }
    if(owner.dialogs.isActive())
      return finish("interrupted: dialog started", true);
    if(pl->attribute(ATR_HITPOINTS)<st->hp)
      return finish(string_frm("interrupted: took damage, hp ", st->hp, " -> ", pl->attribute(ATR_HITPOINTS)), true);
    if(pl->isDead() || pl->isUnconscious())
      return finish("interrupted: player is down", true);
    if((pl->position()-st->lastPos).length()>50.f) {
      st->lastPos  = pl->position();
      st->lastMove = now;
      }
    if(now-st->lastMove>5000) {
      const int left = int((st->targetPos-pl->position()).length());
      return finish(string_frm("interrupted: stuck, no progress for 5 s, ", left, " cm from the target",
                               left>300 ? "; probably unreachable this way" : ""), true);
      }
    if(now-c.startTime>st->timeout)
      return finish("timed out", true);
    return false;
    };
  }

void McpGameTools::listItems(McpServer::Call& c) {
  auto world = Gothic::inst().world();
  auto pl    = Gothic::inst().player();
  if(world==nullptr || pl==nullptr)
    return c.error("no world: game is not running");

  const float  radius = float(c.num("radius", 2000));
  const auto   filter = c.str("name");
  const size_t limit  = size_t(std::max(1.0, c.num("limit", 30)));
  const Vec3   at     = pl->position();

  const bool sight = sightOnly();
  std::vector<std::pair<float,Item*>> found;
  world->detectItem(at, radius, [&](Item& it) {
    if(!filter.empty() && !icontains(it.displayName(), filter) && !icontains(symbolName(*world, it.clsId()), filter))
      return;
    if(sight && !canSee(*pl, it))
      return;
    found.emplace_back((it.position()-at).length(), &it);
    });
  std::sort(found.begin(), found.end(), [](auto& a, auto& b){ return a.first<b.first; });
  if(found.size()>limit)
    found.resize(limit);

  rapidjson::StringBuffer buf;
  JsonWriter              w(buf);
  w.StartArray();
  for(auto& [d, it]:found) {
    w.StartObject();
    w.Key("id");       w.Uint(world->itmId(&it->handle()));
    w.Key("instance"); writeStr(w, symbolName(*world, it->clsId()));
    w.Key("name");     writeStr(w, it->displayName());
    w.Key("count");    w.Uint64(it->count());
    if(sight) {
      w.Key("bearing"); w.Int(bearing(*pl, it->position()));
      } else {
      w.Key("position"); writeVec(w, it->position());
      }
    w.Key("distance"); w.Int(int(std::lround(d)));
    w.EndObject();
    }
  w.EndArray();
  c.text(std::string_view(buf.GetString(), buf.GetSize()));
  }

Item* McpGameTools::itemArg(McpServer::Call& c) {
  auto world = Gothic::inst().world();
  auto v     = c.arg("item");
  if(world==nullptr || v==nullptr || !v->IsUint())
    return nullptr;
  auto it = world->itmById(v->GetUint());
  auto pl = Gothic::inst().player();
  if(it!=nullptr && pl!=nullptr && sightOnly() && !canSee(*pl, *it))
    throw McpServer::Refusal("the player can't see that item from here (tool set " +
                             std::string(McpServer::tierName(server.tier())) + ": only what is on screen)");
  return it;
  }

void McpGameTools::takeItem(McpServer::Call& c) {
  auto world = Gothic::inst().world();
  auto pl    = Gothic::inst().player();
  if(world==nullptr || pl==nullptr)
    return c.error("no world: game is not running");

  Item* it = nullptr;
  if(auto inst = c.str("instance"); !inst.empty() && c.arg("item")==nullptr) {
    // nearest item of that instance in reach: ids shift after every pickup
    float best = 300.f;
    world->detectItem(pl->position(), best, [&](Item& i) {
      const float d = (i.position()-pl->position()).length();
      if(d<=best && iequals(symbolName(*world, i.clsId()), inst) && pl->canSeeItem(i, true) &&
         (!sightOnly() || canSee(*pl, i))) {
        it   = &i;
        best = d;
        }
      });
    if(it==nullptr)
      return c.error("no visible " + std::string(inst) + " within 300 cm");
    } else {
    it = itemArg(c);
    if(it==nullptr)
      return c.error("no such item; give 'item' (id from list_items) or 'instance'");
    const float d = (it->position()-pl->position()).length();
    if(d>300.f)
      return c.error(string_frm("item is ", int(d), " cm away; walk_to it with 'item' first (within 300 cm)"));
    if(!pl->canSeeItem(*it, true))
      return c.error("the item is behind a wall or other obstacle");
    }

  const size_t cls    = it->clsId();
  const size_t before = pl->inventory().itemCount(cls);
  const auto   name   = gameText(it->displayName());
  const auto   id     = world->itmId(&it->handle());
  auto         close  = std::make_shared<bool>(false);
  // like the player: put a drawn weapon away first; right after moving the player is still busy for a moment
  c.pending = [this, pl, cls, before, name, id, close](McpServer::Call& c) {
    auto world = Gothic::inst().world();
    if(world==nullptr || Gothic::inst().player()!=pl) {
      c.error("world was unloaded");
      return true;
      }
    auto it = world->itmById(id);
    if(it==nullptr || it->clsId()!=cls) {
      c.error("the item is gone");
      return true;
      }
    if(pl->weaponState()!=WeaponState::NoWeapon) {
      if(!*close) {
        pl->stopAnim("");
        *close = pl->closeWeapon(false);
        }
      }
    else if(owner.player.interact(*it)) {
      c.text(string_frm("took ", name, ", now ", pl->inventory().itemCount(cls), " in inventory (was ", before, ")"));
      return true;
      }
    if(Application::tickCount()-c.startTime>4000) {
      c.error("the player can't take it now (busy, falling, or can't put the weapon away)");
      return true;
      }
    return false;
    };
  }

void McpGameTools::lootNpc(McpServer::Call& c) {
  auto world = Gothic::inst().world();
  auto pl    = Gothic::inst().player();
  if(world==nullptr || pl==nullptr)
    return c.error("no world: game is not running");
  auto npc = c.arg("npc")!=nullptr ? npcArg(c, "npc") : nullptr;
  if(npc==nullptr || npc==pl)
    return c.error("give 'npc', an id from list_npcs");
  if(!npc->isDown())
    return c.error("the NPC is not down (dead or unconscious)");
  if(pl->isDown())
    return c.error("the player is down");
  const float d = (npc->position()-pl->position()).length();
  if(d>300.f)
    return c.error(string_frm("the NPC is ", int(d), " cm away; walk_to it first (within 300 cm)"));
  if(!pl->canSeeNpc(*npc, true))
    return c.error("the NPC is behind a wall or other obstacle");

  // like the ransack screen: everything the NPC doesn't wear
  const auto inst = c.str("instance");
  std::vector<std::pair<size_t,size_t>> loot;
  for(auto it = npc->inventory().iterator(Inventory::T_Ransack); it.isValid(); ++it)
    if(inst.empty() || iequals(symbolName(*world, it->clsId()), inst))
      loot.emplace_back(it->clsId(), it.count());
  if(loot.empty())
    return c.error(inst.empty() ? std::string("nothing to take") : "the NPC has no " + std::string(inst));

  std::string out = "took:";
  for(auto& [cls, count]:loot) {
    pl->addItem(cls, *npc, count);
    out += string_frm(" ", symbolName(*world, cls), " x", count, ",").c_str();
    }
  out.pop_back();
  c.text(out);
  }

static std::string_view mobType(const Interactive& m) {
  // beds and some other objects are oCMobDoor in the world files
  if(m.isContainer())                     return "container";
  if(m.isLadder())                        return "ladder";
  if(icontains(m.schemeName(), "BED"))    return "bed";
  if(m.isDoor() && icontains(m.schemeName(), "DOOR")) return "door";
  return "other";
  }

Interactive* McpGameTools::mobArg(McpServer::Call& c) {
  auto world = Gothic::inst().world();
  auto v     = c.arg("mob");
  if(world==nullptr || v==nullptr || !v->IsUint())
    return nullptr;
  auto mob = world->mobsiById(v->GetUint());
  auto pl  = Gothic::inst().player();
  if(mob!=nullptr && pl!=nullptr && sightOnly() && !canSee(*pl, *mob))
    throw McpServer::Refusal("the player can't see that object from here (tool set " +
                             std::string(McpServer::tierName(server.tier())) + ": only what is on screen)");
  return mob;
  }

void McpGameTools::listMobs(McpServer::Call& c) {
  auto world = Gothic::inst().world();
  auto pl    = Gothic::inst().player();
  if(world==nullptr || pl==nullptr)
    return c.error("no world: game is not running");

  const float  radius = float(c.num("radius", 1500));
  const auto   filter = c.str("name");
  const size_t limit  = size_t(std::max(1.0, c.num("limit", 30)));
  const Vec3   at     = pl->position();

  const bool sight = sightOnly();
  std::vector<std::pair<float,uint32_t>> found;
  for(uint32_t i=0; auto m = world->mobsiById(i); ++i) {
    const float d = (m->position()-at).length();
    if(d>radius)
      continue;
    if(sight && !canSee(*pl, *m))
      continue;
    if(!filter.empty() && !icontains(m->displayName(), filter) && !icontains(m->schemeName(), filter))
      continue;
    found.emplace_back(d, i);
    }
  std::sort(found.begin(), found.end());
  if(found.size()>limit)
    found.resize(limit);

  rapidjson::StringBuffer buf;
  JsonWriter              w(buf);
  w.StartArray();
  for(auto& [d, id]:found) {
    auto m = world->mobsiById(id);
    w.StartObject();
    w.Key("id");       w.Uint(id);
    w.Key("name");     writeStr(w, m->displayName());
    w.Key("scheme");   writeStr(w, m->schemeName());
    w.Key("type");     writeStr(w, mobType(*m));
    if(sight) {
      w.Key("bearing"); w.Int(bearing(*pl, m->position()));
      } else {
      w.Key("position"); writeVec(w, m->position());
      }
    w.Key("distance"); w.Int(int(std::lround(d)));
    w.Key("state");    w.Int(m->stateId());
    // the player learns about locks and owners only by trying
    if(!sight && (m->isContainer() || m->isDoor())) {
      w.Key("locked"); w.Bool(m->needToLockpick(*pl));
      }
    if(!sight && !m->ownerName().empty()) {
      w.Key("owner"); writeStr(w, m->ownerName());
      }
    w.Key("inUse");    w.Bool(!m->isAvailable());
    w.EndObject();
    }
  w.EndArray();
  c.text(std::string_view(buf.GetString(), buf.GetSize()));
  }

void McpGameTools::useMob(McpServer::Call& c) {
  auto world = Gothic::inst().world();
  auto pl    = Gothic::inst().player();
  if(world==nullptr || pl==nullptr)
    return c.error("no world: game is not running");
  auto mob = mobArg(c);
  if(mob==nullptr)
    return c.error("give 'mob', an id from list_mobs");
  const float d = (mob->position()-pl->position()).length();
  if(d>300.f)
    return c.error(string_frm("the object is ", int(d), " cm away; walk_to it with 'mob' first (within 300 cm)"));
  if(!mob->canSeeNpc(*pl, true))
    return c.error("the object is behind a wall or other obstacle");
  if(pl->weaponState()!=WeaponState::NoWeapon)
    return c.error("put the weapon away first (press_keys Weapon)");
  // the game may say why it refuses right away, inside interact()
  const uint64_t seq0   = messageSeq;
  const int32_t  state0 = mob->stateId();
  if(!owner.player.interact(*mob))
    return c.error("the player can't use it now (busy, or not standing)");

  const auto     id     = world->mobsiId(mob);
  c.pending = [this, pl, id, state0, seq0](McpServer::Call& c) {
    auto world = Gothic::inst().world();
    if(world==nullptr || Gothic::inst().player()!=pl) {
      c.error("world was unloaded");
      return true;
      }
    auto       mob = world->mobsiById(id);
    const auto inv = owner.inventory.isOpen();
    if(inv==InventoryMenu::State::LockPicking) {
      c.text("locked: press_keys Left or Right for each step of the lock code (a wrong step may break the lockpick "
             "and restarts the code), Back to give up; the chest opens when the code is complete. "
             "Needs ItKE_Lockpick, or the key.");
      return true;
      }
    if(inv==InventoryMenu::State::Chest && mob!=nullptr) {
      rapidjson::StringBuffer buf;
      JsonWriter              w(buf);
      w.StartObject();
      w.Key("opened"); writeStr(w, mob->displayName());
      w.Key("items");
      w.StartArray();
      for(auto it = mob->inventory().iterator(Inventory::T_Inventory); it.isValid(); ++it) {
        w.StartObject();
        w.Key("instance"); writeStr(w, symbolName(*world, it->clsId()));
        w.Key("name");     writeStr(w, it->displayName());
        w.Key("count");    w.Uint64(it.count());
        w.EndObject();
        }
      w.EndArray();
      w.Key("hint"); w.String("take_from_mob takes items; press_keys Escape closes the chest");
      w.EndObject();
      c.text(std::string_view(buf.GetString(), buf.GetSize()));
      return true;
      }
    if(owner.dialogs.isActive()) {
      if(mob!=nullptr && pl->interactive()==mob)
        c.text("the object opened a dialog (e.g. sleeping in a bed); use the dialog tool"); else
        c.text("a dialog started that is not the object's (e.g. an NPC talks to the player); use the dialog tool");
      return true;
      }
    const uint64_t dt = Application::tickCount()-c.startTime;
    if(pl->interactive()==nullptr && dt>500) {
      const auto name  = mob!=nullptr ? gameText(mob->displayName()) : std::string("object");
      const auto state = mob!=nullptr ? mob->stateId() : state0;
      if(state!=state0) {
        c.text(string_frm("used ", name, ", state ", state0, " -> ", state));
        return true;
        }
      // the game refused: too far, facing away, locked without a key or the talent; it says why on screen
      std::string why;
      for(size_t i=messages.size()-std::min<size_t>(messages.size(), size_t(messageSeq-seq0)); i<messages.size(); ++i)
        why += (why.empty() ? "" : " / ") + gameText(messages[i]);
      c.error(string_frm("nothing happened with ", name, why.empty() ? std::string(". Stand closer and face it.")
                                                                      : "; the game says: " + why));
      return true;
      }
    if(dt>8000) {
      c.text(string_frm("in use: ", mob!=nullptr ? gameText(mob->displayName()) : std::string("object"),
                        ", state ", mob!=nullptr ? mob->stateId() : 0,
                        "; press_keys Forward/Back to change its state, ActionGeneric or Back to leave"));
      return true;
      }
    return false;
    };
  }

void McpGameTools::takeFromMob(McpServer::Call& c) {
  auto world = Gothic::inst().world();
  auto pl    = Gothic::inst().player();
  if(world==nullptr || pl==nullptr)
    return c.error("no world: game is not running");
  auto mob = pl->interactive();
  if(mob==nullptr || !mob->isContainer() || owner.inventory.isOpen()!=InventoryMenu::State::Chest)
    return c.error("no chest is open; open one with use_mob first");

  const auto inst = c.str("instance");
  std::vector<std::pair<size_t,size_t>> loot;
  for(auto it = mob->inventory().iterator(Inventory::T_Inventory); it.isValid(); ++it)
    if(inst.empty() || iequals(symbolName(*world, it->clsId()), inst))
      loot.emplace_back(it->clsId(), it.count());
  if(loot.empty())
    return c.error(inst.empty() ? std::string("the chest is empty") : "the chest has no " + std::string(inst));

  std::string out = "took:";
  for(auto& [cls, count]:loot) {
    pl->addItem(cls, *mob, count);
    out += string_frm(" ", symbolName(*world, cls), " x", count, ",").c_str();
    }
  out.pop_back();
  if(!c.flag("close", inst.empty())) {
    c.text(out);
    return;
    }
  // the game leaves the chest by itself once the window is closed (InventoryMenu::tick);
  // answer only when the player stands next to it again, so the next call starts from a clean state
  owner.inventory.close();
  c.pending = [out](McpServer::Call& c) {
    auto pl = Gothic::inst().player();
    if(pl==nullptr) {
      c.error("world was unloaded");
      return true;
      }
    if(isFree(*pl)) {
      c.text(out + "; chest closed");
      return true;
      }
    if(Application::tickCount()-c.startTime<LeaveTimeout)
      return false;
    c.error(out + "; chest closed, but " + leaveError(*pl));
    return true;
    };
  }

void McpGameTools::dialog(McpServer::Call& c) {
  auto& dlg = owner.dialogs;
  if(!dlg.isActive())
    return c.error("no dialog is open; walk_to an NPC, then press_keys ActionGeneric to talk");
  if(auto v = c.arg("choice"); v!=nullptr) {
    if(!v->IsUint())
      return c.error("'choice' must be an index into dialogChoices from game_status, from 0");
    if(!dlg.isChoiceMenuActive())
      return c.error("no choice menu right now; call dialog without 'choice' to play the lines first");
    if(!dlg.selectChoice(v->GetUint()))
      return c.error(string_frm("no choice ", v->GetUint(), ": there are ", dlg.choices().size()));
    }

  // plays (and skips) the lines until the next choice menu or the end of the dialog
  auto lines = std::make_shared<std::vector<std::string>>();
  c.pending = [this, lines](McpServer::Call& c) {
    auto& dlg  = owner.dialogs;
    auto  line = dlg.currentLine();
    if(!line.empty()) {
      auto txt = std::string(dlg.isPlayerLine() ? "player: " : "npc: ") + gameText(line);
      if(lines->empty() || lines->back()!=txt)
        lines->push_back(std::move(txt));
      dlg.skipPhrase();
      return false;
      }

    const bool choices = dlg.isActive() && dlg.isChoiceMenuActive();
    const bool ended   = !dlg.isActive();
    const bool trade   = owner.inventory.isActive();
    if(!choices && !ended && !trade && Application::tickCount()-c.startTime<60000)
      return false;

    rapidjson::StringBuffer buf;
    JsonWriter              w(buf);
    w.StartObject();
    w.Key("lines");
    w.StartArray();
    for(auto& l:*lines)
      w.String(l.data(), rapidjson::SizeType(l.size()));
    w.EndArray();
    w.Key("state");
    w.String(ended ? "ended" : trade ? "trade" : choices ? "choices" : "timed out");
    if(choices) {
      w.Key("choices");
      w.StartArray();
      for(auto& ch:dlg.choices())
        writeStr(w, ch.title);
      w.EndArray();
      }
    w.EndObject();
    c.text(std::string_view(buf.GetString(), buf.GetSize()));
    return true;
    };
  }

void McpGameTools::useItem(McpServer::Call& c) {
  auto world = Gothic::inst().world();
  auto pl    = Gothic::inst().player();
  if(world==nullptr || pl==nullptr)
    return c.error("no world: game is not running");
  const auto name = c.str("instance");
  const auto cls  = world->script().findSymbolIndex(name);
  if(name.empty() || cls==size_t(-1))
    return c.error("unknown item instance: " + std::string(name));
  if(pl->inventory().itemCount(cls)==0)
    return c.error("the player has no " + std::string(name));

  auto equipped = [pl, cls]() {
    for(auto it = pl->inventory().iterator(Inventory::T_Inventory); it.isValid(); ++it)
      if(it->clsId()==cls)
        return it.isEquipped();
    return false;
    };
  if(pl->isDown())
    return c.error("the player is down");

  bool needsHands = true;
  bool isDoc      = false;
  for(auto it = pl->inventory().iterator(Inventory::T_Inventory); it.isValid(); ++it) {
    if(it->clsId()!=cls)
      continue;
    auto& h = it->handle();
    if((uint32_t(h.main_flag) & (ITM_CAT_NF | ITM_CAT_FF | ITM_CAT_RUNE | ITM_CAT_ARMOR))!=0 ||
       (uint32_t(h.flags) & (ITM_SHIELD | ITM_BELT | ITM_AMULET | ITM_RING))!=0)
      needsHands = false;
    isDoc = (uint32_t(h.main_flag) & ITM_CAT_DOCS)!=0;
    break;
    }

  struct State {
    size_t   count  = 0;
    bool     wasEq  = false;
    int32_t  hp     = 0;
    int32_t  mana   = 0;
    bool     used   = false;
    bool     close  = false;
    uint64_t usedAt = 0;
    };
  auto st   = std::make_shared<State>();
  st->count = pl->inventory().itemCount(cls);
  st->wasEq = equipped();
  st->hp    = pl->attribute(ATR_HITPOINTS);
  st->mana  = pl->attribute(ATR_MANA);

  c.pending = [pl, cls, st, needsHands, isDoc, equipped](McpServer::Call& c) {
    if(Gothic::inst().player()!=pl) {
      c.error("world was unloaded");
      return true;
      }
    const bool timeout = Application::tickCount()-c.startTime>6000;
    if(!st->used) {
      // like the inventory screen: put the weapon away, wait until standing; an equipped item is taken off
      if(needsHands && pl->weaponState()!=WeaponState::NoWeapon) {
        // start the put-away animation once; restarting it every frame never lets it finish
        if(!st->close) {
          pl->stopAnim("");
          st->close = pl->closeWeapon(false);
          }
        }
      else if(st->wasEq || !needsHands || pl->bodyStateMasked()==BS_STAND) {
        if(st->wasEq)
          pl->unequipItem(cls); else
          pl->useItem(cls);
        st->used   = true;
        st->usedAt = Application::tickCount();
        }
      if(!st->used && timeout) {
        c.error("the player can't use it now (busy, falling, or can't put the weapon away)");
        return true;
        }
      return false;
      }

    const size_t now  = pl->inventory().itemCount(cls);
    const bool   isEq = now>0 && equipped();
    if(now==st->count && isEq==st->wasEq && !timeout) {
      // the item animation can't start while the put-away one is still blending out: try again
      if(needsHands && !isDoc && !st->wasEq && pl->bodyStateMasked()==BS_STAND && Application::tickCount()-st->usedAt>300) {
        pl->useItem(cls);
        st->usedAt = Application::tickCount();
        }
      return false;
      }
    string_frm msg("count ", st->count, " -> ", now, ", equipped ", st->wasEq ? "yes" : "no", " -> ", isEq ? "yes" : "no",
                   ", hp ", st->hp, " -> ", pl->attribute(ATR_HITPOINTS), ", mana ", st->mana, " -> ", pl->attribute(ATR_MANA));
    if(now==st->count && isEq==st->wasEq)
      c.error(std::string("the item had no effect: ") + msg.c_str()); else
      c.text(msg);
    return true;
    };
  }
