#include "netsession.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <utility>

using namespace NetProtocol;

namespace {

// a client gives up when it isn't welcomed by then (ENet alone would keep trying for ~30 s)
constexpr uint64_t ConnectTimeoutMs = 5000;

uint64_t nowMs() {
  using namespace std::chrono;
  return uint64_t(duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count());
  }

// the npc has moved or does something else than when it was last sent
bool npcChanged(const NpcState& a, const NpcState& b) {
  constexpr float Move = 1.f;   // cm
  constexpr float Turn = 0.5f;  // degrees
  float turn = std::fabs(std::fmod(a.rotation-b.rotation, 360.f));
  if(turn>180.f)
    turn = 360.f-turn;
  return std::fabs(a.x-b.x)>Move || std::fabs(a.y-b.y)>Move || std::fabs(a.z-b.z)>Move || turn>Turn ||
         a.bodyState!=b.bodyState || a.hp!=b.hp || a.walkMode!=b.walkMode || a.weaponState!=b.weaponState ||
         a.spell!=b.spell || a.anims!=b.anims;
  }

// bytes of one npc in an NpcStates packet
size_t npcStateSize(const NpcState& n) {
  size_t sz = 4*8 + 3;
  for(size_t i=0; i<n.anims.size() && i<MaxNpcAnims; ++i)
    sz += 2 + std::min(n.anims[i].size(), MaxAnimNameLength);
  return sz;
  }

// chat comes from other players: keep it on one line
std::string sanitize(std::string_view text) {
  std::string ret(text.substr(0, MaxChatLength));
  for(auto& c:ret)
    if(uint8_t(c)<0x20 || c==0x7F)
      c = ' ';
  return ret;
  }

}

NetSession::NetSession(bool server, std::string_view name)
  :server(server), name(name.substr(0, MaxNameLength)), startTime(nowMs()) {
  }

NetSession::~NetSession() {
  net.close();
  }

std::unique_ptr<NetSession> NetSession::host(uint16_t port, std::string_view name, std::string_view world) {
  std::unique_ptr<NetSession> s(new NetSession(true, name));
  if(!s->net.host(port, MaxPlayers-1))
    return nullptr;
  s->curWorld  = ++s->lastWorld;
  s->worlds[s->curWorld].name = std::string(world.substr(0, MaxWorldLength));
  s->st    = State::Online;
  s->self  = HostPlayer;
  s->players[HostPlayer] = s->name;
  return s;
  }

std::unique_ptr<NetSession> NetSession::connect(std::string_view hostName, uint16_t port, std::string_view name) {
  std::unique_ptr<NetSession> s(new NetSession(false, name));
  s->hostPeer = s->net.connect(std::string(hostName), port);
  if(s->hostPeer==NetTransport::InvalidPeer)
    return nullptr;
  return s;
  }

std::string_view NetSession::playerName(PlayerId id) const {
  auto it = players.find(id);
  if(it==players.end())
    return {};
  return it->second;
  }

auto NetSession::worldName(WorldId id) const -> std::string_view {
  auto it = worlds.find(id);
  if(it==worlds.end())
    return {};
  return it->second.name;
  }

NetSession::WorldId NetSession::attachWorld(std::string_view name) {
  if(!server)
    return curWorld;
  const std::string wname(name.substr(0, MaxWorldLength));
  if(!std::exchange(curAttached, true)) {
    // the world the session was created for, loaded now; under the name the game has for it
    auto& w = worlds[curWorld];
    if(!wname.empty() && w.name!=wname) {
      w.name = wname;
      sendOthers(NetTransport::InvalidPeer, WorldInfo{curWorld, wname});
      }
    return curWorld;
    }
  // one world at a time for now: the previous one is gone, with the characters in it; the players' characters are
  // spawned again in the new one, as before there were world ids
  worlds.erase(curWorld);
  avatars.clear();
  if(++lastWorld==NoWorld)
    ++lastWorld;
  curWorld = lastWorld;
  auto& next = worlds[curWorld];
  next.name    = wname.empty() ? std::string("?") : wname;
  next.arrival = std::exchange(nextArrival, std::string());
  npcSent.clear();
  states.clear(); // where the characters were in the old world
  sendOthers(NetTransport::InvalidPeer, ChangeWorld{curWorld, next.name, next.arrival});
  return curWorld;
  }

bool NetSession::sendPortal(const PlayerPortal& p) {
  const uint64_t now = nowMs();
  if(server || st!=State::Online || p.entityId==0 || p.name.empty())
    return false;
  if(portalSentAt!=0 && now-portalSentAt<PortalIntervalMs)
    return false;
  portalSentAt = now;
  PlayerPortal msg = p;
  msg.playerId = self;
  send(hostPeer, msg);
  return true;
  }

auto NetSession::takePortals() -> std::vector<PlayerPortal> {
  return std::exchange(portals, {});
  }

void NetSession::setArrival(std::string_view wayPoint) {
  if(server)
    nextArrival = std::string(wayPoint.substr(0, MaxWayPointLength));
  }

auto NetSession::arrival(WorldId w) const -> std::string_view {
  auto it = worlds.find(w);
  if(it==worlds.end())
    return {};
  return it->second.arrival;
  }

auto NetSession::takeWorldChange() -> std::optional<ChangeWorld> {
  return std::exchange(worldChange, std::nullopt);
  }

NetSession::WorldId NetSession::playerWorld(PlayerId id) const {
  auto it = avatars.find(id);
  if(it!=avatars.end() && it->second.world!=NoWorld)
    return it->second.world;
  return (server || id==self) ? curWorld : NoWorld;
  }

auto NetSession::entities(WorldId w) const -> const std::map<uint32_t,Entity>& {
  static const std::map<uint32_t,Entity> none;
  auto it = worlds.find(w);
  return it==worlds.end() ? none : it->second.entities;
  }

auto NetSession::mobs(WorldId w) const -> const std::map<uint32_t,MobState>& {
  static const std::map<uint32_t,MobState> none;
  auto it = worlds.find(w);
  return it==worlds.end() ? none : it->second.mobs;
  }

auto NetSession::avatar(PlayerId id) const -> const Avatar* {
  auto it = avatars.find(id);
  if(it==avatars.end())
    return nullptr;
  return &it->second;
  }

void NetSession::setAvatar(const Avatar& a) {
  if(!server || players.count(a.playerId)==0 || a.entityId==0)
    return;
  Avatar next = a;
  if(next.world==NoWorld)
    next.world = curWorld;
  auto it = avatars.find(a.playerId);
  if(it!=avatars.end() && it->second.entityId==next.entityId && it->second.world==next.world)
    return; // already known to everyone; movement is not sent here
  if(it!=avatars.end() && it->second.world!=next.world)
    npcSent.erase(a.playerId); // what its player had of the npcs of the old world is no news in the new one
  avatars[a.playerId] = next;
  sendOthers(NetTransport::InvalidPeer, next);
  }

bool NetSession::sendPlayerState(const PlayerState& s) {
  const uint64_t now = nowMs();
  if(st!=State::Online || s.entityId==0 || (stateSeq!=0 && now-stateSent<StateIntervalMs))
    return false;
  PlayerState msg = s;
  msg.playerId = self;
  msg.seq      = ++stateSeq;
  msg.time     = uint32_t(now-startTime);
  stateSent    = now;
  // lost states aren't resent: the next one replaces them anyway
  if(server)
    sendWorld(playerWorld(self), NetTransport::InvalidPeer, msg, NetTransport::Unreliable); else
    send(hostPeer, msg, NetTransport::Unreliable);
  return true;
  }

auto NetSession::playerState(PlayerId id) const -> const PlayerState* {
  auto it = states.find(id);
  if(it==states.end())
    return nullptr;
  return &it->second;
  }

void NetSession::onPlayerState(PlayerId from, PlayerState s, NetTransport::PeerId peer) {
  if(from==self || players.count(from)==0)
    return;
  s.playerId = from;
  auto it = states.find(from);
  // the unreliable channel may reorder, and the host relays: keep only newer states
  if(it!=states.end() && int32_t(s.seq - it->second.seq)<=0)
    return;
  states[from] = s;
  if(server)
    sendWorld(playerWorld(from), peer, s, NetTransport::Unreliable);
  }

bool NetSession::sendAttack(const PlayerAttack& a) {
  if(st!=State::Online || a.entityId==0)
    return false;
  PlayerAttack msg = a;
  msg.playerId = self;
  msg.time     = uint32_t(nowMs()-startTime);
  if(server)
    sendWorld(playerWorld(self), NetTransport::InvalidPeer, msg); else
    send(hostPeer, msg);
  return true;
  }

auto NetSession::takeAttacks() -> std::vector<PlayerAttack> {
  return std::exchange(attacks, {});
  }

void NetSession::onAttack(PlayerId from, PlayerAttack a, NetTransport::PeerId peer) {
  if(from==self || players.count(from)==0)
    return;
  if(server) {
    // a player attacks only with its own character
    auto it = avatars.find(from);
    if(it==avatars.end() || it->second.entityId!=a.entityId)
      return;
    }
  a.playerId = from;
  if(attacks.size()<MaxPending)
    attacks.push_back(a);
  if(server)
    sendWorld(playerWorld(from), peer, a);
  }

bool NetSession::sendItem(const PlayerItem& e) {
  if(st!=State::Online || e.entityId==0)
    return false;
  PlayerItem msg = e;
  msg.playerId = self;
  msg.time     = uint32_t(nowMs()-startTime);
  if(server)
    sendWorld(playerWorld(self), NetTransport::InvalidPeer, msg); else
    send(hostPeer, msg);
  return true;
  }

auto NetSession::takeItems() -> std::vector<PlayerItem> {
  return std::exchange(itemEvents, {});
  }

void NetSession::onItem(PlayerId from, PlayerItem e, NetTransport::PeerId peer) {
  if(from==self || players.count(from)==0)
    return;
  if(server) {
    // a player acts only with its own character
    auto it = avatars.find(from);
    if(it==avatars.end() || it->second.entityId!=e.entityId)
      return;
    }
  e.playerId = from;
  if(server && e.move==ItemMove::Drop) {
    // only once the character is known to have it (MP-36)
    auto& c = invChecks[from];
    if(c.pending.size()>=MaxPendingChecks)
      c.pending.pop_front();
    c.pending.push_back({e, peer});
    return;
    }
  relayItem(from, e, peer);
  }

void NetSession::relayItem(PlayerId from, const PlayerItem& e, NetTransport::PeerId peer) {
  if(itemEvents.size()<MaxPending)
    itemEvents.push_back(e);
  if(server && e.move!=ItemMove::Loot)
    sendWorld(playerWorld(from), peer, e); // a Loot is for the host alone
  }

bool NetSession::sendInventory(const PlayerInventory& inv) {
  const uint64_t now = nowMs();
  if(st!=State::Online || inv.entityId==0)
    return false;
  if(inventorySent && inventorySent->entityId==inv.entityId && inventorySent->items==inv.items &&
     inventorySent->changeSeq==changeApplied)
    return false;
  if(inventorySent && now-inventorySentAt<InventoryIntervalMs)
    return false;
  PlayerInventory msg = inv;
  msg.playerId    = self;
  msg.time        = uint32_t(now-startTime);
  msg.changeSeq      = changeApplied;
  inventorySent   = msg;
  inventorySentAt = now;
  if(server) {
    latestInventory[self] = msg;
    sendOthers(NetTransport::InvalidPeer, msg);
    } else {
    send(hostPeer, msg);
    }
  return true;
  }

auto NetSession::takeInventory(PlayerId id, int64_t upTo) -> std::optional<PlayerInventory> {
  auto it = inventories.find(id);
  if(it==inventories.end())
    return std::nullopt;
  std::optional<PlayerInventory> ret;
  auto& q = it->second;
  while(!q.empty() && int64_t(q.front().time)<=upTo) {
    ret = std::move(q.front());
    q.pop_front();
    }
  return ret;
  }

void NetSession::onInventory(PlayerId from, PlayerInventory inv, NetTransport::PeerId peer) {
  if(from==self || players.count(from)==0)
    return;
  if(server) {
    // a player sends only its own character's
    auto it = avatars.find(from);
    if(it==avatars.end() || it->second.entityId!=inv.entityId)
      return;
    }
  inv.playerId = from;
  if(server) {
    // checked first (MP-36)
    auto& c = invChecks[from];
    if(c.pending.size()>=MaxPendingChecks)
      c.pending.pop_front();
    c.pending.push_back({std::move(inv), peer});
    return;
    }
  acceptInventory(from, std::move(inv), peer);
  }

void NetSession::acceptInventory(PlayerId from, PlayerInventory inv, NetTransport::PeerId peer) {
  if(server)
    latestInventory[from] = inv;
  auto& q = inventories[from];
  if(q.size()>=MaxPendingInventories)
    q.pop_front();
  q.push_back(inv);
  if(server)
    sendOthers(peer, inv);
  }

void NetSession::setFirstInventory(PlayerId pid, const std::vector<ItemCount>& items) {
  if(!server || pid==self || players.count(pid)==0)
    return;
  auto& c = invChecks[pid];
  if(c.known)
    return;
  c.known = true;
  c.have.clear();
  for(auto& it:items)
    if(it.count>0)
      c.have[it.instance] = std::min(c.have[it.instance]+it.count, MaxInventoryCount);
  }

void NetSession::setHandItems(std::vector<uint32_t> instances) {
  handItems = std::move(instances);
  }

void NetSession::grantItems(PlayerId pid, uint32_t instance, uint32_t count) {
  if(!server || pid==self || count==0 || players.count(pid)==0)
    return;
  auto& g = invChecks[pid].granted[instance];
  g = std::min<uint64_t>(g+count, MaxInventoryCount);
  }

bool NetSession::spendItems(PlayerId pid, uint32_t instance, uint32_t count) {
  if(std::find(handItems.begin(), handItems.end(), instance)!=handItems.end())
    return true;
  auto& c = invChecks[pid];
  auto  h = c.have.find(instance);
  auto  g = c.granted.find(instance);
  const uint64_t have    = h==c.have.end()    ? 0 : h->second;
  const uint64_t granted = g==c.granted.end() ? 0 : g->second;
  if(have+granted<count)
    return false;
  // what came last goes first: the inventory that has it may still be on its way
  const uint64_t fromGranted = std::min<uint64_t>(granted, count);
  if(fromGranted>0) {
    g->second -= fromGranted;
    if(g->second==0)
      c.granted.erase(g);
    }
  if(count>fromGranted) {
    h->second -= uint32_t(count-fromGranted);
    if(h->second==0)
      c.have.erase(h);
    }
  return true;
  }

auto NetSession::changePlayerItems(PlayerId pid, const std::vector<ItemCount>& take,
                                   const std::vector<ItemCount>& give) -> std::vector<ItemCount> {
  std::vector<ItemCount> taken;
  if(!server || pid==self || players.count(pid)==0)
    return taken;
  std::map<uint32_t,uint64_t> tk, gv;
  for(auto& it:take)
    if(it.count>0 && it.instance!=0)
      tk[it.instance] += it.count;
  for(auto& it:give)
    if(it.count>0 && it.instance!=0)
      gv[it.instance] += it.count;

  auto& c = invChecks[pid];
  for(auto& [instance,count]:tk) {
    auto h = c.have.find(instance);
    auto g = c.granted.find(instance);
    const uint64_t have    = h==c.have.end()    ? 0 : h->second;
    const uint64_t granted = g==c.granted.end() ? 0 : g->second;
    const uint32_t n       = uint32_t(std::min<uint64_t>({count, have+granted, MaxInventoryCount}));
    if(n==0)
      continue;
    // the same order as spendItems; a hand item (spendItems lets those pass) is in the ledger like any other here
    const uint64_t fromGranted = std::min<uint64_t>(granted, n);
    if(fromGranted>0) {
      g->second -= fromGranted;
      if(g->second==0)
        c.granted.erase(g);
      }
    if(n>fromGranted) {
      h->second -= uint32_t(n-fromGranted);
      if(h->second==0)
        c.have.erase(h);
      }
    taken.push_back({instance, n});
    }

  InventoryChange change;
  change.removed = taken;
  for(auto& [instance,count]:gv) {
    const uint32_t n = uint32_t(std::min<uint64_t>(count, MaxInventoryCount));
    grantItems(pid, instance, n);
    change.added.push_back({instance, n});
    }
  if(!change.removed.empty() || !change.added.empty())
    sendChange(pid, std::move(change));
  return taken;
  }

void NetSession::sendChange(PlayerId pid, InventoryChange change) {
  // every change gets a seq of its own: the inventories sent before the player applies it are cut without another one
  auto& c = invChecks[pid];
  if(++c.changeSent==0)
    ++c.changeSent;
  change.seq = c.changeSent;
  if(auto peer = peerOf(pid); peer!=NetTransport::InvalidPeer)
    send(peer, change);
  }

auto NetSession::peerOf(PlayerId pid) const -> NetTransport::PeerId {
  for(auto& [peer,id]:peers)
    if(id==pid && pid!=NoPlayer)
      return peer;
  return NetTransport::InvalidPeer;
  }

auto NetSession::checkInventories() -> std::vector<Refused> {
  std::vector<Refused> refused;
  if(!server)
    return refused;
  std::erase_if(invChecks, [this](auto& c){ return players.count(c.first)==0; });
  for(auto& [pid,c]:invChecks)
    checkPending(pid, refused);
  return refused;
  }

void NetSession::checkPending(PlayerId pid, std::vector<Refused>& refused) {
  auto& c = invChecks[pid];
  if(!c.known)
    return; // its character isn't in the host's world yet: nothing to check against
  for(auto& p:std::exchange(c.pending, {})) {
    if(auto e = std::get_if<PlayerItem>(&p.msg)) {
      if(spendItems(pid, e->instance, e->count))
        relayItem(pid, *e, p.peer); else
        refused.push_back({pid, {e->instance, e->count}});
      continue;
      }
    if(auto e = std::get_if<PlayerMob>(&p.msg)) {
      if(!spendItems(pid, e->instance, e->count)) {
        refused.push_back({pid, {e->instance, e->count}});
        continue;
        }
      if(mobEvents.size()<MaxPending)
        mobEvents.push_back(*e);
      continue;
      }

    // as many of every item as the character had, and as it has been given since; the rest it can't have
    auto& inv = std::get<PlayerInventory>(p.msg);
    std::map<uint32_t,uint32_t> have;
    std::vector<ItemCount>      excess;
    std::vector<InventoryItem>  items;
    for(auto& it:inv.items) {
      auto h = c.have.find(it.instance);
      auto g = c.granted.find(it.instance);
      const uint64_t had     = h==c.have.end()    ? 0 : h->second;
      const uint64_t granted = g==c.granted.end() ? 0 : g->second;
      const uint32_t n       = uint32_t(std::min<uint64_t>(it.count, had+granted));
      if(n>had) {
        g->second -= (n-had);
        if(g->second==0)
          c.granted.erase(g);
        }
      if(n<it.count)
        excess.push_back({it.instance, it.count-n});
      if(n==0)
        continue;
      InventoryItem keep = it;
      keep.count = n;
      items.push_back(keep);
      have[it.instance] = n;
      }
    c.have    = std::move(have);
    inv.items = std::move(items);
    for(auto& e:excess)
      refused.push_back({pid, e});
    // a change the player hasn't applied yet takes these away too
    if(!excess.empty() && inv.changeSeq==c.changeSent)
      sendChange(pid, InventoryChange{0, std::move(excess), {}});
    acceptInventory(pid, std::move(inv), p.peer);
    }
  }

auto NetSession::takeInventoryChanges() -> std::vector<InventoryChange> {
  auto ret = std::exchange(invChanges, {});
  for(auto& f:ret)
    changeApplied = f.seq;
  return ret;
  }

void NetSession::answerLoot(PlayerId pid, const LootTaken& answer) {
  if(!server || answer.npc==0)
    return;
  if(auto peer = peerOf(pid); peer!=NetTransport::InvalidPeer)
    send(peer, answer);
  }

auto NetSession::takeLootAnswers() -> std::vector<LootTaken> {
  return std::exchange(lootAnswers, {});
  }

void NetSession::setStats(const PlayerStats& s) {
  if(!server || players.count(s.playerId)==0 || s.entityId==0)
    return;
  statsMap[s.playerId] = s;
  if(st!=State::Online)
    return;
  const uint64_t now  = nowMs();
  auto           sent = statsSent.find(s.playerId);
  if(sent!=statsSent.end() && (sent->second.first==s || now-sent->second.second<StatsIntervalMs))
    return;
  statsSent[s.playerId] = {s, now};
  sendOthers(NetTransport::InvalidPeer, s);
  }

auto NetSession::playerStats(PlayerId id) const -> const PlayerStats* {
  auto it = statsMap.find(id);
  return it==statsMap.end() ? nullptr : &it->second;
  }

auto NetSession::takeOwnStats() -> std::optional<PlayerStats> {
  return std::exchange(ownStats, std::nullopt);
  }

bool NetSession::sendStatChange(const PlayerStatChange& c) {
  if(server || st!=State::Online || c.entityId==0 || c.seq==0)
    return false;
  PlayerStatChange msg = c;
  msg.playerId = self;
  send(hostPeer, msg);
  return true;
  }

uint32_t NetSession::nextStatChangeSeq() {
  if(++statSeq==0)
    ++statSeq;
  return statSeq;
  }

auto NetSession::takeStatChanges() -> std::vector<PlayerStatChange> {
  return std::exchange(statChanges, {});
  }

void NetSession::answerTake(PlayerId pid, const ItemTaken& answer) {
  if(!server || answer.item==0)
    return;
  for(auto& [peer,id]:peers)
    if(id==pid && pid!=NoPlayer)
      send(peer, answer);
  }

auto NetSession::takeAnswers() -> std::vector<ItemTaken> {
  return std::exchange(answers, {});
  }

void NetSession::setMob(const MobState& m) {
  if(!server)
    return;
  auto w = worlds.find(m.world);
  if(w==worlds.end())
    return;
  auto& mobMap = w->second.mobs;
  MobState keep = m;
  keep.trigger = MobTrigger::None;
  keep.by      = 0;
  auto it = mobMap.find(m.mob);
  const bool same = it!=mobMap.end() && it->second==keep;
  if(same && m.trigger==MobTrigger::None)
    return;
  mobMap[m.mob] = std::move(keep);
  if(st==State::Online)
    sendWorld(m.world, NetTransport::InvalidPeer, m);
  }

void NetSession::setMover(const MoverState& m) {
  if(!server)
    return;
  auto w = worlds.find(m.world);
  if(w==worlds.end())
    return;
  auto it = w->second.movers.find(m.mover);
  if(it!=w->second.movers.end() && it->second==m)
    return;
  w->second.movers[m.mover] = m;
  if(st==State::Online)
    sendWorld(m.world, NetTransport::InvalidPeer, m);
  }

auto NetSession::movers(WorldId w) const -> const std::map<uint32_t,MoverState>& {
  static const std::map<uint32_t,MoverState> none;
  auto it = worlds.find(w);
  return it==worlds.end() ? none : it->second.movers;
  }

auto NetSession::takeMoverChanges() -> std::vector<MoverState> {
  return std::exchange(moverChanges, {});
  }

auto NetSession::takeMobChanges() -> std::vector<MobState> {
  return std::exchange(mobChanges, {});
  }

bool NetSession::sendMob(const PlayerMob& e) {
  if(server || st!=State::Online || e.entityId==0)
    return false;
  PlayerMob msg = e;
  msg.playerId = self;
  send(hostPeer, msg);
  return true;
  }

auto NetSession::takePlayerMobs() -> std::vector<PlayerMob> {
  return std::exchange(mobEvents, {});
  }

void NetSession::answerMobTake(PlayerId pid, const MobTaken& answer) {
  if(!server || answer.instance==0)
    return;
  for(auto& [peer,id]:peers)
    if(id==pid && pid!=NoPlayer)
      send(peer, answer);
  }

auto NetSession::takeMobAnswers() -> std::vector<MobTaken> {
  return std::exchange(mobAnswers, {});
  }

void NetSession::sendNotice(PlayerId pid, const ScriptNotice& notice) {
  if(!server || st!=State::Online || notice.text.empty())
    return;
  for(auto& [peer,id]:peers)
    if(id==pid && pid!=NoPlayer)
      send(peer, notice);
  }

auto NetSession::takeNotices() -> std::vector<ScriptNotice> {
  return std::exchange(notices, {});
  }

void NetSession::sendMagicHit(PlayerId pid, const MagicHit& m) {
  if(!server || st!=State::Online || m.target==0)
    return;
  for(auto& [peer,id]:peers)
    if(id==pid && pid!=NoPlayer)
      send(peer, m);
  }

auto NetSession::takeMagicHits() -> std::vector<MagicHit> {
  return std::exchange(magicHits, {});
  }

bool NetSession::sendAttributeChange(const AttributeChange& c) {
  if(server || st!=State::Online || c.target==0 || c.value==0)
    return false;
  AttributeChange msg = c;
  msg.playerId = self;
  send(hostPeer, msg);
  return true;
  }

auto NetSession::takeAttributeChanges() -> std::vector<AttributeChange> {
  return std::exchange(attributeChanges, {});
  }

void NetSession::sendHit(WorldId w, const Hit& h) {
  if(!server || st!=State::Online || h.target==0)
    return;
  sendWorld(w, NetTransport::InvalidPeer, h);
  }

auto NetSession::takeHits() -> std::vector<Hit> {
  return std::exchange(hits, {});
  }

auto NetSession::takeRespawns() -> std::vector<Avatar> {
  return std::exchange(respawns, {});
  }

void NetSession::setWorldTime(int64_t time) {
  if(!server || time<0)
    return;
  worldTime = time;
  const uint64_t now     = nowMs();
  const bool     jumped  = worldTimeSent && (time<*worldTimeSent || time-*worldTimeSent>=WorldTimeJump);
  if(worldTimeSent && !jumped && now-worldTimeSentAt<WorldTimeIntervalMs)
    return;
  worldTimeSent   = time;
  worldTimeSentAt = now;
  sendOthers(NetTransport::InvalidPeer, WorldTime{time});
  }

auto NetSession::takeJoinedWorld() -> std::optional<std::string> {
  if(!std::exchange(worldJoined, false) || worldName().empty())
    return std::nullopt;
  return std::string(worldName());
  }

auto NetSession::takeWorldTime() -> std::optional<int64_t> {
  if(server)
    return std::nullopt;
  return std::exchange(worldTime, std::nullopt);
  }

void NetSession::setEntities(WorldId w, std::vector<Entity> list) {
  if(!server)
    return;
  auto wd = worlds.find(w);
  if(wd==worlds.end())
    return;
  auto& entityMap = wd->second.entities;
  for(auto& e:list)
    e.world = w;
  std::sort(list.begin(), list.end(), [](const Entity& a, const Entity& b){ return a.entityId<b.entityId; });
  // both sorted by id: one walk finds the new, the replaced and the gone ones
  auto old = entityMap.begin();
  for(size_t i=0; i<list.size(); ++i) {
    const Entity& e = list[i];
    if(e.entityId==0 || e.instance==0 || (i>0 && list[i-1].entityId==e.entityId))
      continue;
    while(old!=entityMap.end() && old->first<e.entityId) {
      sendWorld(w, NetTransport::InvalidPeer, DespawnEntity{old->first, w});
      old = entityMap.erase(old);
      }
    if(old!=entityMap.end() && old->first==e.entityId) {
      const bool same = old->second.kind==e.kind && old->second.instance==e.instance;
      old->second = e;
      if(!same)
        sendWorld(w, NetTransport::InvalidPeer, e);
      ++old;
      continue;
      }
    entityMap.emplace_hint(old, e.entityId, e);
    sendWorld(w, NetTransport::InvalidPeer, e);
    }
  while(old!=entityMap.end()) {
    sendWorld(w, NetTransport::InvalidPeer, DespawnEntity{old->first, w});
    old = entityMap.erase(old);
    }
  }

bool NetSession::npcStatesDue(WorldId w) const {
  if(!server || st!=State::Online)
    return false;
  auto wd = worlds.find(w);
  if(wd==worlds.end())
    return false;
  return wd->second.npcSeq==0 || nowMs()-wd->second.npcSentAt>=NpcStateIntervalMs;
  }

void NetSession::setNpcStates(WorldId w, const std::vector<NpcState>& list) {
  if(!npcStatesDue(w))
    return;
  auto&          wd  = worlds[w];
  const uint64_t now = nowMs();
  wd.npcSentAt = now;
  const uint32_t npcSeq = ++wd.npcSeq;
  const uint32_t time = uint32_t(now-startTime);

  for(auto& [peer,pid]:peers) {
    if(pid==NoPlayer || playerWorld(pid)!=w)
      continue;
    // the player's character: where its player last said it is, else where the host spawned it
    float px = 0, py = 0, pz = 0;
    if(auto s = playerState(pid)) {
      px = s->x; py = s->y; pz = s->z;
      }
    else if(auto a = avatar(pid)) {
      px = a->x; py = a->y; pz = a->z;
      }
    else
      continue;

    auto&     sent = npcSent[pid];
    NpcStates pkg;
    pkg.world = w;
    size_t    size = 12;
    auto flush = [&]() {
      if(pkg.npcs.empty())
        return;
      pkg.seq  = npcSeq;
      pkg.time = time;
      // lost ones aren't resent as such: a change is repeated for NpcRepeatMs anyway
      send(peer, pkg, NetTransport::Unreliable);
      pkg.npcs.clear();
      size = 12;
      };

    std::unordered_map<uint32_t,NpcSent> next;
    next.reserve(sent.size());
    for(auto& n:list) {
      const float dx = n.x-px, dy = n.y-py, dz = n.z-pz;
      if(n.entityId==0 || dx*dx+dy*dy+dz*dz>NpcViewDistance*NpcViewDistance)
        continue; // out of view: sent again as a newcomer when it comes back
      NpcSent e;
      e.changed = now; // new to the client
      if(auto it = sent.find(n.entityId); it!=sent.end()) {
        e = it->second;
        if(npcChanged(e.st, n))
          e.changed = now;
        else if(now-e.changed>=NpcRepeatMs && now-e.sent<NpcRefreshMs) {
          next[n.entityId] = e; // the client has it: compared with what it has, not with the latest
          continue;
          }
        }
      e.st   = n;
      e.sent = now;
      next[n.entityId] = e;

      NpcState out = n;
      out.seq  = npcSeq;
      out.time = time;
      const size_t sz = npcStateSize(out);
      if(size+sz>NpcPacketBytes || pkg.npcs.size()>=MaxNpcStates)
        flush();
      pkg.npcs.push_back(std::move(out));
      size += sz;
      }
    flush();
    sent = std::move(next);
    }
  }

auto NetSession::takeNpcStates() -> std::vector<NpcState> {
  return std::exchange(npcStates, {});
  }

void NetSession::sendNpcAttack(const NpcAttack& a, float x, float y, float z) {
  if(!server || st!=State::Online || a.entityId==0 || worlds.count(a.world)==0)
    return;
  NpcAttack msg = a;
  msg.time = uint32_t(nowMs()-startTime);
  for(auto& [peer,pid]:peers) {
    if(pid==NoPlayer || playerWorld(pid)!=a.world)
      continue;
    // like setNpcStates: near where the player last said its character is, else where the host spawned it
    float px = 0, py = 0, pz = 0;
    if(auto s = playerState(pid)) {
      px = s->x; py = s->y; pz = s->z;
      }
    else if(auto av = avatar(pid)) {
      px = av->x; py = av->y; pz = av->z;
      }
    else
      continue;
    const float dx = x-px, dy = y-py, dz = z-pz;
    if(dx*dx+dy*dy+dz*dz<=NpcViewDistance*NpcViewDistance)
      send(peer, msg);
    }
  }

auto NetSession::takeNpcAttacks() -> std::vector<NpcAttack> {
  return std::exchange(npcAttacks, {});
  }

bool NetSession::sendSummon(const PlayerSummon& s) {
  if(server || st!=State::Online || s.entityId==0 || s.instance==0 || s.count<1 || s.count>MaxSummonCount)
    return false;
  PlayerSummon msg = s;
  msg.playerId = self;
  send(hostPeer, msg);
  return true;
  }

auto NetSession::takeSummons() -> std::vector<PlayerSummon> {
  return std::exchange(summons, {});
  }

void NetSession::clearWorld() {
  players.clear();
  avatars.clear();
  states.clear();
  attacks.clear();
  hits.clear();
  itemEvents.clear();
  answers.clear();
  respawns.clear();
  inventories.clear();
  latestInventory.clear();
  inventorySent.reset();
  invChecks.clear();
  invChanges.clear();
  changeApplied = 0;
  lootAnswers.clear();
  statsMap.clear();
  statsSent.clear();
  ownStats.reset();
  statChanges.clear();
  portals.clear();
  worldChange.reset();
  for(auto& [id,w]:worlds) {
    if(!w.entities.empty())
      ++entityVersion;
    w.entities.clear();
    w.mobs.clear();
    w.movers.clear();
    }
  npcSent.clear();
  npcStates.clear();
  mobChanges.clear();
  mobEvents.clear();
  mobAnswers.clear();
  moverChanges.clear();
  notices.clear();
  magicHits.clear();
  attributeChanges.clear();
  npcAttacks.clear();
  summons.clear();
  }

void NetSession::forgetPlayer(PlayerId id) {
  players.erase(id);
  npcSent.erase(id);
  avatars.erase(id);
  states .erase(id);
  inventories.erase(id);
  latestInventory.erase(id);
  invChecks.erase(id);
  statsMap.erase(id);
  statsSent.erase(id);
  std::erase_if(statChanges,[id](const PlayerStatChange& c){ return c.playerId==id; });
  std::erase_if(attributeChanges,[id](const AttributeChange& c){ return c.playerId==id; });
  std::erase_if(summons,    [id](const PlayerSummon& e){ return e.playerId==id; });
  std::erase_if(attacks,    [id](const PlayerAttack& a){ return a.playerId==id; });
  std::erase_if(itemEvents, [id](const PlayerItem&   e){ return e.playerId==id; });
  std::erase_if(mobEvents,  [id](const PlayerMob&    e){ return e.playerId==id; });
  std::erase_if(portals,    [id](const PlayerPortal& e){ return e.playerId==id; });
  }

void NetSession::poll(uint32_t timeoutMs) {
  if(st==State::Closed)
    return;
  net.poll([this](const NetTransport::Event& e) {
    if(server)
      hostEvent(e); else
      clientEvent(e);
    }, timeoutMs);
  if(st==State::Connecting && nowMs()-startTime>ConnectTimeoutMs) {
    notify("Unable to connect to the host");
    st = State::Closed;
    }
  if(st==State::Closed)
    net.close(); // not from inside the callback: the transport is still dispatching there
  }

bool NetSession::sendChat(std::string_view text) {
  const std::string line = sanitize(text);
  if(st!=State::Online || line.find_first_not_of(' ')==std::string::npos)
    return false;
  if(server)
    sendOthers(NetTransport::InvalidPeer, Chat{self, line}); else
    send(hostPeer, Chat{NoPlayer, line});
  chatLine(self, line);
  return true;
  }

void NetSession::hostEvent(const NetTransport::Event& e) {
  switch(e.type) {
    case NetTransport::EventType::Connect:
      peers[e.peer] = NoPlayer;
      return;
    case NetTransport::EventType::Disconnect: {
      auto it = peers.find(e.peer);
      if(it==peers.end())
        return;
      const PlayerId id = it->second;
      peers.erase(it);
      if(id==NoPlayer)
        return;
      notify(std::string(playerName(id)) + " left the game");
      forgetPlayer(id);
      sendOthers(e.peer, PlayerLeft{id});
      return;
      }
    case NetTransport::EventType::Receive:
      break;
    }

  auto it = peers.find(e.peer);
  if(it==peers.end())
    return;
  const PlayerId from = it->second;

  auto msg = decode(e.data, e.size);
  if(!msg) {
    if(from==NoPlayer)
      reject(e.peer, Reject{RejectReason::Malformed, Version, "malformed packet"});
    return;
    }
  if(from==NoPlayer) {
    if(auto hello = std::get_if<Hello>(&*msg))
      onHello(e.peer, *hello);
    return; // nothing else before the handshake
    }
  if(auto state = std::get_if<PlayerState>(&*msg)) {
    onPlayerState(from, *state, e.peer);
    return;
    }
  if(auto attack = std::get_if<PlayerAttack>(&*msg)) {
    onAttack(from, *attack, e.peer);
    return;
    }
  if(auto item = std::get_if<PlayerItem>(&*msg)) {
    onItem(from, *item, e.peer);
    return;
    }
  if(auto inv = std::get_if<PlayerInventory>(&*msg)) {
    onInventory(from, *inv, e.peer);
    return;
    }
  if(auto c = std::get_if<PlayerStatChange>(&*msg)) {
    // a player sends at most one change a frame, a flood beyond MaxPending is dropped
    if(statChanges.size()>=MaxPending)
      return;
    PlayerStatChange m = *c;
    m.playerId = from;
    statChanges.push_back(m);
    return;
    }
  if(auto c = std::get_if<AttributeChange>(&*msg)) {
    if(attributeChanges.size()>=MaxPending)
      return;
    AttributeChange m = *c;
    m.playerId = from;
    attributeChanges.push_back(m);
    return;
    }
  if(auto c = std::get_if<PlayerSummon>(&*msg)) {
    // a player summons only next to its own character, in the world it is in
    auto av = avatars.find(from);
    if(av==avatars.end() || av->second.entityId!=c->entityId || c->world!=playerWorld(from) ||
       summons.size()>=MaxPending)
      return;
    PlayerSummon m = *c;
    m.playerId = from;
    summons.push_back(m);
    return;
    }
  if(auto p = std::get_if<PlayerPortal>(&*msg)) {
    // a player walks into passages only with its own character, in the world it is in
    auto av = avatars.find(from);
    if(av==avatars.end() || av->second.entityId!=p->entityId || p->world!=playerWorld(from) ||
       portals.size()>=MaxPending)
      return;
    PlayerPortal m = *p;
    m.playerId = from;
    portals.push_back(std::move(m));
    return;
    }
  if(auto mob = std::get_if<PlayerMob>(&*msg)) {
    // a player acts only with its own character
    auto av = avatars.find(from);
    if(av==avatars.end() || av->second.entityId!=mob->entityId || mobEvents.size()>=MaxPending)
      return;
    if(mob->world!=playerWorld(from))
      return; // a mob of a world its character is not in (any more)
    PlayerMob m = *mob;
    m.playerId  = from;
    if(m.move==MobMove::Put) {
      // only once the character is known to have them (MP-36)
      auto& c = invChecks[from];
      if(c.pending.size()>=MaxPendingChecks)
        c.pending.pop_front();
      c.pending.push_back({m, e.peer});
      return;
      }
    mobEvents.push_back(m);
    return;
    }
  if(auto chat = std::get_if<Chat>(&*msg)) {
    const std::string line = sanitize(chat->text);
    sendOthers(e.peer, Chat{from, line});
    chatLine(from, line);
    }
  }

void NetSession::onHello(NetTransport::PeerId peer, const Hello& hello) {
  if(auto r = checkHello(hello)) {
    reject(peer, *r);
    return;
    }
  if(players.size()>=MaxPlayers) {
    reject(peer, Reject{RejectReason::ServerFull, Version, std::to_string(MaxPlayers) + " players"});
    return;
    }

  const PlayerId id = nextPlayer++;
  // the newcomer learns who is here, then is welcomed; the others learn about the newcomer
  for(auto& [pid,pname]:players)
    send(peer, PlayerJoined{pid, pname});
  send(peer, Welcome{id, std::string(worldName()), nowMs()-startTime, curWorld});
  for(auto& [wid,w]:worlds)
    if(wid!=curWorld)
      send(peer, WorldInfo{wid, w.name});
  for(auto a:avatars) {
    a.second.flags &= uint8_t(~Avatar::Respawn); // a newcomer spawns the characters, alive anyway
    send(peer, a.second);
    }
  for(auto& [pid,inv]:latestInventory)
    send(peer, inv);
  for(auto& [pid,stats]:statsMap)
    send(peer, stats);
  if(worldTime)
    send(peer, WorldTime{*worldTime});
  // the newcomer's character is spawned in the host's world
  if(auto w = worlds.find(curWorld); w!=worlds.end()) {
    for(auto& [eid,e]:w->second.entities)
      send(peer, e);
    for(auto& [mob,m]:w->second.mobs)
      send(peer, m);
    for(auto& [mover,m]:w->second.movers)
      send(peer, m);
    }
  sendOthers(peer, PlayerJoined{id, hello.name});

  peers[peer] = id;
  players[id] = hello.name;
  notify(hello.name + " joined the game");
  }

void NetSession::reject(NetTransport::PeerId peer, const Reject& r) {
  send(peer, r);
  net.disconnect(peer); // the queued Reject goes out first
  }

void NetSession::clientEvent(const NetTransport::Event& e) {
  if(e.peer!=hostPeer || st==State::Closed)
    return;
  switch(e.type) {
    case NetTransport::EventType::Connect:
      send(hostPeer, Hello{Version, name});
      return;
    case NetTransport::EventType::Disconnect:
      if(st==State::Online)
        notify("Connection to the host is lost"); else
        notify("Unable to connect to the host");
      st = State::Closed;
      clearWorld();
      return;
    case NetTransport::EventType::Receive:
      break;
    }

  auto msg = decode(e.data, e.size);
  if(!msg)
    return;

  if(auto m = std::get_if<Reject>(&*msg)) {
    notify(describe(*m));
    st = State::Closed;
    clearWorld();
    return;
    }
  if(auto m = std::get_if<Welcome>(&*msg)) {
    if(st!=State::Connecting)
      return;
    st             = State::Online;
    self           = m->playerId;
    curWorld       = m->worldId;
    worlds[curWorld].name = m->worldName.substr(0, MaxWorldLength);
    worldJoined    = true;
    players[self]  = name;
    notify("Joined the game as " + name + ", players online: " + std::to_string(players.size()));
    return;
    }
  if(auto m = std::get_if<ChangeWorld>(&*msg)) {
    if(st!=State::Online)
      return;
    // what this player had of the world it leaves is no more
    if(auto w = worlds.find(curWorld); w!=worlds.end()) {
      if(!w->second.entities.empty())
        ++entityVersion;
      w->second.entities.clear();
      w->second.mobs.clear();
      w->second.movers.clear();
      }
    npcStates.clear();
    mobChanges.clear();
    mobAnswers.clear();
    moverChanges.clear();
    curWorld = m->world;
    auto& w  = worlds[curWorld];
    w.name    = m->name;
    w.arrival = m->wayPoint;
    worldChange = *m;
    return;
    }
  if(auto m = std::get_if<WorldInfo>(&*msg)) {
    if(st==State::Online)
      worlds[m->world].name = m->name;
    return;
    }
  if(auto m = std::get_if<PlayerJoined>(&*msg)) {
    players[m->playerId] = m->name;
    if(st==State::Online)
      notify(m->name + " joined the game");
    return;
    }
  if(auto m = std::get_if<PlayerLeft>(&*msg)) {
    if(st==State::Online && players.count(m->playerId))
      notify(std::string(playerName(m->playerId)) + " left the game");
    forgetPlayer(m->playerId);
    return;
    }
  if(auto m = std::get_if<PlayerSpawn>(&*msg)) {
    if(st!=State::Online || players.count(m->playerId)==0)
      return;
    avatars[m->playerId] = *m;
    if((m->flags & Avatar::Respawn) && respawns.size()<MaxPending)
      respawns.push_back(*m);
    return;
    }
  if(auto m = std::get_if<PlayerState>(&*msg)) {
    if(st==State::Online)
      onPlayerState(m->playerId, *m, hostPeer);
    return;
    }
  if(auto m = std::get_if<WorldTime>(&*msg)) {
    if(st==State::Online)
      worldTime = m->time;
    return;
    }
  if(auto m = std::get_if<PlayerAttack>(&*msg)) {
    if(st==State::Online)
      onAttack(m->playerId, *m, hostPeer);
    return;
    }
  if(auto m = std::get_if<PlayerItem>(&*msg)) {
    if(st==State::Online)
      onItem(m->playerId, *m, hostPeer);
    return;
    }
  if(auto m = std::get_if<PlayerInventory>(&*msg)) {
    if(st==State::Online)
      onInventory(m->playerId, *m, hostPeer);
    return;
    }
  if(auto m = std::get_if<PlayerStats>(&*msg)) {
    if(st!=State::Online || players.count(m->playerId)==0)
      return;
    statsMap[m->playerId] = *m;
    ++statsVer;
    if(m->playerId==self)
      ownStats = *m;
    return;
    }
  if(auto m = std::get_if<ItemTaken>(&*msg)) {
    if(st==State::Online && answers.size()<MaxPending)
      answers.push_back(*m);
    return;
    }
  if(auto m = std::get_if<LootTaken>(&*msg)) {
    if(st==State::Online && lootAnswers.size()<MaxPending)
      lootAnswers.push_back(*m);
    return;
    }
  if(auto m = std::get_if<InventoryChange>(&*msg)) {
    if(st==State::Online && invChanges.size()<MaxPending)
      invChanges.push_back(*m);
    return;
    }
  if(auto m = std::get_if<MobState>(&*msg)) {
    if(st!=State::Online || m->world!=curWorld)
      return;
    MobState change = *m;
    if(change.by==self)
      change.trigger = MobTrigger::None;
    mobChanges.push_back(std::move(change));
    if(mobChanges.size()>MaxPendingMobs)
      mobChanges.erase(mobChanges.begin());
    MobState keep = *m;
    keep.trigger = MobTrigger::None;
    keep.by      = 0;
    worlds[curWorld].mobs[m->mob] = std::move(keep);
    return;
    }
  if(auto m = std::get_if<MoverState>(&*msg)) {
    if(st!=State::Online || m->world!=curWorld)
      return;
    moverChanges.push_back(*m);
    if(moverChanges.size()>MaxPendingMobs)
      moverChanges.erase(moverChanges.begin());
    worlds[curWorld].movers[m->mover] = *m;
    return;
    }
  if(auto m = std::get_if<MobTaken>(&*msg)) {
    if(st==State::Online && m->world==curWorld && mobAnswers.size()<MaxPending)
      mobAnswers.push_back(*m);
    return;
    }
  if(auto m = std::get_if<ScriptNotice>(&*msg)) {
    if(st==State::Online && notices.size()<MaxPending)
      notices.push_back(*m);
    return;
    }
  if(auto m = std::get_if<MagicHit>(&*msg)) {
    if(st==State::Online && magicHits.size()<MaxPending)
      magicHits.push_back(*m);
    return;
    }
  if(auto m = std::get_if<Hit>(&*msg)) {
    if(st==State::Online && hits.size()<MaxPending)
      hits.push_back(*m);
    return;
    }
  if(auto m = std::get_if<SpawnEntity>(&*msg)) {
    if(st==State::Online && m->world==curWorld) {
      worlds[curWorld].entities[m->entityId] = *m;
      ++entityVersion;
      }
    return;
    }
  if(auto m = std::get_if<DespawnEntity>(&*msg)) {
    if(st==State::Online && m->world==curWorld && worlds[curWorld].entities.erase(m->entityId)>0)
      ++entityVersion;
    return;
    }
  if(auto m = std::get_if<NpcAttack>(&*msg)) {
    if(st==State::Online && m->world==curWorld && npcAttacks.size()<MaxPending)
      npcAttacks.push_back(*m);
    return;
    }
  if(auto m = std::get_if<NpcStates>(&*msg)) {
    if(st!=State::Online || m->world!=curWorld)
      return;
    for(auto& n:m->npcs)
      npcStates.push_back(n);
    if(npcStates.size()>MaxPendingNpcStates)
      npcStates.erase(npcStates.begin(), npcStates.end()-ptrdiff_t(MaxPendingNpcStates));
    return;
    }
  if(auto m = std::get_if<Chat>(&*msg)) {
    if(st==State::Online)
      chatLine(m->playerId, sanitize(m->text));
    return;
    }
  }

void NetSession::send(NetTransport::PeerId peer, const Message& msg, NetTransport::Channel ch) {
  auto pkg = encode(msg);
  net.send(peer, ch, pkg.data(), pkg.size());
  }

void NetSession::sendOthers(NetTransport::PeerId except, const Message& msg, NetTransport::Channel ch) {
  auto pkg = encode(msg);
  for(auto& [peer,id]:peers)
    if(peer!=except && id!=NoPlayer)
      net.send(peer, ch, pkg.data(), pkg.size());
  }

void NetSession::sendWorld(WorldId w, NetTransport::PeerId except, const Message& msg, NetTransport::Channel ch) {
  auto pkg = encode(msg);
  for(auto& [peer,id]:peers)
    if(peer!=except && id!=NoPlayer && playerWorld(id)==w)
      net.send(peer, ch, pkg.data(), pkg.size());
  }

void NetSession::notify(const std::string& text) {
  if(onMessage)
    onMessage(text);
  }

void NetSession::chatLine(PlayerId from, std::string_view text) {
  auto who = playerName(from);
  std::string line = who.empty() ? "Player " + std::to_string(from) : std::string(who);
  line += ": ";
  line += text;
  notify(line);
  }
