#include "networldsync.h"

#include <Tempest/Application>
#include <Tempest/Log>
#include <algorithm>
#include <cmath>
#include <deque>
#include <map>
#include <optional>
#include <vector>

#include "game/gamescript.h"
#include "graphics/mesh/animationsolver.h"
#include "game/inventory.h"
#include "world/objects/interactive.h"
#include "world/objects/item.h"
#include "world/objects/npc.h"
#include "world/triggers/movetrigger.h"
#include "world/world.h"
#include "gothic.h"
#include "resources.h"
#include "netsession.h"

using namespace Tempest;

namespace {

// true, if symbol is an instance of the scripts of class cls (C_ITEM, C_NPC), which the one sent by the other
// player or the host should be; both sides run the same scripts, so their symbol numbers are the same
bool isInstanceOf(World& world, uint32_t symbol, std::string_view cls) {
  auto& sc  = world.script();
  auto* sym = sc.findSymbol(symbol);
  if(sym==nullptr || sym->type()!=zenkit::DaedalusDataType::INSTANCE || sym->address()==0)
    return false;
  const zenkit::DaedalusSymbol* base = sym;
  while(base!=nullptr && base->parent()!=uint32_t(-1))
    base = sc.findSymbol(base->parent());
  return base!=nullptr && base!=sym && base->name()==cls;
  }

bool isItemInstance(World& world, uint32_t symbol) {
  return isInstanceOf(world, symbol, "C_ITEM");
  }

// gives npc the network id from the host; false when it's taken by another object
bool bindId(NetEntityRegistry& ids, Npc& npc, NetEntityId id) {
  if(ids.id(npc)==id)
    return true;
  if(auto other = ids.npc(id); other!=nullptr && other!=&npc)
    return false;
  ids.remove(npc); // the host respawned the character with a new id, e.g. after loading its world
  return ids.bind(id, npc);
  }

// host: true when the character of player pid has been dead for RespawnDelayMs
bool isRespawnDue(NetWorldSync::State& st, uint32_t pid, const Npc& npc) {
  auto&          deadSince = st.deadSince;
  const uint64_t now = Application::tickCount();
  if(!npc.isDead()) {
    deadSince.erase(pid);
    return false;
    }
  auto it = deadSince.find(pid);
  if(it==deadSince.end()) {
    deadSince[pid] = now;
    return false;
    }
  if(now-it->second<NetWorldSync::RespawnDelayMs)
    return false;
  deadSince.erase(it);
  return true;
  }

std::vector<NetProtocol::InventoryItem> inventoryItems(const Npc& npc);

// host: what a character of a client may drop without having it in its inventory: the torch in its hand (Npc::dropTorch)
std::vector<uint32_t> handItems(World& world) {
  std::vector<uint32_t> ret;
  for(auto name:{"ItLsTorchburning", "ItLsTorchburned"})
    if(auto id = world.script().findSymbolIndex(name); id!=size_t(-1))
      ret.push_back(uint32_t(id));
  return ret;
  }

void tickHost(NetSession& session, World& world) {
  auto& ids = world.netEntities();
  auto& st  = world.netSync();
  std::erase_if(st.deadSince, [&session](auto& d){ return session.playerList().count(d.first)==0; });
  for(auto& [pid,name]:session.playerList()) {
    if(pid!=session.playerId() && session.playerWorld(pid)!=st.world)
      continue; // in another world of the host
    Npc* npc = pid==session.playerId() ? world.player() : world.remotePlayer(pid);
    if(npc==nullptr) {
      // at the start point, or where the players came through a passage (MP-31)
      const WayPoint* start = &world.startPoint();
      if(auto wp = session.arrival(st.world); !wp.empty())
        if(auto p = world.findPoint(wp))
          start = p;
      npc = world.addRemotePlayer(pid, name, start->groundPos, 0);
      if(npc==nullptr)
        continue;
      npc->setDirection(start->direction());
      npc->updateTransform();
      // what a new character starts with, what the player's first inventory is checked against (MP-36); a character
      // the player had in another world has the inventory checked there
      std::vector<NetProtocol::ItemCount> first;
      for(auto& it:inventoryItems(*npc))
        first.push_back({it.instance, it.count});
      session.setFirstInventory(pid, first);
      // a character the player had in another world: as strong as it was there (MP-29)
      if(auto s = session.playerStats(pid))
        npc->setNetStats(s->stats);
      Log::i("multiplayer: ", name, " entered the world");
      }
    NetEntityId id = ids.id(*npc);
    if(!id)
      id = ids.add(*npc);
    uint8_t flags = 0;
    if(isRespawnDue(st, pid, *npc)) {
      // back at the start point as a new entity: what is still under way for the dead one
      // (its states, attacks) no longer applies to it
      auto& start = world.startPoint();
      npc->netRespawn(start.groundPos, npc->rotation());
      npc->setDirection(start.direction());
      npc->updateTransform();
      ids.remove(*npc);
      id    = ids.add(*npc);
      flags = NetSession::Avatar::Respawn;
      Log::i("multiplayer: ", name, " is back to life");
      }
    const auto pos = npc->position();
    session.setAvatar({pid, id.value, st.world, pos.x, pos.y, pos.z, npc->rotation(), flags});
    }
  }

void tickClient(NetSession& session, World& world) {
  auto& ids = world.netEntities();
  auto& st  = world.netSync();
  for(auto& [pid,name]:session.playerList()) {
    auto* a = session.avatar(pid);
    if(a==nullptr || a->world!=st.world)
      continue; // not spawned by the host yet, or in another world
    const NetEntityId id{a->entityId};

    if(pid==session.playerId()) {
      if(!bindId(ids, *world.player(), id))
        Log::e("multiplayer: network id ", id.value, " of the local hero is taken");
      continue;
      }

    Npc* npc = world.remotePlayer(pid);
    if(npc==nullptr) {
      npc = world.addRemotePlayer(pid, name, Vec3(a->x, a->y, a->z), a->rotation);
      if(npc==nullptr)
        continue;
      Log::i("multiplayer: ", name, " entered the world");
      }
    if(!bindId(ids, *npc, id))
      Log::e("multiplayer: network id ", id.value, " of ", name, " is taken");
    }

  // characters the host has brought back to life, the local hero too
  for(auto& a:session.takeRespawns()) {
    Npc* npc = a.playerId==session.playerId() ? world.player() : world.remotePlayer(a.playerId);
    if(npc==nullptr || ids.id(*npc)!=NetEntityId{a.entityId})
      continue; // not in this world, or respawned once more since
    npc->netRespawn(Vec3(a.x, a.y, a.z), a.rotation);
    }
  }

// the matrix of an item on the ground, sent as position and axes
Matrix4x4 itemMatrix(float x, float y, float z, const NetProtocol::ItemAxes& axes) {
  Matrix4x4 m;
  m.identity();
  for(int c=0; c<3; ++c)
    for(int r=0; r<3; ++r)
      m.set(c, r, axes[size_t(c*3+r)]);
  m.set(3, 0, x);
  m.set(3, 1, y);
  m.set(3, 2, z);
  return m;
  }

// host: the npcs and the items on the ground of its world, for the clients to have them too (MP-19, MP-22)
void sendEntities(NetSession& session, World& world) {
  auto& ids = world.netEntities();
  std::vector<NetSession::Entity> list;
  list.reserve(world.npcCount() + world.itemCount());
  for(uint32_t i=0; i<world.npcCount(); ++i) {
    Npc& npc = *world.npcById(i);
    const NetEntityId id = ids.id(npc);
    if(!id || npc.isNetPlayer())
      continue; // the players' characters are spawned by PlayerSpawn
    const auto pos = npc.position();
    NetSession::Entity e;
    e.entityId = id.value;
    e.kind     = NetProtocol::EntityKind::Npc;
    e.instance = npc.instanceSymbol();
    e.x        = pos.x;
    e.y        = pos.y;
    e.z        = pos.z;
    e.rotation = npc.rotation();
    e.hp       = std::max(npc.attribute(ATR_HITPOINTS), 0);
    if(npc.isDead())
      e.flags = NetSession::Entity::Dead;
    else if(npc.isUnconscious())
      e.flags = NetSession::Entity::Unconscious;
    list.push_back(e);
    }
  for(uint32_t i=0; i<world.itemCount(); ++i) {
    Item& it = *world.itmById(i);
    const NetEntityId id = ids.id(it);
    if(!id)
      continue;
    // where it lies now: a newcomer gets it there, the others let it fall on their own
    auto& m = it.transform();
    NetSession::Entity e;
    e.entityId = id.value;
    e.kind     = NetProtocol::EntityKind::Item;
    e.instance = uint32_t(it.clsId());
    e.x        = m.at(3,0);
    e.y        = m.at(3,1);
    e.z        = m.at(3,2);
    e.count    = uint32_t(std::clamp<size_t>(it.count(), 1, NetProtocol::MaxItemCount));
    for(int c=0; c<3; ++c)
      for(int r=0; r<3; ++r)
        e.axes[size_t(c*3+r)] = m.at(c,r);
    if(it.isDynamic())
      e.flags = NetSession::Entity::Dynamic;
    list.push_back(e);
    }
  session.setEntities(world.netSync().world, std::move(list));
  }

// client: has the items on the ground the host has spawned, and no others (World::addItem refuses on a client);
// the ones the local hero is taking are held aside until the host answers (MP-22)
void receiveGroundItems(NetSession& session, World& world) {
  auto& ids  = world.netEntities();
  auto& list = session.entities(world.netSync().world);

  std::vector<Item*> gone;
  for(uint32_t i=0; i<world.itemCount(); ++i) {
    Item& it = *world.itmById(i);
    const NetEntityId id = ids.id(it);
    if(!id)
      continue;
    auto e = list.find(id.value);
    if(e==list.end() || e->second.kind!=NetProtocol::EntityKind::Item || e->second.instance!=it.clsId())
      gone.push_back(&it);
    }
  for(auto* it:gone)
    world.removeItem(*it);

  for(auto& [eid,e]:list) {
    const NetEntityId id{eid};
    if(e.kind!=NetProtocol::EntityKind::Item || ids.item(id)!=nullptr || world.isNetTake(eid))
      continue;
    if(!isItemInstance(world, e.instance)) {
      Log::e("multiplayer: unknown item instance ", e.instance, " of entity ", eid);
      continue;
      }
    Item* it = world.addNetItem(e.instance, itemMatrix(e.x, e.y, e.z, e.axes), e.count,
                                (e.flags & NetSession::Entity::Dynamic)!=0);
    if(it==nullptr)
      continue;
    if(!ids.bind(id, *it)) {
      Log::e("multiplayer: network id ", eid, " of item ", it->displayName(), " is taken");
      world.removeItem(*it);
      }
    }
  }

// the contents of a container, as MobState has them: one entry per instance, sorted by instance
std::vector<NetProtocol::MobItem> mobItems(Interactive& mob) {
  std::vector<NetProtocol::MobItem> ret;
  for(auto& [cls,count]:mob.inventory().contents()) {
    if(count==0 || ret.size()>=NetProtocol::MaxInventoryItems)
      continue;
    ret.push_back({uint32_t(cls), uint32_t(std::min<size_t>(count, NetProtocol::MaxInventoryCount))});
    }
  return ret;
  }

// the mob as it is in this world, as MobState has it
World::NetMob mobNow(Interactive& mob) {
  World::NetMob m;
  m.state    = std::clamp(mob.stateId(), NetProtocol::NoMobState, NetProtocol::MaxMobState);
  m.flags    = mob.isCracked() ? NetProtocol::MobState::Cracked : 0;
  m.triggers = mob.useTriggerCount();
  if(mob.isContainer())
    m.items = mobItems(mob);
  return m;
  }

// fills the mobs of world.netMobs() as they are now, when the world is new; false when it had them already
bool initMobs(World& world) {
  auto& cache = world.netMobs();
  const uint32_t count = world.mobsiCount();
  if(cache.size()==count)
    return false;
  cache.clear();
  cache.reserve(count);
  for(uint32_t i=0; i<count; ++i)
    cache.push_back(mobNow(*world.mobsiById(i)));
  world.netMobsDeferred().clear();
  return true;
  }

NetProtocol::MobTrigger toMobTrigger(TriggerEvent::Type t) {
  return t==TriggerEvent::T_Untrigger ? NetProtocol::MobTrigger::Untrigger : NetProtocol::MobTrigger::Trigger;
  }

TriggerEvent::Type fromMobTrigger(NetProtocol::MobTrigger t) {
  return t==NetProtocol::MobTrigger::Untrigger ? TriggerEvent::T_Untrigger : TriggerEvent::T_Trigger;
  }

// host: the mobs of its world that have changed since the last frame, for the clients (MP-24). The world as loaded is
// what the clients' worlds have too; only changes are sent. A container's contents are looked at while somebody uses it,
// when it changes state, and when another player has taken or put something
void sendMobs(NetSession& session, World& world) {
  if(initMobs(world))
    return;
  auto& cache = world.netMobs();
  for(uint32_t i=0; i<cache.size(); ++i) {
    Interactive& mob = *world.mobsiById(i);
    auto&        c   = cache[i];
    const int32_t  state    = std::clamp(mob.stateId(), NetProtocol::NoMobState, NetProtocol::MaxMobState);
    const uint8_t  flags    = mob.isCracked() ? NetProtocol::MobState::Cracked : 0;
    const uint32_t triggers = mob.useTriggerCount();
    const bool     changed  = state!=c.state || flags!=c.flags || triggers!=c.triggers;
    bool           content  = false;
    std::vector<NetProtocol::MobItem> items;
    if(mob.isContainer() && (changed || c.by!=0 || mob.isInUse())) {
      items   = mobItems(mob);
      content = items!=c.items;
      }
    if(!changed && !content) {
      c.by = 0;
      continue;
      }
    NetSession::MobState m;
    m.world = world.netSync().world;
    m.mob   = i;
    m.state = state;
    m.flags = flags;
    m.by    = c.by;
    if(triggers!=c.triggers)
      m.trigger = toMobTrigger(mob.lastUseTrigger());
    if(mob.isContainer())
      m.items = items;
    c.state    = state;
    c.flags    = flags;
    c.triggers = triggers;
    c.items    = std::move(items);
    c.by       = 0;
    session.setMob(m);
    }
  }

// host: the character of another player is near enough to the mob it has used, cm (the host sees it a little late)
bool isNearMob(const Npc& npc, const Interactive& mob) {
  const float reach = NetWorldSync::MobReach;
  return (npc.position()-mob.position()).quadLength()<=reach*reach;
  }

// host: what the other players' characters did with the mobs of their worlds is done to the mobs of this one, and sent
// on to everybody by sendMobs
void receivePlayerMobs(NetSession& session, World& world) {
  using M = NetProtocol::MobMove;
  auto& ids   = world.netEntities();
  auto& cache = world.netMobs();
  const NetProtocol::WorldId wid = world.netSync().world;
  for(auto& e:session.takePlayerMobs()) {
    if(e.world!=wid)
      continue; // about another world than this one
    Npc*         npc = world.remotePlayer(e.playerId);
    Interactive* mob = world.mobsiById(e.mob);
    bool         ok  = npc!=nullptr && ids.id(*npc)==NetEntityId{e.entityId} && mob!=nullptr;
    if(ok && !isNearMob(*npc, *mob)) {
      Log::i("multiplayer: ", npc->displayName(), " is too far away from ", mob->tag(), " to use it");
      ok = false;
      }
    if(ok && e.move!=M::State && !mob->isContainer())
      ok = false;
    if(ok && e.mob<cache.size())
      cache[e.mob].by = e.playerId;

    switch(e.move) {
      case M::State:
        if(!ok || mob->isInUse())
          break; // somebody of this world is using it: this world's use goes on, the player's world follows it later
        mob->netSetState(e.state);
        if(e.flags & NetProtocol::MobState::Cracked)
          mob->setAsCracked(true);
        if(e.trigger!=NetProtocol::MobTrigger::None)
          mob->netTrigger(fromMobTrigger(e.trigger)); // a gate opened by a lever opens here too
        break;
      case M::Take: {
        uint32_t granted = 0;
        if(ok) {
          const size_t have = mob->inventory().itemCount(e.instance);
          granted = uint32_t(std::min<size_t>(have, e.count));
          mob->inventory().setItemCount(e.instance, have-granted, world);
          session.grantItems(e.playerId, e.instance, granted);
          }
        // the player puts them into its own inventory, which its copies get with its next PlayerInventory (MP-23)
        session.answerMobTake(e.playerId, {wid, e.mob, e.instance, e.count, granted});
        break;
        }
      case M::Put:
        if(!ok)
          break;
        if(!isItemInstance(world, e.instance)) {
          Log::e("multiplayer: unknown item ", e.instance, " put into ", mob->tag(), " by ", npc->displayName());
          break;
          }
        mob->inventory().setItemCount(e.instance, mob->inventory().itemCount(e.instance)+e.count, world);
        break;
      }
    }
  }

// client: gives the mob of this world what the host's has; false while the local hero uses it (applied once it lets go)
bool applyMob(World& world, const NetSession::MobState& m) {
  Interactive* mob = world.mobsiById(m.mob);
  if(mob==nullptr)
    return true; // another world file than the host's?
  if(mob==world.player()->interactive())
    return false;
  if(mob->stateId()!=m.state)
    mob->netSetState(m.state);
  if(m.flags & NetProtocol::MobState::Cracked)
    mob->setAsCracked(true);
  if(mob->isContainer() && mobItems(*mob)!=m.items) {
    auto& inv = mob->inventory();
    for(auto& [cls,count]:inv.contents()) {
      const bool keep = std::any_of(m.items.begin(), m.items.end(), [&](const auto& i){ return i.instance==cls; });
      if(!keep)
        inv.setItemCount(cls, 0, world);
      }
    for(auto& i:m.items) {
      if(!isItemInstance(world, i.instance)) {
        Log::e("multiplayer: unknown item ", i.instance, " in ", mob->tag());
        continue;
        }
      inv.setItemCount(i.instance, i.count, world);
      }
    }
  // what this world has agreed on with the host: the local hero's changes are the ones from here on
  auto& cache = world.netMobs();
  if(m.mob<cache.size())
    cache[m.mob] = mobNow(*mob);
  return true;
  }

// client: the mobs of this world follow the host's (MP-24); the ones the local hero is using wait until it lets go
void receiveMobs(NetSession& session, World& world) {
  auto& waiting = world.netMobsDeferred();
  if(initMobs(world)) {
    // a new world: everything the host has changed since its world was loaded
    for(auto& [id,m]:session.mobs(world.netSync().world))
      if(!applyMob(world, m))
        waiting[id] = m;
    }
  for(auto& m:session.takeMobChanges()) {
    Interactive* mob = world.mobsiById(m.mob);
    if(mob!=nullptr && m.trigger!=NetProtocol::MobTrigger::None)
      mob->emitTriggerEvent(fromMobTrigger(m.trigger)); // not netTrigger: this world didn't use the mob
    if(applyMob(world, m))
      waiting.erase(m.mob); else
      waiting[m.mob] = m;
    }
  for(auto it=waiting.begin(); it!=waiting.end();) {
    if(applyMob(world, it->second))
      it = waiting.erase(it); else
      ++it;
    }
  }

// client: what the local hero does with mobs, for the host to do the same (MP-24): the state of the mob it uses or used
// last whenever it changes (also as it goes back by itself when the hero has let go), and the items it takes out of
// containers and puts into them
void sendMobUse(NetSession& session, World& world) {
  auto& st   = world.netSync();
  auto& last = st.lastMob;

  auto& pl = *world.player();
  if(st.mobHero!=&pl) {
    st.mobHero = &pl;
    last       = nullptr;
    }
  if(pl.interactive()!=nullptr)
    last = pl.interactive();

  const NetEntityId id = world.netEntities().id(pl);
  auto& cache = world.netMobs();
  if(last!=nullptr && id) {
    const uint32_t mid = world.mobsiId(last);
    if(mid<cache.size()) {
      auto&      c   = cache[mid];
      World::NetMob now; // what MobState has of it, the contents aside: those go as Take and Put
      now.state    = std::clamp(last->stateId(), NetProtocol::NoMobState, NetProtocol::MaxMobState);
      now.flags    = last->isCracked() ? NetProtocol::MobState::Cracked : 0;
      now.triggers = last->useTriggerCount();
      if(now.state!=c.state || now.flags!=c.flags || now.triggers!=c.triggers) {
        NetSession::PlayerMob e;
        e.entityId = id.value;
        e.world    = st.world;
        e.mob      = mid;
        e.move     = NetProtocol::MobMove::State;
        e.state    = now.state;
        e.flags    = now.flags;
        if(now.triggers!=c.triggers)
          e.trigger = toMobTrigger(last->lastUseTrigger());
        session.sendMob(e);
        c.state    = now.state;
        c.flags    = now.flags;
        c.triggers = now.triggers;
        }
      }
    }

  for(auto& e:world.takeNetMobEvents()) {
    if(!id)
      continue;
    NetSession::PlayerMob msg = e;
    msg.entityId = id.value;
    msg.world    = st.world;
    session.sendMob(msg);
    }
  }

// host: checks the inventories the clients have sent, after the takes of the same time are answered (MP-36)
void checkInventories(NetSession& session, World& world) {
  session.setHandItems(handItems(world));
  for(auto& r:session.checkInventories()) {
    auto  name = session.playerList().find(r.playerId);
    auto* sym  = world.script().findSymbol(r.item.instance);
    Log::i("multiplayer: ", name!=session.playerList().end() ? name->second : std::string("?"), " has ", r.item.count,
           " of ", sym!=nullptr ? sym->name() : std::to_string(r.item.instance), " that it hasn't got from the host");
    }
  }

// client: removes from the local hero what the host has found it can't have (MP-36): items its scripts have made, or
// a modified game; or what another player or the host's scripts have taken from it, and adds what they gave (MP-43)
void receiveInventoryChanges(NetSession& session, World& world) {
  auto& pl = *world.player();
  for(auto& f:session.takeInventoryChanges()) {
    for(auto& it:f.removed) {
      const size_t n = std::min<size_t>(it.count, pl.inventory().itemCount(it.instance));
      if(n>0)
        pl.delItem(it.instance, uint32_t(n));
      Log::i("multiplayer: the host has taken away ", n, " of item ", it.instance);
      }
    // what the host's scripts have given the hero (MP-43)
    for(auto& it:f.added) {
      if(!isItemInstance(world, it.instance)) {
        Log::e("multiplayer: unknown item ", it.instance, " given by the host");
        continue;
        }
      pl.addItem(it.instance, it.count);
      Log::i("multiplayer: the host has given ", it.count, " of item ", it.instance);
      }
    }
  }

// client: the host's answers to the local hero's takes from felled npcs; what somebody else was quicker to take is
// given back (the hero took it already, see Npc::addItem)
void receiveLootAnswers(NetSession& session, World& world) {
  auto& pl = *world.player();
  for(auto& a:session.takeLootAnswers()) {
    if(a.granted>=a.count)
      continue;
    const size_t back = std::min<size_t>(a.count-a.granted, pl.inventory().itemCount(a.instance));
    if(back>0) {
      pl.delItem(a.instance, uint32_t(back));
      if(auto from = world.netEntities().npc(NetEntityId{a.npc}))
        from->addItem(a.instance, back);
      }
    Log::i("multiplayer: somebody else has taken ", a.count-a.granted, " of the items first");
    }
  }

// client: the host's answers to the local hero's takes from containers; what somebody else was quicker to take is given
// back (the hero took it already, see Npc::addItem)
void receiveMobAnswers(NetSession& session, World& world) {
  auto& pl = *world.player();
  for(auto& a:session.takeMobAnswers()) {
    if(a.granted>=a.count)
      continue;
    const size_t back = std::min<size_t>(a.count-a.granted, pl.inventory().itemCount(a.instance));
    if(back>0)
      pl.delItem(a.instance, uint32_t(back));
    Log::i("multiplayer: somebody else has taken ", a.count-a.granted, " of the items out of that container first");
    }
  }

// the mover as it is in this world, as MoverState has it
NetSession::MoverState moverNow(World& world, uint32_t id) {
  NetSession::MoverState m;
  m.world = world.netSync().world;
  m.mover = id;
  world.moverById(id)->netState(m);
  return m;
  }

// the mover does something else than when it was last looked at: started, turned, stopped (and where), was switched on
// or off; not the keyframes it passes on the way, nor its time
bool isMoverChange(const NetSession::MoverState& a, const NetSession::MoverState& b) {
  return a.motion!=b.motion || a.flags!=b.flags || a.target!=b.target ||
         (a.motion==NetProtocol::MoverMotion::Idle && a.frame!=b.frame);
  }

// fills world.netMovers() as they are now, when the world is new; false when it had them already
bool initMovers(World& world) {
  auto& cache = world.netMovers();
  const uint32_t count = world.moverCount();
  if(cache.size()==count)
    return false;
  cache.clear();
  cache.reserve(count);
  for(uint32_t i=0; i<count; ++i)
    cache.push_back(moverNow(world, i));
  return true;
  }

// host: the movers of its world that have started, turned or stopped since the last frame, for the clients (MP-32). The
// triggers that move them are its own: npcs and the characters of every player walk into them in its world. The world as
// loaded (with the movers its start has set going) is what the clients' worlds have too; only changes are sent
void sendMovers(NetSession& session, World& world) {
  if(initMovers(world))
    return;
  auto& cache = world.netMovers();
  for(uint32_t i=0; i<cache.size(); ++i) {
    auto now = moverNow(world, i);
    if(!isMoverChange(now, cache[i]))
      continue;
    cache[i] = now;
    session.setMover(now);
    }
  }

// client: the movers of this world follow the host's (MP-32); nothing in this world moves them but the world's start
void receiveMovers(NetSession& session, World& world) {
  if(initMovers(world)) {
    // a new world: everything the host has changed since its world was loaded, as it was then
    session.takeMoverChanges(); // in there already
    for(auto& [id,m]:session.movers(world.netSync().world))
      if(auto mv = world.moverById(id))
        mv->netSetState(m, false);
    }
  for(auto& m:session.takeMoverChanges())
    if(auto mv = world.moverById(m.mover))
      mv->netSetState(m, true);
  }

// client: has the npcs the host has spawned, and no others (World::addNpc refuses on a client)
void receiveNpcs(NetSession& session, World& world) {
  if(world.netNpcsVersion()==session.entitiesVersion())
    return;
  auto& ids  = world.netEntities();
  auto& list = session.entities(world.netSync().world);

  // gone from the host's world, or their id names another npc now
  std::vector<Npc*> gone;
  for(uint32_t i=0; i<world.npcCount(); ++i) {
    Npc& npc = *world.npcById(i);
    const NetEntityId id = ids.id(npc);
    if(!id || npc.isNetPlayer())
      continue;
    auto it = list.find(id.value);
    if(it==list.end() || it->second.kind!=NetProtocol::EntityKind::Npc || it->second.instance!=npc.instanceSymbol())
      gone.push_back(&npc);
    }
  for(auto* npc:gone)
    world.removeNpc(*npc);

  for(auto& [eid,e]:list) {
    const NetEntityId id{eid};
    if(e.kind!=NetProtocol::EntityKind::Npc || ids.npc(id)!=nullptr)
      continue; // spawned already; where it goes from there is MP-20
    if(!isInstanceOf(world, e.instance, "C_NPC")) {
      Log::e("multiplayer: unknown npc instance ", e.instance, " of entity ", eid);
      continue;
      }
    Npc* npc = world.addNetNpc(e.instance, Vec3(e.x, e.y, e.z), e.rotation);
    if(npc==nullptr)
      continue;
    if(!ids.bind(id, *npc)) {
      Log::e("multiplayer: network id ", eid, " of ", npc->displayName(), " is taken");
      world.removeNpc(*npc);
      continue;
      }
    // what the host's scripts have done to it since it was made
    auto& hnpc = npc->handle();
    hnpc.attribute[ATR_HITPOINTS] = std::clamp(e.hp, 0, std::max(hnpc.attribute[ATR_HITPOINTSMAX], 1));
    if(e.flags & NetSession::Entity::Dead)
      npc->netDown(true);
    else if(e.flags & NetSession::Entity::Unconscious)
      npc->netDown(false);
    }
  receiveGroundItems(session, world);
  world.setNetNpcsVersion(session.entitiesVersion());
  }

// host: what its npcs near the other players are doing, for the clients to play it back (MP-20)
void sendNpcStates(NetSession& session, World& world) {
  const NetProtocol::WorldId wid = world.netSync().world;
  if(!session.npcStatesDue(wid))
    return;
  // the clients' characters here: the session picks the npcs near each of them
  std::vector<Vec3> viewers;
  for(auto& r:world.remotePlayers())
    viewers.push_back(r.npc->position());
  constexpr float View = NetSession::NpcViewDistance;

  auto& ids = world.netEntities();
  std::vector<NetSession::NpcState> list;
  for(uint32_t i=0; i<world.npcCount(); ++i) {
    Npc& npc = *world.npcById(i);
    const NetEntityId id = ids.id(npc);
    if(!id || npc.isNetPlayer())
      continue;
    const auto pos  = npc.position();
    bool       near = false;
    for(auto& v:viewers)
      if((v-pos).quadLength()<=View*View)
        near = true;
    if(!near)
      continue;
    NetSession::NpcState s;
    s.entityId    = id.value;
    s.x           = pos.x;
    s.y           = pos.y;
    s.z           = pos.z;
    s.rotation    = npc.rotation();
    s.bodyState   = uint32_t(npc.bodyStateMasked());
    if((s.bodyState & BS_MAX)==BS_UNCONSCIOUS && !npc.isUnconscious())
      s.bodyState = (s.bodyState & ~uint32_t(BS_MAX)) | uint32_t(BS_STAND); // getting up, see sendState
    s.hp          = std::max(npc.attribute(ATR_HITPOINTS), 0);
    s.walkMode    = uint8_t(npc.walkMode());
    s.weaponState = uint8_t(npc.weaponState());
    if(auto it = npc.inventory().activeWeapon(); it!=nullptr && npc.weaponState()==WeaponState::Mage)
      s.spell = uint32_t(it->clsId());
    npc.netAnims(s.anims, NetProtocol::MaxNpcAnims, NetProtocol::MaxAnimNameLength);
    list.push_back(std::move(s));
    }
  session.setNpcStates(wid, list);
  }

// client: the states of the host's npcs, queued on them for the playback
void receiveNpcStates(NetSession& session, World& world) {
  auto&          ids = world.netEntities();
  auto&          net = world.netNpcs();
  const uint64_t now = Application::tickCount();
  for(auto& s:session.takeNpcStates()) {
    Npc* npc = ids.npc(NetEntityId{s.entityId});
    if(npc==nullptr || npc->isNetPlayer())
      continue; // not spawned (yet)
    auto& n = net[s.entityId];
    if(n.npc!=npc)
      n = World::NetNpc{npc}; // another npc under that id than before
    n.motion.push(s, now);
    n.lastSeen = now;
    }
  std::erase_if(net, [&](const auto& e) {
    return ids.npc(NetEntityId{e.first})!=e.second.npc;
    });
  }

void applyWeapon(Npc& npc, WeaponState want, uint32_t spell);

// client: the npc fires the arrow or emits the spell the host's has (MP-34); its animation came with the npc's state.
// Only the host's arrow or spell deals damage (Npc::isNetHit)
void replayNpcAttack(World& world, Npc& npc, const NetSession::NpcAttack& a) {
  Npc* target = a.target!=0 ? world.netEntities().npc(NetEntityId{a.target}) : nullptr;
  if(target==&npc)
    target = nullptr;
  const Vec3 dir(a.dx, a.dy, a.dz);
  if(a.move==NetProtocol::AttackMove::Shoot) {
    if(!npc.netShoot(target, dir, false))
      Log::i("multiplayer: shot of ", npc.displayName(), " missed: no bow or crossbow equipped");
    return;
    }
  if(!isItemInstance(world, a.spell)) {
    Log::e("multiplayer: unknown spell ", a.spell, " of ", npc.displayName());
    return;
    }
  if(!npc.netCastSpell(a.spell, a.level, target, dir))
    Log::e("multiplayer: spell ", a.spell, " of ", npc.displayName(), " is not a rune or scroll");
  }

// client: the host's npcs move along their states, NetInterpolator::Delay behind, and play what the host's play
void applyNpcStates(World& world) {
  // the host sends an npc in view at least every NpcRefreshMs: one not heard of for longer is out of view
  constexpr uint64_t Stale = NetSession::NpcRefreshMs*2;
  auto&          ids = world.netEntities();
  const uint64_t now = Application::tickCount();
  for(auto& [eid,n]:world.netNpcs()) {
    Npc* npc = ids.npc(NetEntityId{eid});
    if(npc==nullptr || npc!=n.npc)
      continue;
    if(now-n.lastSeen>Stale) {
      if(auto last = n.motion.newest()) {
        // out of view: it stays where it was last seen, but doesn't walk on the spot
        const auto bs = BodyState(last->bodyState & BS_MAX);
        if(!npc->isDown() && (bs==BS_WALK || bs==BS_RUN || bs==BS_SPRINT || bs==BS_SNEAK))
          npc->setAnim(AnimationSolver::Idle);
        n.motion.clear();
        n.anims.clear(); // coming back into view, it takes up all animations again
        }
      n.attacks.clear();
      continue;
      }

    NetNpcInterpolator::Sample cur;
    if(!n.motion.sample(now, cur))
      continue;
    npc->setPosition(cur.x, cur.y, cur.z);
    npc->setDirection(cur.rotation);

    // falls and gets up as the host's, when the host's Hit hasn't felled it already (MP-16)
    auto&      s   = *cur.state;
    const auto bs  = BodyState(s.bodyState & BS_MAX);
    const bool was = n.unconscious;
    n.unconscious  = bs==BS_UNCONSCIOUS;
    if(bs==BS_DEAD)
      npc->netDown(true);
    else if(n.unconscious)
      npc->netDown(false);
    else if(was)
      npc->netStandUp();
    if(npc->isDown()) {
      n.anims.clear();
      n.attacks.clear(); // shots it was about to fire before it fell
      continue;
      }

    auto& hp = npc->handle().attribute[ATR_HITPOINTS];
    hp = std::clamp(s.hp, 1, std::max(npc->handle().attribute[ATR_HITPOINTSMAX], 1)); // 0 only by netDown
    npc->netSetWalkMode(WalkBit(s.walkMode)); // swims in its animations, see netPlayAnims
    if(s.anims!=n.anims) {
      npc->netPlayAnims(n.anims, s.anims, bs);
      n.anims = s.anims;
      }
    // a rune the host's scripts have given it later than its instance did (B_ReadySpell)
    uint32_t spell = 0;
    if(WeaponState(s.weaponState)==WeaponState::Mage && s.spell!=0 && isItemInstance(world, s.spell)) {
      if(npc->getItem(s.spell)==nullptr)
        npc->addItem(s.spell, 1);
      spell = s.spell;
      }
    applyWeapon(*npc, WeaponState(s.weaponState), spell); // when the animation drawing it was missed

    // arrows and spells at the moment of the npc's movement they were fired in (MP-34)
    int64_t t = 0;
    n.motion.playbackTime(now, t);
    while(!n.attacks.empty() && int64_t(n.attacks.front().time)<=t) {
      replayNpcAttack(world, *npc, n.attacks.front());
      n.attacks.pop_front();
      }
    }
  }

// client: the shots and spells of the host's npcs, queued on them until the playback reaches them (MP-34)
void receiveNpcAttacks(NetSession& session, World& world) {
  constexpr size_t MaxWaiting = 16;
  auto& ids = world.netEntities();
  auto& net = world.netNpcs();
  for(auto& a:session.takeNpcAttacks()) {
    Npc* npc = ids.npc(NetEntityId{a.entityId});
    if(npc==nullptr || npc->isNetPlayer())
      continue;
    auto& n = net[a.entityId];
    if(n.npc!=npc)
      n = World::NetNpc{npc};
    if(n.attacks.size()>=MaxWaiting)
      n.attacks.pop_front();
    n.attacks.push_back(a);
    }
  }

// the state of the local hero, sent to the other players
void sendState(NetSession& session, World& world) {
  auto& pl = *world.player();
  const NetEntityId id = world.netEntities().id(pl);
  if(!id)
    return; // client: the host hasn't announced the hero yet
  const auto pos = pl.position();
  NetSession::PlayerState s;
  s.entityId    = id.value;
  s.x           = pos.x;
  s.y           = pos.y;
  s.z           = pos.z;
  s.rotation    = pl.rotation();
  s.bodyState   = uint32_t(pl.bodyStateMasked());
  if((s.bodyState & BS_MAX)==BS_UNCONSCIOUS && !pl.isUnconscious()) {
    // getting up: the pose stays BS_UNCONSCIOUS until the animation is over, but the character is no
    // longer down (ZS_Unconscious has ended) and can't be finished off any more
    s.bodyState = (s.bodyState & ~uint32_t(BS_MAX)) | uint32_t(BS_STAND);
    }
  s.anim        = uint16_t(pl.lastAnim());
  s.walkMode    = uint8_t(pl.walkMode());
  s.weaponState = uint8_t(pl.weaponState());
  if(auto it = pl.inventory().activeWeapon(); it!=nullptr && pl.weaponState()==WeaponState::Mage)
    s.spell = uint32_t(it->clsId());
  s.pitch       = std::clamp(pl.rotationY(), -90.f, 90.f);
  if(pl.isUsingTorch())
    s.flags |= NetSession::PlayerState::Torch;
  // using a mob, the hero plays the mob's animations: the copies play the same ones (MP-24)
  // and so do they in a magic state (frozen, asleep, whirled up, ...): its animations are the scripts' (MP-33)
  if(pl.interactive()!=nullptr || (pl.hasAiState() && !pl.isDown()))
    pl.netAnims(s.anims, NetProtocol::MaxNpcAnims, NetProtocol::MaxAnimNameLength);
  session.sendPlayerState(s);
  }

// the items of a character, as PlayerInventory has them: one entry per instance, sorted by instance
std::vector<NetProtocol::InventoryItem> inventoryItems(const Npc& npc) {
  std::map<uint32_t,NetProtocol::InventoryItem> all;
  for(auto i = npc.inventory().iterator(Inventory::T_Inventory); i.isValid(); ++i) {
    // an equipped item of which the character has more comes twice: the equipped one first
    auto& e    = all[uint32_t(i->clsId())];
    e.instance = uint32_t(i->clsId());
    e.count    = uint32_t(std::min<size_t>(e.count+i.count(), NetProtocol::MaxInventoryCount));
    if(i.isEquipped()) {
      e.equipped = true;
      const uint8_t slot = i.slot();
      if(slot>=NetProtocol::FirstSpellSlot && slot<NetProtocol::FirstSpellSlot+NetProtocol::SpellSlots)
        e.slot = slot;
      }
    }
  std::vector<NetProtocol::InventoryItem> ret;
  ret.reserve(all.size());
  for(auto& [cls,e]:all) {
    if(e.count==0 || ret.size()>=NetProtocol::MaxInventoryItems)
      continue;
    ret.push_back(e);
    }
  return ret;
  }

// the items of the local hero, for the other players' copies of it; sent when they change (MP-23)
void sendInventory(NetSession& session, World& world) {
  auto& pl = *world.player();
  const NetEntityId id = world.netEntities().id(pl);
  if(!id)
    return; // client: the host hasn't announced the hero yet
  NetSession::PlayerInventory inv;
  inv.entityId = id.value;
  inv.items    = inventoryItems(pl);
  session.sendInventory(inv);
  }

// the move of the last attack started by a character, see Npc::lastAttack and Npc::lastCast
std::optional<NetProtocol::AttackMove> attackMove(const Npc& npc) {
  using A = AnimationSolver::Anim;
  using M = NetProtocol::AttackMove;
  if(npc.lastCast()!=0)
    return npc.lastCastLevel()!=0 ? M::Cast : npc.lastCastReleased() ? M::Release : M::Invest;
  const auto a  = npc.lastAttack();
  const auto ws = npc.weaponState();
  if(ws==WeaponState::Bow || ws==WeaponState::CBow)
    return a==A::Attack ? std::optional(M::Shoot) : std::nullopt;
  switch(a) {
    case A::Attack:       return M::Swing;
    case A::AttackL:      return M::SwingLeft;
    case A::AttackR:      return M::SwingRight;
    case A::AttackBlock:  return M::Parade;
    case A::AttackFinish: return M::Finish;
    default:              return std::nullopt;
    }
  }

// the attacks the local hero has started since the last frame; one per frame at most (the last one)
void sendAttacks(NetSession& session, World& world) {
  auto& st   = world.netSync();
  auto& hero = st.attackHero;
  auto& sent = st.attacksSent;

  auto&          pl    = *world.player();
  const uint32_t count = pl.attackCount();
  if(hero!=&pl || count<sent) {
    hero = &pl; // another hero: its earlier attacks are not news
    sent = count;
    return;
    }
  if(count==sent)
    return;
  sent = count;

  auto&             ids = world.netEntities();
  const NetEntityId id  = ids.id(pl);
  const auto        mv  = attackMove(pl);
  if(!id || !mv)
    return;
  NetSession::PlayerAttack a;
  a.entityId = id.value;
  a.move     = *mv;
  a.target   = pl.lastAttackTarget();
  if(a.move==NetProtocol::AttackMove::Shoot || a.move==NetProtocol::AttackMove::Cast) {
    a.dx = pl.lastShot().x;
    a.dy = pl.lastShot().y;
    a.dz = pl.lastShot().z;
    }
  if(a.move==NetProtocol::AttackMove::Invest || a.move==NetProtocol::AttackMove::Release ||
     a.move==NetProtocol::AttackMove::Cast) {
    a.spell = uint32_t(pl.lastCast());
    a.level = pl.lastCastLevel();
    }
  session.sendAttack(a);
  }

// host: the arrows its npcs have shot and the spells they have emitted since the last frame, for the clients to fire
// them again (MP-34); their blows need nothing of the kind, the animations come with NpcStates and the hits with Hit
void sendNpcAttacks(NetSession& session, World& world) {
  auto& ids  = world.netEntities();
  auto& seen = world.netSync().npcAttacks;
  for(uint32_t i=0; i<world.npcCount(); ++i) {
    Npc& npc = *world.npcById(i);
    const NetEntityId id = ids.id(npc);
    if(!id || npc.isNetPlayer())
      continue;
    const uint32_t count = npc.attackCount();
    auto [it,isNew] = seen.try_emplace(id.value, count);
    if(isNew || it->second==count)
      continue; // a new npc: its earlier attacks are not news
    it->second = count;
    const auto mv = attackMove(npc);
    if(mv!=NetProtocol::AttackMove::Shoot && mv!=NetProtocol::AttackMove::Cast)
      continue;
    NetSession::NpcAttack a;
    a.world    = world.netSync().world;
    a.entityId = id.value;
    a.target   = npc.lastAttackTarget();
    a.move     = *mv;
    a.dx       = npc.lastShot().x;
    a.dy       = npc.lastShot().y;
    a.dz       = npc.lastShot().z;
    if(a.move==NetProtocol::AttackMove::Cast) {
      a.spell = uint32_t(npc.lastCast());
      a.level = npc.lastCastLevel();
      }
    const auto pos = npc.position();
    session.sendNpcAttack(a, pos.x, pos.y, pos.z);
    }
  std::erase_if(seen, [&ids](const auto& e){ return ids.npc(NetEntityId{e.first})==nullptr; });
  }

// host: the creatures the clients' heroes have summoned are spawned next to its copies of them, as theirs (MP-34)
void receiveSummons(NetSession& session, World& world) {
  auto& ids = world.netEntities();
  for(auto& c:session.takeSummons()) {
    if(c.world!=world.netSync().world)
      continue;
    Npc* npc = world.remotePlayer(c.playerId);
    if(npc==nullptr || ids.id(*npc)!=NetEntityId{c.entityId} || npc->isDead())
      continue;
    if(!isInstanceOf(world, c.instance, "C_NPC")) {
      Log::e("multiplayer: unknown creature ", c.instance, " summoned by ", npc->displayName());
      continue;
      }
    world.script().spawnNpcRange(*npc, c.instance, c.count);
    }
  }

// client: the creatures the scripts of this world have summoned next to the hero, for the host to spawn (MP-34)
void sendSummons(NetSession& session, World& world) {
  const NetEntityId id = world.netEntities().id(*world.player());
  for(auto& c:world.takeNetSummons()) {
    if(!id)
      continue;
    NetSession::PlayerSummon msg = c;
    msg.entityId = id.value;
    msg.world    = world.netSync().world;
    session.sendSummon(msg);
    }
  }

// the attacks of the other players, queued on their characters until the playback reaches them
void receiveAttacks(NetSession& session, World& world) {
  // few attacks are ever waiting: more are left from a character the host has replaced
  constexpr size_t MaxWaiting = 16;
  auto& ids = world.netEntities();
  for(auto& a:session.takeAttacks()) {
    for(auto& r:world.remotePlayers()) {
      if(r.playerId!=a.playerId || ids.id(*r.npc)!=NetEntityId{a.entityId})
        continue;
      if(r.attacks.size()>=MaxWaiting)
        r.attacks.pop_front();
      r.attacks.push_back(a);
      }
    }
  }

// what the local hero has done with items, for the other players' copies and, on a client, for the host to take the
// item from the ground or put it down (MP-22)
void sendItems(NetSession& session, World& world) {
  const NetEntityId id = world.netEntities().id(*world.player());
  for(auto& e:world.takeNetItemEvents()) {
    NetSession::PlayerItem msg = e;
    msg.entityId = id.value;
    if(!id || !session.sendItem(msg)) {
      if(e.move==NetProtocol::ItemMove::Take)
        world.takeNetTake(e.item); // nobody to ask for it: it's lost like the item a dead host would drop
      }
    }
  }

// host: the item is on the ground near the character of another player, who asks for it or has put it there
bool isInReach(const Npc& npc, const Vec3& at) {
  const float reach = NetWorldSync::ItemReach;
  return (npc.position()-at).quadLength()<=reach*reach;
  }

// host: takes the item from the ground for the character of another player, if it is still there and near it
bool hostTake(NetSession& session, World& world, Npc& npc, const NetSession::PlayerItem& e) {
  Item* it = world.netEntities().item(NetEntityId{e.item});
  if(it==nullptr)
    return false; // somebody else was quicker
  if(!isInReach(npc, it->position())) {
    Log::i("multiplayer: ", npc.displayName(), " is too far away to take ", it->displayName());
    return false;
    }
  // the player puts it into its own inventory, which its copies get with its next PlayerInventory (MP-23); a burning
  // torch goes into the hand instead
  if(!it->isTorchBurn())
    session.grantItems(e.playerId, uint32_t(it->clsId()), uint32_t(std::min<size_t>(it->count(), NetProtocol::MaxInventoryCount)));
  world.removeItem(*it);
  return true;
  }

// host: takes items from a felled or dead npc for the character of another player, as many as the npc still has
// (MP-36); from another player's felled character as many as the host knows that player has, who loses them (MP-43)
NetSession::LootTaken hostLoot(NetSession& session, World& world, Npc& npc, const NetSession::PlayerItem& e) {
  NetSession::LootTaken ret = {e.item, e.instance, e.count, 0};
  Npc* from = world.netEntities().npc(NetEntityId{e.item});
  if(from==nullptr || from==&npc)
    return ret;
  if(!from->isDown()) {
    Log::i("multiplayer: ", npc.displayName(), " can't take items from ", from->displayName(), ", who stands");
    return ret;
    }
  if(!isInReach(npc, from->position())) {
    Log::i("multiplayer: ", npc.displayName(), " is too far away to take items from ", from->displayName());
    return ret;
    }
  const size_t have = from->inventory().itemCount(e.instance);
  if(world.isRemotePlayer(*from)) {
    // what its player has: the host's copy only shows it
    auto taken = session.changePlayerItems(world.netPlayerId(*from), {{e.instance, e.count}}, {});
    ret.granted = taken.empty() ? 0 : std::min(taken[0].count, e.count);
    if(ret.granted>0)
      from->delItem(e.instance, uint32_t(std::min<size_t>(have, ret.granted)));
    } else {
    // an npc, or the host's own hero
    ret.granted = uint32_t(std::min<size_t>(have, e.count));
    if(ret.granted>0)
      from->delItem(e.instance, ret.granted);
    }
  if(ret.granted==0)
    return ret;
  // the player puts them into its own inventory, which its copies get with its next PlayerInventory (MP-23)
  session.grantItems(e.playerId, e.instance, ret.granted);
  if(from->isPlayer() || world.isRemotePlayer(*from))
    Log::i("multiplayer: ", npc.displayName(), " has taken ", ret.granted, " items from ", from->displayName());
  return ret;
  }

// host: what the host's world has changed in the inventories of the other players' characters goes to their players
// (MP-43): items its scripts have taken or given, items the host's hero has taken from a felled character
void sendItemChanges(NetSession& session, World& world) {
  struct Change {
    std::vector<NetProtocol::ItemCount> take, give;
    };
  std::map<uint32_t,Change> changes;
  for(auto& c:world.takeNetItemChanges()) {
    const uint32_t n = uint32_t(std::min<uint64_t>(uint64_t(c.delta<0 ? -c.delta : c.delta), NetProtocol::MaxInventoryCount));
    if(!c.byHero) {
      auto& ch = changes[c.playerId];
      (c.delta<0 ? ch.take : ch.give).push_back({c.instance, n});
      continue;
      }
    // the hero has taken them from the copy already: what the player turns out not to have goes back
    auto taken = session.changePlayerItems(c.playerId, {{c.instance, n}}, {});
    const uint32_t got = taken.empty() ? 0 : std::min(taken[0].count, n);
    if(got<n) {
      auto& pl = *world.player();
      const size_t back = std::min<size_t>(n-got, pl.inventory().itemCount(c.instance));
      if(back>0) {
        pl.delItem(c.instance, uint32_t(back));
        if(auto r = world.remotePlayer(c.playerId))
          r->addItem(c.instance, back);
        }
      Log::i("multiplayer: the hero gives back ", back, " items the other player hasn't got");
      }
    }
  for(auto& [pid,c]:changes)
    session.changePlayerItems(pid, c.take, c.give);
  }

// host: puts down what another player has dropped where the player dropped it; the clients get it as an entity
void hostDrop(World& world, Npc& npc, const NetSession::PlayerItem& e) {
  if(!isItemInstance(world, e.instance)) {
    Log::e("multiplayer: unknown item ", e.instance, " dropped by ", npc.displayName());
    return;
    }
  if(!isInReach(npc, Vec3(e.x, e.y, e.z))) {
    Log::i("multiplayer: ", npc.displayName(), " dropped an item too far away");
    return;
    }
  world.addNetItem(e.instance, itemMatrix(e.x, e.y, e.z, e.axes), e.count, true, npc.handle().symbol_index());
  }

// what the other players did with items: on the host their takes and drops change the ground, and every world
// queues the animations on the players' characters until the playback reaches them
void receiveItems(NetSession& session, World& world) {
  // few are ever waiting: more are left from a character the host has replaced
  constexpr size_t MaxWaiting = 16;
  auto& ids = world.netEntities();
  for(auto& e:session.takeItems()) {
    Npc* npc = world.remotePlayer(e.playerId);
    if(npc==nullptr || ids.id(*npc)!=NetEntityId{e.entityId}) {
      if(session.isHost() && e.move==NetProtocol::ItemMove::Take)
        session.answerTake(e.playerId, {e.item, false});
      if(session.isHost() && e.move==NetProtocol::ItemMove::Loot)
        session.answerLoot(e.playerId, {e.item, e.instance, e.count, 0});
      continue;
      }
    if(session.isHost()) {
      if(e.move==NetProtocol::ItemMove::Take)
        session.answerTake(e.playerId, {e.item, hostTake(session, world, *npc, e)});
      else if(e.move==NetProtocol::ItemMove::Drop)
        hostDrop(world, *npc, e);
      else if(e.move==NetProtocol::ItemMove::Loot)
        session.answerLoot(e.playerId, hostLoot(session, world, *npc, e));
      }
    if(e.move==NetProtocol::ItemMove::Loot)
      continue; // nothing to see on the character
    for(auto& r:world.remotePlayers()) {
      if(r.npc!=npc)
        continue;
      if(r.items.size()>=MaxWaiting)
        r.items.pop_front();
      r.items.push_back(e);
      }
    }
  }

// client: the host's answers to the local hero's takes; a granted item goes into the hero's inventory
void receiveAnswers(NetSession& session, World& world) {
  auto& pl = *world.player();
  for(auto& a:session.takeAnswers()) {
    auto it = world.takeNetTake(a.item);
    if(it==nullptr)
      continue;
    if(!a.granted) {
      // gone, or still there if the host found the hero too far away: the ground is checked again
      world.setNetNpcsVersion(uint64_t(-1));
      continue;
      }
    if(it->isTorchBurn()) {
      pl.toggleTorch(); // a burning torch is taken into the hand, like in Npc::takeItem
      continue;
      }
    pl.addItem(std::move(it));
    }
  }

// the other player's character does with an item what the player did, the item's effect (Use) aside
void replayItem(World& world, Npc& npc, const NetSession::PlayerItem& e) {
  using M = NetProtocol::ItemMove;
  switch(e.move) {
    case M::Take:
      npc.netTakeItemAnim(Vec3(e.x, e.y, e.z));
      break;
    case M::Drop:
      if(e.flags & NetSession::PlayerItem::Animated)
        npc.netDropItemAnim();
      break;
    case M::Use:
      if(!isItemInstance(world, e.instance))
        Log::e("multiplayer: unknown item ", e.instance, " used by ", npc.displayName());
      else
        npc.netUseItem(e.instance);
      break;
    case M::Loot:
      break; // the host's alone, never relayed
    }
  }

// the other player's character does what the player did; on the host its blow or arrow deals the damage,
// on a client only the host's Hit does (Npc::isNetHit)
void replayAttack(World& world, Npc& npc, const NetSession::PlayerAttack& a) {
  Npc* target = a.target!=0 ? world.netEntities().npc(NetEntityId{a.target}) : nullptr;
  if(target==&npc)
    target = nullptr;
  npc.setTarget(target);

  using M = NetProtocol::AttackMove;
  if(a.move==M::Shoot) {
    // at the target where this world has it, as the player aimed at where its world had it (the arrow
    // is aimed at the target, Npc::shootBow); the bow may not be drawn here yet, the arrow flies anyway
    if(!npc.netShoot(target, Vec3(a.dx, a.dy, a.dz)))
      Log::i("multiplayer: shot of ", npc.displayName(), " missed: no bow or crossbow equipped");
    return;
    }
  if(a.move==M::Invest || a.move==M::Release || a.move==M::Cast) {
    if(!isItemInstance(world, a.spell)) {
      Log::e("multiplayer: unknown spell ", a.spell, " of ", npc.displayName());
      return;
      }
    // like a shot: the spell is cast even if it isn't drawn here yet, only the animations wait for it
    if(a.move==M::Invest)
      npc.netInvestSpell(a.spell);
    else if(a.move==M::Release)
      npc.netReleaseSpell(a.spell);
    else if(!npc.netCastSpell(a.spell, a.level, target, Vec3(a.dx, a.dy, a.dz)))
      Log::e("multiplayer: spell ", a.spell, " of ", npc.displayName(), " is not a rune or scroll");
    return;
    }

  const auto ws = npc.weaponState();
  if(ws!=WeaponState::Fist && ws!=WeaponState::W1H && ws!=WeaponState::W2H)
    return; // the weapon isn't drawn (yet): no blow
  switch(a.move) {
    case M::Swing:
      if(ws==WeaponState::Fist)
        npc.fistShoot(); else
        npc.swingSword();
      break;
    case M::SwingLeft:
      npc.swingSwordL();
      break;
    case M::SwingRight:
      npc.swingSwordR();
      break;
    case M::Parade:
      if(ws==WeaponState::Fist)
        npc.blockFist(); else
        npc.blockSword();
      break;
    case M::Finish:
      if(!npc.finishingMove()) {
        // diagnostics: which condition of Npc::canFinish/doAttack refused it on the host
        const char* why = target==nullptr               ? "no target" :
                          !target->isUnconscious()      ? "target not unconscious" :
                          ws!=WeaponState::W1H && ws!=WeaponState::W2H ? "no melee weapon drawn" :
                                                          "out of range or animation refused";
        const float dist = target!=nullptr ? npc.fightDistanceTo(*target).length() : 0.f;
        Log::i("multiplayer: finishing move of ", npc.displayName(), " missed: ", why,
               " (weapon state ", int(ws), ", distance ", int(dist), ")");
        }
      break;
    case M::Shoot:
    case M::Invest:
    case M::Release:
    case M::Cast:
      break;
    }
  }

// host: sends the hits in its world; client: plays the host's hits back
void syncHits(NetSession& session, World& world) {
  auto local = world.takeNetHits();
  if(session.isHost()) {
    for(auto& h:local)
      session.sendHit(world.netSync().world, h);
    return;
    }
  auto& ids = world.netEntities();
  for(auto& h:session.takeHits()) {
    Npc* target = ids.npc(NetEntityId{h.target});
    if(target==nullptr)
      continue; // not in this world (yet)
    Npc* attacker = h.attacker!=0 ? ids.npc(NetEntityId{h.attacker}) : nullptr;
    target->netTakeHit(attacker, h);
    }
  }

// host: sends the spells that have reached the other players' characters in its world to their players; client: the
// hero gets the ones that have reached it there (MP-33) and the host gets what this world's scripts did to the hit
// points or mana of the other players' characters
void syncMagic(NetSession& session, World& world) {
  auto& ids = world.netEntities();
  if(session.isHost()) {
    for(auto& m:world.takeNetMagic())
      for(auto& r:world.remotePlayers())
        if(ids.id(*r.npc)==NetEntityId{m.target})
          session.sendMagicHit(r.playerId, m);
    return;
    }
  for(auto& c:world.takeNetAttributeChanges())
    session.sendAttributeChange(c);
  Npc& hero = *world.player();
  for(auto& m:session.takeMagicHits()) {
    if(ids.id(hero)!=NetEntityId{m.target})
      continue; // the hero before a respawn, or in another world
    if(!world.script().isSpellId(m.spell)) {
      Log::e("multiplayer: unknown spell ", m.spell, " has reached the hero");
      continue;
      }
    Npc* attacker = m.attacker!=0 ? ids.npc(NetEntityId{m.attacker}) : nullptr;
    hero.netTakeMagic(attacker, m.spell);
    }
  }

// host: what the clients' scripts did to the hit points or mana of another player's character: a heal cast on it, the
// life a drain spell gives back to its caster (MP-33)
void receiveAttributeChanges(NetSession& session, World& world) {
  auto& ids = world.netEntities();
  auto& st  = world.netSync();
  for(auto& c:session.takeAttributeChanges()) {
    if(session.playerList().count(c.playerId)==0 || session.playerWorld(c.playerId)!=st.world)
      continue;
    Npc* npc = ids.npc(NetEntityId{c.target});
    if(npc==nullptr || !npc->isNetPlayer() || npc==world.remotePlayer(c.playerId))
      continue; // not a player's character, or the sender's own: that one's changes come with PlayerStatChange
    if(npc->isDead())
      continue;
    // hit points at 0 or below: the character dies in its tick (Npc::checkHealth)
    npc->changeAttribute(c.attribute==NetProtocol::Attribute::HitPoints ? ATR_HITPOINTS : ATR_MANA, c.value);
    }
  }

// shows or plays what the host's scripts showed or played for this player's character
void showNotice(const NetProtocol::ScriptNotice& n) {
  if(n.kind==NetProtocol::ScriptNotice::Kind::Sound) {
    Gothic::inst().emitGlobalSound(n.text);
    return;
    }
  auto& font = Resources::font(n.font, Resources::FontType::Normal, 1);
  Gothic::inst().onPrintScreen(n.text, n.x, n.y, n.time, font);
  }

// what the host's scripts showed or played for another player's character (the experience for its kill, MP-30) goes
// to that player, which shows and plays it as its own scripts would have
void syncNotices(NetSession& session, World& world) {
  if(session.isHost()) {
    for(auto& [pid,n]:world.takeNetNotices())
      session.sendNotice(pid, n);
    return;
    }
  for(auto& n:session.takeNotices())
    showNotice(n);
  }

// true when a world file of that name is there to be loaded
bool isWorldFile(std::string_view name) {
  const size_t cut = name.rfind('\\');
  if(cut!=std::string_view::npos)
    name = name.substr(cut+1);
  return !name.empty() && Resources::hasFile(name);
  }

// Passages between worlds (MP-31). A client asks the host when its hero walks into one; the host lets every player go
// once all of their characters are near the one at the passage, and tells them to gather otherwise. The host goes
// itself (as a passage would in singleplayer) and sends the clients after it as it attaches the new world
// (NetSession::attachWorld).
void syncPortals(NetSession& session, World& world) {
  auto& st = world.netSync();
  auto  portal = world.takeNetPortal();
  if(!session.isHost()) {
    const NetEntityId id = world.netEntities().id(*world.player());
    if(portal && id)
      session.sendPortal({0, id.value, st.world, portal->world, portal->wayPoint});
    return;
    }

  std::vector<NetSession::PlayerPortal> asked;
  if(portal)
    asked.push_back({session.playerId(), 0, st.world, portal->world, portal->wayPoint});
  for(auto& p:session.takePortals())
    if(p.world==st.world)
      asked.push_back(std::move(p));

  for(auto& p:asked) {
    if(st.leaving)
      return; // on the way already
    Npc* who = world.netPlayer(p.playerId);
    if(who==nullptr)
      continue;
    if(!isWorldFile(p.name)) {
      Log::e("multiplayer: no world ", p.name, " for ", who->displayName(), " to go to");
      continue;
      }
    std::vector<std::string_view> away;
    for(auto& [pid,name]:session.playerList()) {
      Npc* npc = world.netPlayer(pid);
      if(npc==nullptr || npc->qDistTo(*who)>NetWorldSync::PortalGather*NetWorldSync::PortalGather)
        away.push_back(name);
      }
    if(!away.empty()) {
      const uint64_t now = Application::tickCount();
      if(st.gatherToldAt!=0 && now-st.gatherToldAt<NetWorldSync::GatherNoticeMs)
        continue;
      st.gatherToldAt = now;
      std::string text = std::string(session.playerName(p.playerId)) + " waits at the passage: everybody has to come (";
      for(size_t i=0; i<away.size(); ++i) {
        if(i>0)
          text += ", ";
        text += away[i];
        }
      text += ")";
      NetProtocol::ScriptNotice n;
      n.kind = NetProtocol::ScriptNotice::Kind::Print;
      n.text = text.substr(0, NetProtocol::MaxNoticeLength);
      n.font = "FONT_OLD_10_WHITE.TGA";
      n.time = 3;
      for(auto& [pid,name]:session.playerList()) {
        if(pid==session.playerId())
          showNotice(n); else
          session.sendNotice(pid, n);
        }
      continue;
      }
    Log::i("multiplayer: everybody goes to ", p.name, " ", p.wayPoint);
    st.leaving = true;
    session.setArrival(p.wayPoint);
    world.netChangeWorld(p.name, p.wayPoint);
    }
  }

// the host owns the clock of the world, the clients take it over
void syncTime(NetSession& session, World& world) {
  if(session.isHost()) {
    session.setWorldTime(world.time().toInt());
    return;
    }
  if(auto t = session.takeWorldTime())
    world.setTime(gtime::fromInt(*t));
  }

// turning speed is measured over this long, ms
constexpr uint64_t TurnWindow = 100;

// animations of a player's movement which are replayed on its character, with aiming a bow; the rest
// (attacks, interactions, items, ...) is replayed by its own messages or belongs to the later parts
// of the synchronization
bool isMovementAnim(uint16_t a) {
  using A = AnimationSolver::Anim;
  switch(a) {
    case A::Idle:
    case A::Move:
    case A::MoveBack:
    case A::MoveL:
    case A::MoveR:
    case A::Fall:
    case A::FallDeep:
    case A::Jump:
    case A::JumpUpLow:
    case A::JumpUpMid:
    case A::JumpUp:
    case A::JumpHang:
    case A::SlideA:
    case A::SlideB:
    case A::AimBow:
      return true;
    }
  return false;
  }

// the loops a player keeps setting every frame, see PlayerMovement::implMove;
// the others play once and are started again only when the state switches to them
bool isMovementLoop(uint16_t a) {
  using A = AnimationSolver::Anim;
  return a==A::Idle || a==A::Move || a==A::MoveBack || a==A::MoveL || a==A::MoveR;
  }

// plays the animation of the state the character is in, as PlayerMovement does for the local hero
void applyAnim(World::RemotePlayer& r, const NetSession::PlayerState& s, float turnSpeed) {
  auto& npc = *r.npc;
  // in water the movement animations are the swimming and diving ones (MP-35)
  npc.netSetWalkMode(WalkBit(s.walkMode));
  npc.setDirectionY(s.pitch); // only while diving

  // standing still doesn't cut a blow short, like in PlayerMovement::implMove; while the player charges or
  // casts a spell (animations started by the spell, not by setAnim) its character keeps the spell's animation
  const auto bs      = BodyState(s.bodyState & BS_MAX);
  const bool blow    = s.anim==AnimationSolver::Anim::Idle && npc.isAttackAnim();
  const bool casting = bs==BS_CASTING;
  // likewise while it eats, drinks or picks something up: that animation is started by the item (MP-22)
  const bool item    = bs==BodyState(BS_ITEMINTERACT & BS_MAX) || bs==BS_TAKEITEM || bs==BS_DROPITEM;
  if(isMovementAnim(s.anim) && (s.anim!=r.anim || isMovementLoop(s.anim)) && !blow && !casting && !item)
    npc.setAnim(AnimationSolver::Anim(s.anim));
  r.anim = s.anim;

  // turning on the spot: 30 degrees per second, like PlayerMovement::setAnimRotate
  int turn = 0;
  if(s.anim==AnimationSolver::Anim::Idle && std::fabs(turnSpeed)>=30.f)
    turn = turnSpeed>0 ? -1 : 1;
  npc.setAnimRotate(turn);
  }

// the character holds a burning torch as long as its player's does (MP-35): lighting one is the use of the item,
// whose animation the copy replays (replayItem), but the light is Inventory::use's own doing, and putting it out or
// losing it in the water has no message of its own. Not while the character uses a mob: the events of its
// animations take the torch in and out of the hand like they do for the player's character
void applyTorch(Npc& npc, const NetSession::PlayerState& s) {
  if(!s.anims.empty() || npc.interactive()!=nullptr)
    return;
  npc.setTorch((s.flags & NetSession::PlayerState::Torch)!=0);
  }

// items a character wears or has in a weapon slot, which Inventory::use equips rather than uses
bool isEquippable(const Item& it) {
  const auto main = ItmFlags(it.mainFlag());
  const auto flag = ItmFlags(it.handle().flags);
  return (main & (ITM_CAT_NF | ITM_CAT_FF | ITM_CAT_RUNE | ITM_CAT_ARMOR))!=0 ||
         (flag & (ITM_SHIELD | ITM_BELT | ITM_AMULET | ITM_RING))!=0;
  }

// a weapon, rune or scroll in the hand of npc is put away before it is taken or another of its kind is equipped
void putAway(Npc& npc, const Item& it) {
  auto kind = [](const Item& i) { return ItmFlags(i.mainFlag()) & (ITM_CAT_NF | ITM_CAT_FF | ITM_CAT_RUNE); };
  const Item* active = npc.inventory().activeWeapon();
  if(active==&it || (active!=nullptr && kind(*active)!=0 && kind(*active)==kind(it)))
    npc.closeWeapon(true); // drawn again by applyWeapon, as the player's state says
  }

// gives the other player's character the items its player's has (MP-23): what it lacks is made by the scripts of this
// world from the instance, what the player no longer has goes, and what the player has equipped is equipped (without
// the requirements: the player could)
void applyInventory(World& world, Npc& npc, const std::vector<NetProtocol::InventoryItem>& items) {
  std::map<size_t,size_t> have;
  for(auto i = npc.inventory().iterator(Inventory::T_Inventory); i.isValid(); ++i)
    have[i->clsId()] += i.count();
  std::map<size_t,const NetProtocol::InventoryItem*> want;
  for(auto& e:items)
    want[e.instance] = &e;

  // what goes, first: an equipped item makes room for the one the player has in its place
  for(auto& [cls,count]:have) {
    Item* it = npc.getItem(cls);
    if(it==nullptr)
      continue;
    auto w = want.find(cls);
    if(w==want.end()) {
      putAway(npc, *it);
      npc.delItem(cls, uint32_t(count));
      continue;
      }
    auto& e = *w->second;
    if(it->isEquipped() && (!e.equipped || (e.slot!=0 && it->slot()!=e.slot))) {
      putAway(npc, *it);
      npc.unequipItem(cls);
      }
    if(e.count<count)
      npc.delItem(cls, uint32_t(count-e.count));
    else if(e.count>count)
      npc.addItem(cls, e.count-count);
    }

  for(auto& e:items) {
    if(have.count(e.instance)==0) {
      if(!isItemInstance(world, e.instance)) {
        Log::e("multiplayer: unknown item ", e.instance, " in the inventory of ", npc.displayName());
        continue;
        }
      npc.addItem(e.instance, e.count);
      }
    if(!e.equipped)
      continue;
    Item* it = npc.getItem(e.instance);
    if(it==nullptr || it->isEquipped() || !isEquippable(*it))
      continue;
    putAway(npc, *it);
    npc.useItem(e.instance, e.slot!=0 ? e.slot : uint8_t(Item::NSLOT), true);
    }
  }

// draws or puts away the weapon as the other player did; a switch can take a few frames (put the old
// weapon away, then draw the new one), and waits while the character can't switch, so it is repeated
// until the character is in the state. A spell is drawn when the character has its rune or scroll
// (applyInventory)
void applyWeapon(Npc& npc, WeaponState want, uint32_t spell) {
  const auto cur   = npc.weaponState();
  const bool melee = cur==WeaponState::W1H || cur==WeaponState::W2H;
  const bool bow   = cur==WeaponState::Bow || cur==WeaponState::CBow;
  switch(want) {
    case WeaponState::NoWeapon:
      if(cur!=WeaponState::NoWeapon)
        npc.closeWeapon(false);
      break;
    case WeaponState::Fist:
      if(cur!=WeaponState::Fist)
        npc.drawWeaponFist();
      break;
    case WeaponState::W1H:
    case WeaponState::W2H:
      if(melee || npc.currentMeleeWeapon()==nullptr)
        break; // without the weapon drawWeaponMelee would draw the fists again and again
      if(cur==WeaponState::Fist)
        npc.closeWeapon(false); // drawWeaponMelee takes the fists for a melee weapon
      else
        npc.drawWeaponMelee();
      break;
    case WeaponState::Bow:
    case WeaponState::CBow:
      if(!bow && npc.currentRangedWeapon()!=nullptr)
        npc.drawWeaponBow();
      break;
    case WeaponState::Mage: {
      auto* active = npc.inventory().activeWeapon();
      auto* it     = spell!=0 ? npc.getItem(spell) : nullptr;
      if(it==nullptr || !it->isSpellOrRune())
        break;
      if(cur==WeaponState::Mage && active!=nullptr && active->clsId()==spell)
        break;
      npc.drawSpell(it->spellId()); // puts another weapon away first, over a few frames
      break;
      }
    }
  }

// the character falls as its player's did, when the host's Hit hasn't felled it already, e.g. when
// only the player's own world has hurt it (a fall, drowning, npcs of its own until MP-19); an unconscious
// one gets up again once its player's has. Death is undone only by the host's respawn.
// Returns false while the character is down.
bool applyDown(World::RemotePlayer& r, const NetSession::PlayerState& s) {
  auto&      npc  = *r.npc;
  const auto bs   = BodyState(s.bodyState & BS_MAX);
  const bool was  = r.unconscious;
  r.unconscious   = bs==BS_UNCONSCIOUS; // no longer while getting up, see sendState
  if(bs==BS_DEAD)
    npc.netDown(true);
  else if(r.unconscious)
    npc.netDown(false);
  else if(was)
    npc.netStandUp(); // not merely a state from before the host's hit felled it: the player got up
  return !npc.isDown();
  }

// moves the other players' characters along the states received from their players,
// NetInterpolator::Delay behind, and plays their animations
void applyStates(NetSession& session, World& world) {
  auto&          ids = world.netEntities();
  const uint64_t now = Application::tickCount();
  for(auto& r:world.remotePlayers()) {
    const NetEntityId id = ids.id(*r.npc);
    if(auto* s = session.playerState(r.playerId); s!=nullptr && NetEntityId{s->entityId}==id) {
      if(auto last = r.motion.newest(); last!=nullptr && last->entityId!=s->entityId) {
        r.motion.clear(); // the host has replaced the character: forget the old one's way
        r.attacks.clear();
        r.items.clear();
        }
      r.motion.push(*s, now); // the same state again is ignored
      }

    NetInterpolator::Sample cur, before;
    if(!r.motion.sample(now, cur) || NetEntityId{cur.state->entityId}!=id)
      continue; // nothing yet, or the states of a character the host has replaced since
    r.motion.sample(now-TurnWindow, before);

    float turn = std::fmod(cur.rotation-before.rotation, 360.f);
    if(turn>180.f)
      turn -= 360.f;
    if(turn<-180.f)
      turn += 360.f;

    r.npc->setPosition(cur.x, cur.y, cur.z);
    r.npc->setDirection(cur.rotation);
    // the items the player had at the moment of its movement played back now
    int64_t t = 0;
    r.motion.playbackTime(now, t);
    if(auto inv = session.takeInventory(r.playerId, t); inv && NetEntityId{inv->entityId}==id) {
      r.inventory        = std::move(inv->items);
      r.inventoryApplied = false;
      }

    if(!applyDown(r, *cur.state)) {
      r.attacks.clear(); // blows the character was about to deal before it fell
      r.items.clear();
      // it has dropped its weapons (Npc::onNoHealth); up again, it gets the items its player still has
      r.inventoryApplied = false;
      continue;
      }
    applyWeapon(*r.npc, WeaponState(cur.state->weaponState), cur.state->spell);
    // using a mob (MP-24), the character plays the animations its player's plays; the mob itself follows the host's
    auto& anims = cur.state->anims;
    if(!anims.empty() || !r.anims.empty()) {
      r.npc->netPlayAnims(r.anims, anims, BodyState(cur.state->bodyState & BS_MAX));
      r.anims = anims;
      }
    if(anims.empty())
      applyAnim(r, *cur.state, turn*1000.f/float(TurnWindow)); else
      r.anim = cur.state->anim;
    applyTorch(*r.npc, *cur.state);

    // attacks at the moment of the player's movement they were started in, with its weapon drawn
    while(!r.attacks.empty() && int64_t(r.attacks.front().time)<=t) {
      replayAttack(world, *r.npc, r.attacks.front());
      r.attacks.pop_front();
      }
    while(!r.items.empty() && int64_t(r.items.front().time)<=t) {
      replayItem(world, *r.npc, r.items.front());
      r.items.pop_front();
      }
    // after them: a player sends its items after the arrow it has shot or the item it has used up in that frame,
    // which the copy has just shot or started using too (and anyway counts are the player's again next time)
    if(r.inventory && !r.inventoryApplied) {
      applyInventory(world, *r.npc, *r.inventory);
      r.inventoryApplied = true;
      }
    }
  }

using Stats = NetProtocol::Stats;

template<class F>
Stats combine(const Stats& a, const Stats& b, F f) {
  Stats r;
  for(size_t i=0; i<r.attributes.size(); ++i)
    r.attributes[i] = f(a.attributes[i], b.attributes[i]);
  for(size_t i=0; i<r.protection.size(); ++i)
    r.protection[i] = f(a.protection[i], b.protection[i]);
  for(size_t i=0; i<r.hitChance.size(); ++i)
    r.hitChance[i] = f(a.hitChance[i], b.hitChance[i]);
  r.level   = f(a.level,   b.level);
  r.exp     = f(a.exp,     b.exp);
  r.expNext = f(a.expNext, b.expNext);
  r.lp      = f(a.lp,      b.lp);
  return r;
  }

// wrapping arithmetic: the values come from the network
Stats operator + (const Stats& a, const Stats& b) {
  return combine(a, b, [](int32_t x, int32_t y) { return int32_t(uint32_t(x)+uint32_t(y)); });
  }

Stats operator - (const Stats& a, const Stats& b) {
  return combine(a, b, [](int32_t x, int32_t y) { return int32_t(uint32_t(x)-uint32_t(y)); });
  }

// hit points and mana within their maximums; hit points may stay at 0 or below, for checkHealth to kill
void clampStats(Stats& s) {
  auto& a = s.attributes;
  a[ATR_HITPOINTSMAX] = std::max(a[ATR_HITPOINTSMAX], 1);
  a[ATR_HITPOINTS]    = std::min(a[ATR_HITPOINTS], a[ATR_HITPOINTSMAX]);
  a[ATR_MANAMAX]      = std::max(a[ATR_MANAMAX], 0);
  a[ATR_MANA]         = std::clamp(a[ATR_MANA], 0, a[ATR_MANAMAX]);
  }

// client: reports what the hero's own world has changed in its stats since the last frame: an item's effect, a fall,
// the mana of a spell; not what putting items on and off did (the host's copy does that itself), nor what came from
// the host (takeOwnStats)
void sendStatChanges(NetSession& session, World& world) {
  Npc&              hero = *world.player();
  const NetEntityId id   = world.netEntities().id(hero);
  const Stats       shift = world.takeNetStatShift();
  auto&             st   = world.netSync();
  if(!id)
    return;
  Stats cur;
  hero.netStats(cur);
  if(st.ownEntity!=id.value) {
    // another character (respawned, or a new world): nothing the host still has to apply
    st.ownEntity   = id.value;
    st.ownPending.clear();
    st.ownExpected = cur;
    return;
    }
  const Stats delta = cur - st.ownExpected - shift;
  st.ownExpected = cur;
  if(delta==Stats())
    return;
  NetProtocol::PlayerStatChange c;
  c.entityId = id.value;
  c.seq      = session.nextStatChangeSeq(); // grows for the whole session: the host acknowledges by it
  c.delta    = delta;
  if(session.sendStatChange(c))
    st.ownPending.push_back(c);
  }

// client: takes the stats of the hero over from the host, with the changes the host hasn't applied yet on top; the
// stats of the other players' characters as the host has them
void receiveStats(NetSession& session, World& world) {
  auto& ids  = world.netEntities();
  Npc&  hero = *world.player();
  auto& st   = world.netSync();
  if(st.ownEntity!=0 && ids.id(hero)==NetEntityId{st.ownEntity}) {
    if(auto s = session.takeOwnStats(); s && s->entityId==st.ownEntity) {
      while(!st.ownPending.empty() && int32_t(s->ack-st.ownPending.front().seq)>=0)
        st.ownPending.pop_front();
      Stats want = s->stats;
      for(auto& c:st.ownPending)
        want = want + c.delta;
      clampStats(want);
      // a hero down keeps its hit points: it got up or died by the host's word (Hit, PlayerSpawn), not by these
      if(hero.isDown())
        want.attributes[ATR_HITPOINTS] = hero.attribute(ATR_HITPOINTS);
      hero.setNetStats(want);
      }
    // whatever the host did to the hero this frame (hits, respawn, these stats) is not the hero's world's own change
    hero.netStats(st.ownExpected);
    world.takeNetStatShift();
    }

  // the copies take new stats over as they come; in between they keep their hit points and mana (a Hit has come
  // before the stats that follow from it) but not what putting items on and off has done to them (on_equip)
  const bool fresh = st.statsSeen!=session.statsVersion();
  st.statsSeen = session.statsVersion();
  for(auto& r:world.remotePlayers()) {
    auto* s = session.playerStats(r.playerId);
    if(s==nullptr || ids.id(*r.npc)!=NetEntityId{s->entityId})
      continue;
    Stats cur, want = s->stats;
    r.npc->netStats(cur);
    if(!fresh) {
      want.attributes[ATR_HITPOINTS] = std::min(cur.attributes[ATR_HITPOINTS], want.attributes[ATR_HITPOINTSMAX]);
      want.attributes[ATR_MANA]      = std::min(cur.attributes[ATR_MANA],      want.attributes[ATR_MANAMAX]);
      }
    if(cur!=want)
      r.npc->setNetStats(want);
    }
  }

// host: the latest change of the stats of each player's character applied, for PlayerStats::ack
std::map<uint32_t,uint32_t>& statAcks(const NetSession& session, World& world) {
  auto& acks = world.netSync().statAcks;
  std::erase_if(acks, [&session](auto& a){ return session.playerList().count(a.first)==0; });
  return acks;
  }

// host: applies the changes the clients' worlds have made to the stats of their characters, and acknowledges them
void receiveStatChanges(NetSession& session, World& world) {
  auto& ids  = world.netEntities();
  auto& acks = statAcks(session, world);
  for(auto& c:session.takeStatChanges()) {
    if(session.playerList().count(c.playerId)==0)
      continue;
    acks[c.playerId] = c.seq; // a change for a character respawned since is dropped, but answered all the same
    Npc* npc = world.remotePlayer(c.playerId);
    if(npc==nullptr || ids.id(*npc)!=NetEntityId{c.entityId})
      continue;
    Stats s;
    npc->netStats(s);
    Stats next = s + c.delta;
    clampStats(next);
    if(npc->isDead())
      next.attributes[ATR_HITPOINTS] = s.attributes[ATR_HITPOINTS];
    npc->setNetStats(next); // hit points at 0 or below: the copy dies in its tick (Npc::checkHealth), with a Hit
    }
  }

// host: the stats of every player's character in its world, its own hero's too
void sendStats(NetSession& session, World& world) {
  auto& ids  = world.netEntities();
  auto& acks = statAcks(session, world);
  for(auto& [pid,name]:session.playerList()) {
    Npc* npc = pid==session.playerId() ? world.player() : world.remotePlayer(pid);
    if(npc==nullptr)
      continue;
    const NetEntityId id = ids.id(*npc);
    if(!id)
      continue;
    NetSession::PlayerStats ps;
    ps.playerId = pid;
    ps.entityId = id.value;
    if(auto a = acks.find(pid); a!=acks.end())
      ps.ack = a->second;
    npc->netStats(ps.stats);
    clampStats(ps.stats);
    ps.stats.attributes[ATR_HITPOINTS] = std::max(ps.stats.attributes[ATR_HITPOINTS], 0);
    session.setStats(ps);
    }
  }

}

void NetWorldSync::tick(NetSession* session, World& world) {
  const bool online = session!=nullptr && session->state()==NetSession::State::Online;

  auto& st = world.netSync();
  if(st.session!=session) {
    st = State(); // another session: nothing kept from the last one applies
    st.session = session;
    }
  if(online && st.world==NetProtocol::NoWorld)
    st.world = session->attachWorld(world.name());

  std::vector<uint32_t> gone;
  for(auto& r:world.remotePlayers())
    if(!online || session->playerList().count(r.playerId)==0 || r.playerId==session->playerId() ||
       session->playerWorld(r.playerId)!=st.world)
      gone.push_back(r.playerId);
  for(auto id:gone)
    world.removeRemotePlayer(id);

  if(!online || world.player()==nullptr) {
    world.takeNetPortal(); // nobody to ask
    world.takeNetHits(); // nobody to send them to
    world.takeNetNotices();
    world.takeNetMagic();
    world.takeNetItemChanges();
    world.takeNetAttributeChanges();
    world.takeNetSummons();
    world.takeNetStatShift();
    world.takeNetItemEvents();
    world.takeNetMobEvents();
    world.clearNetTakes();
    return;
    }
  if(session->isHost()) {
    tickHost(*session, world);
    receiveStatChanges(*session, world);
    receiveAttributeChanges(*session, world);
    receiveItems(*session, world); // before sendEntities: the items taken go out with it
    receiveSummons(*session, world); // likewise the creatures summoned
    sendEntities(*session, world);
    sendNpcStates(*session, world);
    sendNpcAttacks(*session, world);
    receivePlayerMobs(*session, world); // before sendMobs: the players' changes go out with it
    sendItemChanges(*session, world); // before the check: the inventories on their way lose what is taken
    checkInventories(*session, world); // after the takes: what they gave may be in the inventories
    sendMobs(*session, world);
    sendMovers(*session, world);
    } else {
    sendStatChanges(*session, world); // first: what follows comes from the host
    tickClient(*session, world);
    receiveInventoryChanges(*session, world); // before sendInventory: it tells the host they are applied
    receiveAnswers(*session, world);
    receiveLootAnswers(*session, world);
    receiveNpcs(*session, world);
    sendSummons(*session, world);
    receiveNpcStates(*session, world);
    receiveNpcAttacks(*session, world);
    applyNpcStates(world);
    receiveItems(*session, world);
    sendMobUse(*session, world); // before receiveMobs: what the host sends back isn't taken for the hero's own
    receiveMobs(*session, world);
    receiveMobAnswers(*session, world);
    receiveMovers(*session, world);
    }
  sendItems  (*session, world);
  sendInventory(*session, world);
  syncTime   (*session, world);
  sendState  (*session, world);
  sendAttacks(*session, world);
  receiveAttacks(*session, world);
  applyStates(*session, world);
  syncHits   (*session, world);
  syncMagic  (*session, world);
  // after the hits: a client gets the hit points of a Hit, then the stats that follow from it
  if(session->isHost())
    sendStats(*session, world); else
    receiveStats(*session, world);
  syncNotices(*session, world);
  syncPortals(*session, world);
  }
