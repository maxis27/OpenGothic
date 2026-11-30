#include "netprotocol.h"

#include <bit>
#include <cmath>
#include <limits>

using namespace NetProtocol;

namespace {

class Writer {
  public:
    void u8 (uint8_t v)  { buf.push_back(v); }
    void u16(uint16_t v) { put(v, 2); }
    void u32(uint32_t v) { put(v, 4); }
    void u64(uint64_t v) { put(v, 8); }
    void f32(float v)    { u32(std::bit_cast<uint32_t>(v)); }
    void str(const std::string& s, size_t maxLength) {
      const size_t len = s.size()<maxLength ? s.size() : maxLength;
      u16(uint16_t(len));
      buf.insert(buf.end(), s.begin(), s.begin()+ptrdiff_t(len));
      }

    std::vector<uint8_t> buf;

  private:
    void put(uint64_t v, size_t bytes) {
      for(size_t i=0; i<bytes; ++i)
        buf.push_back(uint8_t(v >> (8*i)));
      }
  };

class Reader {
  public:
    Reader(const uint8_t* data, size_t size):data(data), size(size) {}

    bool u8 (uint8_t&  v) { uint64_t x=0; if(!get(x,1)) return false; v = uint8_t (x); return true; }
    bool u16(uint16_t& v) { uint64_t x=0; if(!get(x,2)) return false; v = uint16_t(x); return true; }
    bool u32(uint32_t& v) { uint64_t x=0; if(!get(x,4)) return false; v = uint32_t(x); return true; }
    bool u64(uint64_t& v) { return get(v,8); }
    // only finite values: a NaN or infinity would poison positions in the world
    bool f32(float& v) { uint32_t x=0; if(!u32(x)) return false; v = std::bit_cast<float>(x); return std::isfinite(v); }
    bool str(std::string& s, size_t maxLength) {
      uint16_t len = 0;
      if(!u16(len) || len>maxLength || len>size-pos)
        return false;
      s.assign(reinterpret_cast<const char*>(data+pos), len);
      pos += len;
      return true;
      }

    bool atEnd() const { return pos==size; }

  private:
    bool get(uint64_t& v, size_t bytes) {
      if(bytes>size-pos)
        return false;
      v = 0;
      for(size_t i=0; i<bytes; ++i)
        v |= uint64_t(data[pos+i]) << (8*i);
      pos += bytes;
      return true;
      }

    const uint8_t* data = nullptr;
    size_t         size = 0;
    size_t         pos  = 0;
  };

void write(Writer& w, const Hello& m) {
  w.u8 (uint8_t(MsgType::Hello));
  w.u32(Magic);
  w.u16(m.version);
  w.str(m.name, MaxNameLength);
  }

void write(Writer& w, const Welcome& m) {
  w.u8 (uint8_t(MsgType::Welcome));
  w.u32(m.playerId);
  w.str(m.worldName, MaxWorldLength);
  w.u64(m.serverTick);
  w.u16(m.worldId);
  }

void write(Writer& w, const PlayerPortal& m) {
  w.u8 (uint8_t(MsgType::PlayerPortal));
  w.u32(m.playerId);
  w.u32(m.entityId);
  w.u16(m.world);
  w.str(m.name, MaxWorldLength);
  w.str(m.wayPoint, MaxWayPointLength);
  }

void write(Writer& w, const ChangeWorld& m) {
  w.u8 (uint8_t(MsgType::ChangeWorld));
  w.u16(m.world);
  w.str(m.name, MaxWorldLength);
  w.str(m.wayPoint, MaxWayPointLength);
  }

void write(Writer& w, const WorldInfo& m) {
  w.u8 (uint8_t(MsgType::WorldInfo));
  w.u16(m.world);
  w.str(m.name, MaxWorldLength);
  }

void write(Writer& w, const Reject& m) {
  w.u8 (uint8_t(MsgType::Reject));
  w.u8 (uint8_t(m.reason));
  w.u16(m.serverVersion);
  w.str(m.text, MaxReasonLength);
  }

void write(Writer& w, const Chat& m) {
  w.u8 (uint8_t(MsgType::Chat));
  w.u32(m.playerId);
  w.str(m.text, MaxChatLength);
  }

void write(Writer& w, const PlayerJoined& m) {
  w.u8 (uint8_t(MsgType::PlayerJoined));
  w.u32(m.playerId);
  w.str(m.name, MaxNameLength);
  }

void write(Writer& w, const PlayerLeft& m) {
  w.u8 (uint8_t(MsgType::PlayerLeft));
  w.u32(m.playerId);
  }

void write(Writer& w, const PlayerSpawn& m) {
  w.u8 (uint8_t(MsgType::PlayerSpawn));
  w.u32(m.playerId);
  w.u32(m.entityId);
  w.u16(m.world);
  w.f32(m.x);
  w.f32(m.y);
  w.f32(m.z);
  w.f32(m.rotation);
  w.u8 (m.flags);
  }

void write(Writer& w, const PlayerState& m) {
  w.u8 (uint8_t(MsgType::PlayerState));
  w.u32(m.playerId);
  w.u32(m.entityId);
  w.u32(m.seq);
  w.u32(m.time);
  w.f32(m.x);
  w.f32(m.y);
  w.f32(m.z);
  w.f32(m.rotation);
  w.u32(m.bodyState);
  w.u16(m.anim);
  w.u8 (m.walkMode);
  w.u8 (m.weaponState);
  w.u32(m.spell);
  w.f32(m.pitch);
  w.u8 (m.flags);
  const size_t anims = m.anims.size()<MaxNpcAnims ? m.anims.size() : MaxNpcAnims;
  w.u8 (uint8_t(anims));
  for(size_t a=0; a<anims; ++a)
    w.str(m.anims[a], MaxAnimNameLength);
  }

void write(Writer& w, const WorldTime& m) {
  w.u8 (uint8_t(MsgType::WorldTime));
  w.u64(uint64_t(m.time));
  }

void write(Writer& w, const PlayerAttack& m) {
  w.u8 (uint8_t(MsgType::PlayerAttack));
  w.u32(m.playerId);
  w.u32(m.entityId);
  w.u32(m.time);
  w.u32(m.target);
  w.u8 (uint8_t(m.move));
  w.f32(m.dx);
  w.f32(m.dy);
  w.f32(m.dz);
  w.u32(m.spell);
  w.u8 (m.level);
  }

void write(Writer& w, const Hit& m) {
  w.u8 (uint8_t(MsgType::Hit));
  w.u32(m.attacker);
  w.u32(m.target);
  w.u32(uint32_t(m.hp));
  w.u32(uint32_t(m.damage));
  w.u8 (m.flags);
  w.u32(uint32_t(m.spell));
  }

void write(Writer& w, const SpawnEntity& m) {
  w.u8 (uint8_t(MsgType::SpawnEntity));
  w.u32(m.entityId);
  w.u16(m.world);
  w.u8 (uint8_t(m.kind));
  w.u32(m.instance);
  w.f32(m.x);
  w.f32(m.y);
  w.f32(m.z);
  w.f32(m.rotation);
  w.u32(uint32_t(m.hp));
  w.u8 (m.flags);
  if(m.kind==EntityKind::Item) {
    w.u32(m.count);
    for(float f:m.axes)
      w.f32(f);
    }
  }

void write(Writer& w, const DespawnEntity& m) {
  w.u8 (uint8_t(MsgType::DespawnEntity));
  w.u32(m.entityId);
  w.u16(m.world);
  }

void write(Writer& w, const NpcStates& m) {
  const size_t count = m.npcs.size()<MaxNpcStates ? m.npcs.size() : MaxNpcStates;
  w.u8 (uint8_t(MsgType::NpcStates));
  w.u16(m.world);
  w.u32(m.seq);
  w.u32(m.time);
  w.u8 (uint8_t(count));
  for(size_t i=0; i<count; ++i) {
    auto& n = m.npcs[i];
    const size_t anims = n.anims.size()<MaxNpcAnims ? n.anims.size() : MaxNpcAnims;
    w.u32(n.entityId);
    w.f32(n.x);
    w.f32(n.y);
    w.f32(n.z);
    w.f32(n.rotation);
    w.u32(n.bodyState);
    w.u32(uint32_t(n.hp));
    w.u8 (n.walkMode);
    w.u8 (n.weaponState);
    w.u32(n.spell);
    w.u8 (uint8_t(anims));
    for(size_t a=0; a<anims; ++a)
      w.str(n.anims[a], MaxAnimNameLength);
    }
  }

void write(Writer& w, const PlayerItem& m) {
  w.u8 (uint8_t(MsgType::PlayerItem));
  w.u32(m.playerId);
  w.u32(m.entityId);
  w.u32(m.time);
  w.u8 (uint8_t(m.move));
  w.u32(m.item);
  w.u32(m.instance);
  w.u32(m.count);
  w.f32(m.x);
  w.f32(m.y);
  w.f32(m.z);
  for(float f:m.axes)
    w.f32(f);
  w.u8 (m.flags);
  }

void write(Writer& w, const ItemTaken& m) {
  w.u8 (uint8_t(MsgType::ItemTaken));
  w.u32(m.item);
  w.u8 (m.granted ? 1 : 0);
  }

void write(Writer& w, const PlayerInventory& m) {
  const size_t count = m.items.size()<MaxInventoryItems ? m.items.size() : MaxInventoryItems;
  w.u8 (uint8_t(MsgType::PlayerInventory));
  w.u32(m.playerId);
  w.u32(m.entityId);
  w.u32(m.time);
  w.u32(m.changeSeq);
  w.u16(uint16_t(count));
  for(size_t i=0; i<count; ++i) {
    auto& it = m.items[i];
    w.u32(it.instance);
    w.u32(it.count);
    w.u8 (it.equipped ? 1 : 0);
    w.u8 (it.slot);
    }
  }

void writeItemCounts(Writer& w, const std::vector<ItemCount>& items) {
  const size_t count = items.size()<MaxInventoryItems ? items.size() : MaxInventoryItems;
  w.u16(uint16_t(count));
  for(size_t i=0; i<count; ++i) {
    w.u32(items[i].instance);
    w.u32(items[i].count);
    }
  }

void write(Writer& w, const InventoryChange& m) {
  w.u8 (uint8_t(MsgType::InventoryChange));
  w.u32(m.seq);
  writeItemCounts(w, m.removed);
  writeItemCounts(w, m.added);
  }

void write(Writer& w, const LootTaken& m) {
  w.u8 (uint8_t(MsgType::LootTaken));
  w.u32(m.npc);
  w.u32(m.instance);
  w.u32(m.count);
  w.u32(m.granted);
  }

void write(Writer& w, const MobState& m) {
  w.u8 (uint8_t(MsgType::MobState));
  w.u16(m.world);
  w.u32(m.mob);
  w.u32(uint32_t(m.state));
  w.u8 (m.flags);
  w.u8 (uint8_t(m.trigger));
  w.u32(m.by);
  writeItemCounts(w, m.items);
  }

void write(Writer& w, const MoverState& m) {
  w.u8 (uint8_t(MsgType::MoverState));
  w.u16(m.world);
  w.u32(m.mover);
  w.u8 (uint8_t(m.motion));
  w.u8 (m.flags);
  w.u32(m.frame);
  w.u32(m.target);
  w.u32(m.time);
  }

void write(Writer& w, const PlayerMob& m) {
  w.u8 (uint8_t(MsgType::PlayerMob));
  w.u32(m.playerId);
  w.u32(m.entityId);
  w.u16(m.world);
  w.u32(m.mob);
  w.u8 (uint8_t(m.move));
  w.u32(uint32_t(m.state));
  w.u8 (m.flags);
  w.u8 (uint8_t(m.trigger));
  w.u32(m.instance);
  w.u32(m.count);
  }

void write(Writer& w, const MobTaken& m) {
  w.u8 (uint8_t(MsgType::MobTaken));
  w.u16(m.world);
  w.u32(m.mob);
  w.u32(m.instance);
  w.u32(m.count);
  w.u32(m.granted);
  }

void writeStats(Writer& w, const Stats& s) {
  for(auto v:s.attributes)
    w.u32(uint32_t(v));
  for(auto v:s.protection)
    w.u32(uint32_t(v));
  for(auto v:s.hitChance)
    w.u32(uint32_t(v));
  w.u32(uint32_t(s.level));
  w.u32(uint32_t(s.exp));
  w.u32(uint32_t(s.expNext));
  w.u32(uint32_t(s.lp));
  }

void write(Writer& w, const PlayerStats& m) {
  w.u8 (uint8_t(MsgType::PlayerStats));
  w.u32(m.playerId);
  w.u32(m.entityId);
  w.u32(m.ack);
  writeStats(w, m.stats);
  }

void write(Writer& w, const PlayerStatChange& m) {
  w.u8 (uint8_t(MsgType::PlayerStatChange));
  w.u32(m.playerId);
  w.u32(m.entityId);
  w.u32(m.seq);
  writeStats(w, m.delta);
  }

void write(Writer& w, const ScriptNotice& m) {
  w.u8 (uint8_t(MsgType::ScriptNotice));
  w.u8 (uint8_t(m.kind));
  w.str(m.text, MaxNoticeLength);
  w.str(m.font, MaxFontLength);
  w.u32(uint32_t(m.x));
  w.u32(uint32_t(m.y));
  w.u32(uint32_t(m.time));
  }

void write(Writer& w, const MagicHit& m) {
  w.u8 (uint8_t(MsgType::MagicHit));
  w.u32(m.attacker);
  w.u32(m.target);
  w.u32(uint32_t(m.spell));
  }

void write(Writer& w, const AttributeChange& m) {
  w.u8 (uint8_t(MsgType::AttributeChange));
  w.u32(m.playerId);
  w.u32(m.target);
  w.u8 (uint8_t(m.attribute));
  w.u32(uint32_t(m.value));
  }

void write(Writer& w, const NpcAttack& m) {
  w.u8 (uint8_t(MsgType::NpcAttack));
  w.u16(m.world);
  w.u32(m.entityId);
  w.u32(m.time);
  w.u32(m.target);
  w.u8 (uint8_t(m.move));
  w.f32(m.dx);
  w.f32(m.dy);
  w.f32(m.dz);
  w.u32(m.spell);
  w.u8 (m.level);
  }

void write(Writer& w, const PlayerSummon& m) {
  w.u8 (uint8_t(MsgType::PlayerSummon));
  w.u32(m.playerId);
  w.u32(m.entityId);
  w.u16(m.world);
  w.u32(m.instance);
  w.u8 (m.count);
  }

bool readI32(Reader& r, int32_t& v) {
  uint32_t x = 0;
  if(!r.u32(x))
    return false;
  v = int32_t(x);
  return true;
  }

bool readStats(Reader& r, Stats& s) {
  for(auto& v:s.attributes)
    if(!readI32(r, v))
      return false;
  for(auto& v:s.protection)
    if(!readI32(r, v))
      return false;
  for(auto& v:s.hitChance)
    if(!readI32(r, v))
      return false;
  return readI32(r, s.level) && readI32(r, s.exp) && readI32(r, s.expNext) && readI32(r, s.lp);
  }

std::optional<Message> readPlayerStats(Reader& r) {
  PlayerStats m;
  if(!r.u32(m.playerId) || !r.u32(m.entityId) || m.entityId==0 || !r.u32(m.ack) || !readStats(r, m.stats) || !r.atEnd())
    return std::nullopt;
  // hit points: as many as the character has, at least one for its maximum
  auto& a = m.stats.attributes;
  if(a[0]<0 || a[1]<1 || a[0]>a[1])
    return std::nullopt;
  return m;
  }

std::optional<Message> readPlayerStatChange(Reader& r) {
  PlayerStatChange m;
  if(!r.u32(m.playerId) || !r.u32(m.entityId) || m.entityId==0 || !r.u32(m.seq) || m.seq==0 ||
     !readStats(r, m.delta) || !r.atEnd())
    return std::nullopt;
  return m;
  }

std::optional<Message> readScriptNotice(Reader& r) {
  ScriptNotice m;
  uint8_t      kind = 0;
  if(!r.u8(kind) || (kind!=uint8_t(ScriptNotice::Kind::Print) && kind!=uint8_t(ScriptNotice::Kind::Sound)))
    return std::nullopt;
  m.kind = ScriptNotice::Kind(kind);
  if(!r.str(m.text, MaxNoticeLength) || m.text.empty() || !r.str(m.font, MaxFontLength) ||
     !readI32(r, m.x) || !readI32(r, m.y) || !readI32(r, m.time) || !r.atEnd())
    return std::nullopt;
  return m;
  }

std::optional<Message> readMagicHit(Reader& r) {
  MagicHit m;
  if(!r.u32(m.attacker) || !r.u32(m.target) || m.target==0 || !readI32(r, m.spell) || m.spell<0 || !r.atEnd())
    return std::nullopt;
  return m;
  }

std::optional<Message> readAttributeChange(Reader& r) {
  AttributeChange m;
  uint8_t         atr = 0;
  if(!r.u32(m.playerId) || !r.u32(m.target) || m.target==0 ||
     !r.u8(atr) || (atr!=uint8_t(Attribute::HitPoints) && atr!=uint8_t(Attribute::Mana)) ||
     !readI32(r, m.value) || m.value==0 || m.value<-MaxAttributeChange || m.value>MaxAttributeChange || !r.atEnd())
    return std::nullopt;
  m.attribute = Attribute(atr);
  return m;
  }

std::optional<Message> readNpcAttack(Reader& r) {
  NpcAttack m;
  uint8_t   move = 0;
  if(!r.u16(m.world) || m.world==NoWorld || !r.u32(m.entityId) || m.entityId==0 || !r.u32(m.time) ||
     !r.u32(m.target) || !r.u8(move) || (move!=uint8_t(AttackMove::Shoot) && move!=uint8_t(AttackMove::Cast)) ||
     !r.f32(m.dx) || !r.f32(m.dy) || !r.f32(m.dz) || !r.u32(m.spell) || !r.u8(m.level) || !r.atEnd())
    return std::nullopt;
  m.move = AttackMove(move);
  if(m.move==AttackMove::Cast ? (m.spell==0 || m.level<1 || m.level>MaxSpellLevel) : (m.spell!=0 || m.level!=0))
    return std::nullopt;
  return m;
  }

std::optional<Message> readPlayerSummon(Reader& r) {
  PlayerSummon m;
  if(!r.u32(m.playerId) || !r.u32(m.entityId) || m.entityId==0 || !r.u16(m.world) || m.world==NoWorld ||
     !r.u32(m.instance) || m.instance==0 || !r.u8(m.count) || m.count<1 || m.count>MaxSummonCount || !r.atEnd())
    return std::nullopt;
  return m;
  }

std::optional<Message> readHello(Reader& r) {
  Hello    m;
  uint32_t magic = 0;
  if(!r.u32(magic) || magic!=Magic || !r.u16(m.version))
    return std::nullopt;
  if(m.version!=Version)
    return m; // layout past the version is unknown; checkHello() rejects it
  if(!r.str(m.name, MaxNameLength) || !r.atEnd())
    return std::nullopt;
  return m;
  }

std::optional<Message> readWelcome(Reader& r) {
  Welcome m;
  if(!r.u32(m.playerId) || !r.str(m.worldName, MaxWorldLength) || !r.u64(m.serverTick) ||
     !r.u16(m.worldId) || m.worldId==NoWorld || !r.atEnd())
    return std::nullopt;
  return m;
  }

std::optional<Message> readPlayerPortal(Reader& r) {
  PlayerPortal m;
  if(!r.u32(m.playerId) || !r.u32(m.entityId) || m.entityId==0 || !r.u16(m.world) || m.world==NoWorld ||
     !r.str(m.name, MaxWorldLength) || m.name.empty() || !r.str(m.wayPoint, MaxWayPointLength) || !r.atEnd())
    return std::nullopt;
  return m;
  }

std::optional<Message> readChangeWorld(Reader& r) {
  ChangeWorld m;
  if(!r.u16(m.world) || m.world==NoWorld || !r.str(m.name, MaxWorldLength) || m.name.empty() ||
     !r.str(m.wayPoint, MaxWayPointLength) || !r.atEnd())
    return std::nullopt;
  return m;
  }

std::optional<Message> readWorldInfo(Reader& r) {
  WorldInfo m;
  if(!r.u16(m.world) || m.world==NoWorld || !r.str(m.name, MaxWorldLength) || m.name.empty() || !r.atEnd())
    return std::nullopt;
  return m;
  }

std::optional<Message> readReject(Reader& r) {
  Reject  m;
  uint8_t reason = 0;
  // no atEnd() check: a newer server may append fields, the frozen prefix is still readable
  if(!r.u8(reason) || !r.u16(m.serverVersion) || !r.str(m.text, MaxReasonLength))
    return std::nullopt;
  m.reason = RejectReason(reason);
  return m;
  }

std::optional<Message> readChat(Reader& r) {
  Chat m;
  if(!r.u32(m.playerId) || !r.str(m.text, MaxChatLength) || !r.atEnd())
    return std::nullopt;
  return m;
  }

std::optional<Message> readPlayerJoined(Reader& r) {
  PlayerJoined m;
  if(!r.u32(m.playerId) || !r.str(m.name, MaxNameLength) || !r.atEnd())
    return std::nullopt;
  return m;
  }

std::optional<Message> readPlayerLeft(Reader& r) {
  PlayerLeft m;
  if(!r.u32(m.playerId) || !r.atEnd())
    return std::nullopt;
  return m;
  }

std::optional<Message> readPlayerSpawn(Reader& r) {
  PlayerSpawn m;
  if(!r.u32(m.playerId) || !r.u32(m.entityId) || m.entityId==0 || !r.u16(m.world) || m.world==NoWorld ||
     !r.f32(m.x) || !r.f32(m.y) || !r.f32(m.z) || !r.f32(m.rotation) ||
     !r.u8(m.flags) || (m.flags & ~PlayerSpawn::AllFlags)!=0 || !r.atEnd())
    return std::nullopt;
  return m;
  }

std::optional<Message> readPlayerState(Reader& r) {
  PlayerState m;
  uint8_t     anims = 0;
  if(!r.u32(m.playerId) || !r.u32(m.entityId) || m.entityId==0 || !r.u32(m.seq) || !r.u32(m.time) ||
     !r.f32(m.x) || !r.f32(m.y) || !r.f32(m.z) || !r.f32(m.rotation) ||
     !r.u32(m.bodyState) || !r.u16(m.anim) || !r.u8(m.walkMode) || !r.u8(m.weaponState) ||
     !r.u32(m.spell) || !r.f32(m.pitch) || m.pitch<-90.f || m.pitch>90.f ||
     !r.u8(m.flags) || (m.flags & ~PlayerState::AllFlags)!=0 || !r.u8(anims) || anims>MaxNpcAnims)
    return std::nullopt;
  m.anims.resize(anims);
  for(auto& a:m.anims)
    if(!r.str(a, MaxAnimNameLength) || a.empty())
      return std::nullopt;
  if(!r.atEnd())
    return std::nullopt;
  return m;
  }

std::optional<Message> readWorldTime(Reader& r) {
  uint64_t time = 0;
  if(!r.u64(time) || time>uint64_t(std::numeric_limits<int64_t>::max()) || !r.atEnd())
    return std::nullopt;
  return WorldTime{int64_t(time)};
  }

std::optional<Message> readPlayerAttack(Reader& r) {
  PlayerAttack m;
  uint8_t      move = 0;
  if(!r.u32(m.playerId) || !r.u32(m.entityId) || m.entityId==0 || !r.u32(m.time) || !r.u32(m.target) ||
     !r.u8(move) || move<uint8_t(AttackMove::Swing) || move>uint8_t(AttackMove::Release) ||
     !r.f32(m.dx) || !r.f32(m.dy) || !r.f32(m.dz) || !r.u32(m.spell) || !r.u8(m.level) || !r.atEnd())
    return std::nullopt;
  m.move = AttackMove(move);
  const bool spell = m.move==AttackMove::Invest || m.move==AttackMove::Release || m.move==AttackMove::Cast;
  if(spell!=(m.spell!=0))
    return std::nullopt;
  if(m.move==AttackMove::Cast ? (m.level<1 || m.level>MaxSpellLevel) : m.level!=0)
    return std::nullopt;
  return m;
  }

std::optional<Message> readHit(Reader& r) {
  Hit      m;
  uint32_t hp = 0, damage = 0, spell = 0;
  if(!r.u32(m.attacker) || !r.u32(m.target) || m.target==0 || !r.u32(hp) || !r.u32(damage) ||
     !r.u8(m.flags) || (m.flags & ~Hit::AllFlags)!=0 || !r.u32(spell) || !r.atEnd())
    return std::nullopt;
  if((m.flags & Hit::Dead) && (m.flags & Hit::Unconscious))
    return std::nullopt;
  m.hp     = int32_t(hp);
  m.damage = int32_t(damage);
  m.spell  = int32_t(spell);
  if(m.hp<0 || m.damage<0 || m.spell<-1)
    return std::nullopt;
  return m;
  }

std::optional<Message> readSpawnEntity(Reader& r) {
  SpawnEntity m;
  uint8_t     kind = 0;
  uint32_t    hp   = 0;
  if(!r.u32(m.entityId) || m.entityId==0 || !r.u16(m.world) || m.world==NoWorld || !r.u8(kind) ||
     (kind!=uint8_t(EntityKind::Npc) && kind!=uint8_t(EntityKind::Item)) ||
     !r.u32(m.instance) || m.instance==0 ||
     !r.f32(m.x) || !r.f32(m.y) || !r.f32(m.z) || !r.f32(m.rotation) || !r.u32(hp) ||
     !r.u8(m.flags))
    return std::nullopt;
  m.kind = EntityKind(kind);
  m.hp   = int32_t(hp);
  if(m.kind==EntityKind::Npc) {
    if((m.flags & ~SpawnEntity::NpcFlags)!=0 || m.hp<0 ||
       ((m.flags & SpawnEntity::Dead) && (m.flags & SpawnEntity::Unconscious)))
      return std::nullopt;
    } else {
    if((m.flags & ~SpawnEntity::ItemFlags)!=0 || m.hp!=0 || m.rotation!=0.f ||
       !r.u32(m.count) || m.count==0)
      return std::nullopt;
    for(auto& f:m.axes)
      if(!r.f32(f))
        return std::nullopt;
    }
  if(!r.atEnd())
    return std::nullopt;
  return m;
  }

std::optional<Message> readDespawnEntity(Reader& r) {
  DespawnEntity m;
  if(!r.u32(m.entityId) || m.entityId==0 || !r.u16(m.world) || m.world==NoWorld || !r.atEnd())
    return std::nullopt;
  return m;
  }

std::optional<Message> readPlayerItem(Reader& r) {
  PlayerItem m;
  uint8_t    move = 0;
  if(!r.u32(m.playerId) || !r.u32(m.entityId) || m.entityId==0 || !r.u32(m.time) ||
     !r.u8(move) || move<uint8_t(ItemMove::Take) || move>uint8_t(ItemMove::Loot) ||
     !r.u32(m.item) || !r.u32(m.instance) || m.instance==0 || !r.u32(m.count) ||
     !r.f32(m.x) || !r.f32(m.y) || !r.f32(m.z))
    return std::nullopt;
  for(auto& f:m.axes)
    if(!r.f32(f))
      return std::nullopt;
  if(!r.u8(m.flags) || (m.flags & ~PlayerItem::AllFlags)!=0 || !r.atEnd())
    return std::nullopt;
  m.move  = ItemMove(move);
  if((m.move==ItemMove::Take || m.move==ItemMove::Loot)!=(m.item!=0))
    return std::nullopt;
  if(m.move==ItemMove::Use ? m.count!=1 : (m.count==0 || m.count>MaxItemCount))
    return std::nullopt;
  if(m.move!=ItemMove::Drop && m.flags!=0)
    return std::nullopt;
  return m;
  }

std::optional<Message> readItemTaken(Reader& r) {
  ItemTaken m;
  uint8_t   granted = 0;
  if(!r.u32(m.item) || m.item==0 || !r.u8(granted) || granted>1 || !r.atEnd())
    return std::nullopt;
  m.granted = granted!=0;
  return m;
  }

std::optional<Message> readPlayerInventory(Reader& r) {
  PlayerInventory m;
  uint16_t        count = 0;
  if(!r.u32(m.playerId) || !r.u32(m.entityId) || m.entityId==0 || !r.u32(m.time) || !r.u32(m.changeSeq) ||
     !r.u16(count) || count>MaxInventoryItems)
    return std::nullopt;
  m.items.resize(count);
  for(size_t i=0; i<m.items.size(); ++i) {
    auto&   it       = m.items[i];
    uint8_t equipped = 0;
    if(!r.u32(it.instance) || it.instance==0 || !r.u32(it.count) || it.count==0 || it.count>MaxInventoryCount ||
       !r.u8(equipped) || equipped>1 || !r.u8(it.slot))
      return std::nullopt;
    it.equipped = equipped!=0;
    // sorted, so that every instance comes once
    if(i>0 && m.items[i-1].instance>=it.instance)
      return std::nullopt;
    if(it.slot!=0 && (!it.equipped || it.slot<FirstSpellSlot || it.slot>=FirstSpellSlot+SpellSlots))
      return std::nullopt;
    }
  if(!r.atEnd())
    return std::nullopt;
  return m;
  }

bool readMobState(Reader& r, int32_t& state) {
  uint32_t v = 0;
  if(!r.u32(v))
    return false;
  state = int32_t(v);
  return state>=NoMobState && state<=MaxMobState;
  }

bool readMobTrigger(Reader& r, MobTrigger& t) {
  uint8_t v = 0;
  if(!r.u8(v) || v>uint8_t(MobTrigger::Untrigger))
    return false;
  t = MobTrigger(v);
  return true;
  }

// items with their counts, sorted by instance so that every instance comes once
bool readItemCounts(Reader& r, std::vector<ItemCount>& items) {
  uint16_t count = 0;
  if(!r.u16(count) || count>MaxInventoryItems)
    return false;
  items.resize(count);
  for(size_t i=0; i<items.size(); ++i) {
    auto& it = items[i];
    if(!r.u32(it.instance) || it.instance==0 || !r.u32(it.count) || it.count==0 || it.count>MaxInventoryCount)
      return false;
    if(i>0 && items[i-1].instance>=it.instance)
      return false;
    }
  return true;
  }

std::optional<Message> readMobStateMsg(Reader& r) {
  MobState m;
  if(!r.u16(m.world) || m.world==NoWorld ||
     !r.u32(m.mob) || !readMobState(r, m.state) || !r.u8(m.flags) || (m.flags & ~MobState::AllFlags)!=0 ||
     !readMobTrigger(r, m.trigger) || !r.u32(m.by) || !readItemCounts(r, m.items) || !r.atEnd())
    return std::nullopt;
  return m;
  }

std::optional<Message> readInventoryChange(Reader& r) {
  InventoryChange m;
  if(!r.u32(m.seq) || m.seq==0 || !readItemCounts(r, m.removed) || !readItemCounts(r, m.added) ||
     (m.removed.empty() && m.added.empty()) || !r.atEnd())
    return std::nullopt;
  return m;
  }

std::optional<Message> readLootTaken(Reader& r) {
  LootTaken m;
  if(!r.u32(m.npc) || m.npc==0 || !r.u32(m.instance) || m.instance==0 || !r.u32(m.count) || m.count==0 ||
     m.count>MaxItemCount || !r.u32(m.granted) || m.granted>m.count || !r.atEnd())
    return std::nullopt;
  return m;
  }

std::optional<Message> readPlayerMob(Reader& r) {
  PlayerMob m;
  uint8_t   move = 0;
  if(!r.u32(m.playerId) || !r.u32(m.entityId) || m.entityId==0 || !r.u16(m.world) || m.world==NoWorld ||
     !r.u32(m.mob) ||
     !r.u8(move) || move<uint8_t(MobMove::State) || move>uint8_t(MobMove::Put) ||
     !readMobState(r, m.state) || !r.u8(m.flags) || (m.flags & ~MobState::AllFlags)!=0 ||
     !readMobTrigger(r, m.trigger) || !r.u32(m.instance) || !r.u32(m.count) || !r.atEnd())
    return std::nullopt;
  m.move = MobMove(move);
  if(m.move==MobMove::State) {
    if(m.instance!=0 || m.count!=0)
      return std::nullopt;
    } else {
    if(m.instance==0 || m.count==0 || m.count>MaxInventoryCount ||
       m.state!=NoMobState || m.flags!=0 || m.trigger!=MobTrigger::None)
      return std::nullopt;
    }
  return m;
  }

std::optional<Message> readMoverState(Reader& r) {
  MoverState m;
  uint8_t    motion = 0;
  if(!r.u16(m.world) || m.world==NoWorld || !r.u32(m.mover) ||
     !r.u8(motion) || motion>uint8_t(MoverMotion::SingleKey) || !r.u8(m.flags) || (m.flags & ~MoverState::AllFlags)!=0 ||
     !r.u32(m.frame) || m.frame>=MaxMoverFrames || !r.u32(m.target) || (m.target>=MaxMoverFrames && m.target!=NoMoverFrame) ||
     !r.u32(m.time) || !r.atEnd())
    return std::nullopt;
  m.motion = MoverMotion(motion);
  return m;
  }

std::optional<Message> readMobTaken(Reader& r) {
  MobTaken m;
  if(!r.u16(m.world) || m.world==NoWorld || !r.u32(m.mob) || !r.u32(m.instance) || m.instance==0 || !r.u32(m.count) || m.count==0 ||
     m.count>MaxInventoryCount || !r.u32(m.granted) || m.granted>m.count || !r.atEnd())
    return std::nullopt;
  return m;
  }

std::optional<Message> readNpcStates(Reader& r) {
  NpcStates m;
  uint8_t   count = 0;
  if(!r.u16(m.world) || m.world==NoWorld || !r.u32(m.seq) || !r.u32(m.time) || !r.u8(count))
    return std::nullopt;
  m.npcs.resize(count);
  for(auto& n:m.npcs) {
    uint32_t hp    = 0;
    uint8_t  anims = 0;
    n.seq  = m.seq;
    n.time = m.time;
    if(!r.u32(n.entityId) || n.entityId==0 ||
       !r.f32(n.x) || !r.f32(n.y) || !r.f32(n.z) || !r.f32(n.rotation) ||
       !r.u32(n.bodyState) || !r.u32(hp) || int32_t(hp)<0 ||
       !r.u8(n.walkMode) || !r.u8(n.weaponState) || !r.u32(n.spell) || !r.u8(anims) || anims>MaxNpcAnims)
      return std::nullopt;
    n.hp = int32_t(hp);
    n.anims.resize(anims);
    for(auto& a:n.anims)
      if(!r.str(a, MaxAnimNameLength) || a.empty())
        return std::nullopt;
    }
  if(!r.atEnd())
    return std::nullopt;
  return m;
  }

bool isValidName(const std::string& name) {
  if(name.empty() || name.size()>MaxNameLength)
    return false;
  for(char c:name)
    if(uint8_t(c)<0x20 || c==0x7F)
      return false;
  return true;
  }

}

std::vector<uint8_t> NetProtocol::encode(const Message& msg) {
  Writer w;
  std::visit([&](const auto& m){ write(w, m); }, msg);
  return std::move(w.buf);
  }

std::optional<Message> NetProtocol::decode(const uint8_t* data, size_t size) {
  Reader  r(data, size);
  uint8_t type = 0;
  if(!r.u8(type))
    return std::nullopt;
  switch(MsgType(type)) {
    case MsgType::Hello:   return readHello(r);
    case MsgType::Welcome: return readWelcome(r);
    case MsgType::Reject:  return readReject(r);
    case MsgType::Chat:    return readChat(r);
    case MsgType::PlayerJoined: return readPlayerJoined(r);
    case MsgType::PlayerLeft:   return readPlayerLeft(r);
    case MsgType::PlayerSpawn:  return readPlayerSpawn(r);
    case MsgType::PlayerState:  return readPlayerState(r);
    case MsgType::WorldTime:    return readWorldTime(r);
    case MsgType::PlayerAttack: return readPlayerAttack(r);
    case MsgType::Hit:          return readHit(r);
    case MsgType::SpawnEntity:  return readSpawnEntity(r);
    case MsgType::DespawnEntity: return readDespawnEntity(r);
    case MsgType::NpcStates:    return readNpcStates(r);
    case MsgType::PlayerItem:   return readPlayerItem(r);
    case MsgType::ItemTaken:    return readItemTaken(r);
    case MsgType::PlayerInventory: return readPlayerInventory(r);
    case MsgType::MobState:     return readMobStateMsg(r);
    case MsgType::PlayerMob:    return readPlayerMob(r);
    case MsgType::MobTaken:     return readMobTaken(r);
    case MsgType::PlayerStats:  return readPlayerStats(r);
    case MsgType::PlayerStatChange: return readPlayerStatChange(r);
    case MsgType::ScriptNotice: return readScriptNotice(r);
    case MsgType::WorldInfo:    return readWorldInfo(r);
    case MsgType::PlayerPortal: return readPlayerPortal(r);
    case MsgType::ChangeWorld:  return readChangeWorld(r);
    case MsgType::MoverState:   return readMoverState(r);
    case MsgType::MagicHit:     return readMagicHit(r);
    case MsgType::AttributeChange: return readAttributeChange(r);
    case MsgType::NpcAttack:    return readNpcAttack(r);
    case MsgType::PlayerSummon: return readPlayerSummon(r);
    case MsgType::InventoryChange: return readInventoryChange(r);
    case MsgType::LootTaken:    return readLootTaken(r);
    }
  return std::nullopt;
  }

std::optional<Reject> NetProtocol::checkHello(const Hello& hello) {
  if(hello.version!=Version) {
    Reject r;
    r.reason = RejectReason::VersionMismatch;
    r.text   = "server uses protocol version " + std::to_string(Version) +
               ", client uses " + std::to_string(hello.version);
    return r;
    }
  if(!isValidName(hello.name)) {
    Reject r;
    r.reason = RejectReason::BadName;
    r.text   = "player name must be 1-" + std::to_string(MaxNameLength) + " printable characters";
    return r;
    }
  return std::nullopt;
  }

std::string NetProtocol::describe(const Reject& reject, uint16_t clientVersion) {
  // built from our own version and the server's, so a mismatch is explained even to an older server
  switch(reject.reason) {
    case RejectReason::VersionMismatch:
      return "Incompatible multiplayer version: server uses protocol " + std::to_string(reject.serverVersion) +
             ", this game uses " + std::to_string(clientVersion);
    case RejectReason::BadName:
      return "Connection refused: invalid player name" + (reject.text.empty() ? "" : " (" + reject.text + ")");
    case RejectReason::ServerFull:
      return "Connection refused: server is full";
    case RejectReason::Malformed:
      break;
    }
  return "Connection refused by server" + (reject.text.empty() ? "" : ": " + reject.text);
  }
