// NetSession test, run in a single process: a host and two clients on localhost.
//  - both clients are welcomed and know every player's name;
//  - a chat line typed by one player shows up at every other player, with the sender's name;
//  - the characters the host announces (setAvatar) reach every client, newcomers included,
//    and only a new entity id is sent again;
//  - the character states a player sends reach every other player (through the host),
//    no more often than StateIntervalMs, and only newer ones replace older ones;
//  - the host's world time reaches every client, newcomers included, at most every
//    WorldTimeIntervalMs unless the clock has jumped;
//  - attacks reach every other player (through the host), only with the sender's own character;
//    the host's hits reach every client;
//  - a respawned character reaches every client as a respawn, a newcomer gets it as a plain one;
//  - the npcs the host sets reach every client, newcomers included as they are then: new and replaced
//    ones are spawned, missing ones despawned, only changes bump the clients' version;
//  - npc states reach the clients near the npcs only, intact and split into packets; unchanged npcs
//    are repeated for NpcRepeatMs, then sent only every NpcRefreshMs; a change is sent at once;
//  - worlds (MP-38, MP-31): a world the host loads later gets a new id and every client is sent there; the host takes
//    passages only of a player's own character, and nothing a player does in a world its character is not in;
//  - a client leaving is announced to the others.
// Usage: NetSessionTest <port>. Exits with 0 on success.

#include "net/netsession.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace {

using Clock = std::chrono::steady_clock;

constexpr auto Timeout = std::chrono::seconds(10);

int failures = 0;

void check(bool cond, const char* what) {
  if(cond)
    return;
  std::fprintf(stderr, "FAILED: %s\n", what);
  ++failures;
  }

struct Player {
  std::unique_ptr<NetSession> session;
  std::vector<std::string>    lines;

  void attach(const char* tag) {
    session->onMessage = [this,tag](std::string_view s) {
      std::printf("[%s] %.*s\n", tag, int(s.size()), s.data());
      lines.emplace_back(s);
      };
    }

  bool saw(const std::string& line) const {
    for(auto& l:lines)
      if(l==line)
        return true;
    return false;
    }
  };

template<class Pred>
bool runUntil(std::vector<Player*> all, Pred done) {
  auto deadline = Clock::now() + Timeout;
  while(Clock::now()<deadline) {
    for(auto p:all)
      if(p->session)
        p->session->poll();
    if(done())
      return true;
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
  return false;
  }

// the host keeps setting list for ms; returns what diego and milten got meanwhile
struct NpcsGot {
  std::vector<NetSession::NpcState> diego, milten;
  size_t count(const std::vector<NetSession::NpcState>& v, uint32_t id) const {
    size_t n = 0;
    for(auto& s:v)
      n += s.entityId==id ? 1 : 0;
    return n;
    }
  };

NpcsGot pumpNpcs(Player& host, Player& diego, Player& milten, const std::vector<NetSession::NpcState>& list, int ms) {
  NpcsGot got;
  auto end = Clock::now() + std::chrono::milliseconds(ms);
  while(Clock::now()<end) {
    host.session->setNpcStates(host.session->worldId(), list);
    for(auto p:{&host,&diego,&milten})
      p->session->poll();
    for(auto& s:diego.session->takeNpcStates())
      got.diego.push_back(s);
    for(auto& s:milten.session->takeNpcStates())
      got.milten.push_back(s);
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
  return got;
  }

void settle(std::vector<Player*> all, int rounds) {
  for(int i=0; i<rounds; ++i) {
    for(auto p:all)
      p->session->poll();
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
  }

// the host checks diego's inventories against what it had and what the host has given it (MP-36); diego's character
// (entity 15) has inv, which the host has taken
void testInventoryChecks(Player& host, Player& diego, Player& milten, NetSession::PlayerInventory inv) {
  using NetProtocol::ItemMove;
  constexpr int64_t Always = std::numeric_limits<int64_t>::max();
  const auto diegoId = diego.session->playerId();
  const std::vector<Player*> all = {&host, &diego, &milten};
  std::vector<NetSession::Refused>      refused;
  std::vector<NetSession::InventoryChange> changes;
  std::optional<NetSession::PlayerInventory> hostInv, miltenInv;
  auto collect = [&](bool takeChanges) {
    for(auto& r:host.session->checkInventories())
      refused.push_back(r);
    if(auto i = host.session->takeInventory(diegoId, Always))   hostInv   = i;
    if(auto i = milten.session->takeInventory(diegoId, Always)) miltenInv = i;
    if(takeChanges)
      for(auto& f:diego.session->takeInventoryChanges())
        changes.push_back(f);
    };
  // both have the one sent last
  auto arrived = [&]{ return hostInv && miltenInv && miltenInv->time==hostInv->time; };
  auto send = [&](const NetSession::PlayerInventory& i) {
    settle(all, 60); // InventoryIntervalMs
    hostInv.reset();
    miltenInv.reset();
    return diego.session->sendInventory(i);
    };
  while(milten.session->takeInventory(diegoId, Always)) {}

  // more of an item than the character had: the others get as many as it had, the player a change
  auto cheat = inv;
  cheat.items[0].count += 4;
  check(send(cheat), "client sends an inventory with items from nowhere");
  bool ok = runUntil(all, [&]{ collect(false); return arrived(); });
  check(ok && hostInv->items==inv.items && *miltenInv==*hostInv,
        "the host takes the items from nowhere out of the inventory before it keeps it and sends it on");
  check(refused.size()==1 && refused[0].playerId==diegoId && refused[0].item==NetSession::ItemCount{inv.items[0].instance, 4},
        "the host reports what it has taken out");
  // the player hasn't applied the change yet: another inventory with them gets no second one
  settle(all, 20);
  cheat.items.pop_back();
  check(send(cheat), "client sends another inventory before it applies the change");
  ok = runUntil(all, [&]{ collect(false); return arrived(); });
  check(ok && hostInv->items.size()==2 && hostInv->items[0]==inv.items[0], "the next one is cut down too");
  settle(all, 20);
  collect(true);
  check(changes.size()==1 && changes[0].seq==1 && changes[0].removed==std::vector<NetSession::ItemCount>{{inv.items[0].instance, 4}},
        "the player gets one change, with what it can't have");
  // with the change applied, nothing more is taken out
  refused.clear();
  auto fixed = inv;
  fixed.items.pop_back();
  check(send(fixed), "client sends its fixed inventory");
  ok = runUntil(all, [&]{ collect(true); return arrived(); });
  check(ok && hostInv->items==fixed.items && hostInv->changeSeq==1 && refused.empty() && changes.size()==1,
        "a fixed inventory is kept as it is");

  // what the host gives may come, once
  host.session->grantItems(diegoId, 900, 2);
  auto given = fixed;
  given.items.push_back({900, 2, false, 0});
  check(send(given), "client sends an inventory with what the host gave");
  ok = runUntil(all, [&]{ collect(true); return arrived(); });
  check(ok && hostInv->items==given.items && refused.empty(), "what the host gave is kept");
  given.items.back().count = 3;
  check(send(given), "client sends an inventory with one more than the host gave");
  ok = runUntil(all, [&]{ collect(true); return arrived() && changes.size()>=2; });
  check(ok && hostInv->items.back().count==2 && changes.size()==2 && changes[1].seq==2 &&
        changes[1].removed==std::vector<NetSession::ItemCount>{{900, 1}}, "one more than given is taken out again");
  given.items.back().count = 2;
  check(send(given), "client sends its fixed inventory again");
  ok = runUntil(all, [&]{ collect(true); return arrived(); });

  // drops and puts pass only with what the character has; a loot goes to the host alone
  std::vector<NetSession::PlayerItem> hostItm, miltenItm;
  std::vector<NetSession::PlayerMob>  hostMobs;
  refused.clear();
  NetSession::PlayerItem drop;
  drop.entityId = 15; drop.move = ItemMove::Drop; drop.instance = 901; drop.count = 1;
  diego.session->sendItem(drop);
  drop.instance = 900;
  diego.session->sendItem(drop);
  NetSession::PlayerMob put{0, 15, host.session->worldId(), 51, NetProtocol::MobMove::Put, NetProtocol::NoMobState, 0,
                            NetProtocol::MobTrigger::None, 900, 2};
  diego.session->sendMob(put); // one of the two is dropped already
  put.count = 1;
  diego.session->sendMob(put);
  NetSession::PlayerItem loot;
  loot.entityId = 15; loot.move = ItemMove::Loot; loot.item = 30; loot.instance = 902; loot.count = 3;
  diego.session->sendItem(loot);
  auto collectItems = [&]{
    collect(true);
    for(auto& e:host.session->takeItems())       hostItm.push_back(e);
    for(auto& e:milten.session->takeItems())     miltenItm.push_back(e);
    for(auto& m:host.session->takePlayerMobs())  hostMobs.push_back(m);
    };
  ok = runUntil(all, [&]{ collectItems(); return hostItm.size()>=2 && !miltenItm.empty() && !hostMobs.empty(); });
  settle(all, 30);
  collectItems();
  check(ok && hostItm.size()==2 && hostItm[0].move==ItemMove::Loot && hostItm[1].move==ItemMove::Drop &&
        hostItm[1].instance==900, "the host gets the loot at once, a drop once it is checked");
  check(miltenItm.size()==1 && miltenItm[0].instance==900, "the others get the drop that passed, not the loot");
  check(hostMobs.size()==1 && hostMobs[0].count==1, "a put of more than the character has is refused");
  check(refused.size()==2 && refused[0].item.instance==901 && refused[1].item.count==2, "the refused ones are reported");
  host.session->answerLoot(diegoId, {30, 902, 3, 1});
  std::vector<NetSession::LootTaken> lootAns;
  ok = runUntil(all, [&]{
    for(auto& a:diego.session->takeLootAnswers()) lootAns.push_back(a);
    return !lootAns.empty();
    });
  check(ok && lootAns[0]==NetSession::LootTaken{30, 902, 3, 1} && milten.session->takeLootAnswers().empty(),
        "the answer to a loot reaches only its player");

  // the host's world takes items from diego's character and gives it some (MP-43): another player loots it, an npc
  // robs it; the character has what fixed has now
  refused.clear();
  changes.clear();
  auto taken = host.session->changePlayerItems(diegoId, {{600, 1}, {500, 5}, {901, 1}}, {{950, 4}});
  check(taken==std::vector<NetSession::ItemCount>{{500, fixed.items[0].count}, {600, 1}},
        "the host takes as many as the character has");
  check(milten.session->changePlayerItems(diegoId, {{500, 1}}, {}).empty(), "a client changes nobody's items");
  check(send(fixed), "client sends an inventory before it has the host's change");
  ok = runUntil(all, [&]{ collect(false); return arrived(); });
  check(ok && hostInv->items.empty() && refused.size()==2,
        "an inventory sent before the change loses what the host has taken");
  settle(all, 20);
  collect(true);
  check(changes.size()==1 && changes[0].seq==3 && changes[0].removed==taken &&
        changes[0].added==std::vector<NetSession::ItemCount>{{950, 4}},
        "the player gets one change, with what is taken and what is given");
  refused.clear();
  auto changed = fixed;
  changed.items = {{950, 4, false, 0}};
  check(send(changed), "client sends its inventory with the change applied");
  ok = runUntil(all, [&]{ collect(true); return arrived(); });
  check(ok && hostInv->items==changed.items && hostInv->changeSeq==3 && refused.empty() && changes.size()==1,
        "what the host has given is kept, nothing more is taken");
  // given back, for what follows
  host.session->changePlayerItems(diegoId, {}, taken);
  ok = runUntil(all, [&]{ collect(true); return changes.size()>=2; });
  auto restored = fixed;
  restored.items.push_back({950, 4, false, 0});
  check(ok && send(restored), "client sends its inventory with the items given back");
  ok = runUntil(all, [&]{ collect(true); return arrived(); });
  check(ok && hostInv->items==restored.items && hostInv->changeSeq==4 && refused.empty(), "what is given back is kept");
  }

// diego's character is at 110,200,300 (its last state), milten's at 7,8,9 (spawned there, no state)
void testNpcStates(Player& host, Player& diego, Player& milten) {
  check(!diego.session->npcStatesDue(1), "clients send no npc states");
  diego.session->setNpcStates(1, {{50}});

  NetSession::NpcState near;
  near.entityId = 50;
  near.x = 150; near.y = 200; near.z = 300; near.rotation = 30;
  near.bodyState = 2; near.hp = 77; near.walkMode = 1; near.weaponState = 3;
  near.anims = {"S_RUNL", "T_JOINT_RANDOM_1"};
  NetSession::NpcState far = near;
  far.entityId = 51;
  far.x = 110+NetSession::NpcViewDistance+1;

  // new npcs are sent at once and repeated for NpcRepeatMs
  auto got = pumpNpcs(host, diego, milten, {near, far}, 100);
  check(got.count(got.diego, 50)>0 && got.count(got.milten, 50)>0, "npc states reach the clients near the npc");
  check(got.count(got.diego, 51)==0 && got.count(got.milten, 51)==0, "npcs out of view are not sent");
  if(!got.diego.empty()) {
    auto& d = got.diego.front();
    check(d.x==150 && d.y==200 && d.z==300 && d.rotation==30 && d.bodyState==2 && d.hp==77 && d.walkMode==1 &&
          d.weaponState==3 && d.anims==near.anims && d.seq>0, "an npc state arrives intact");
    }
  for(size_t i=1; i<got.diego.size(); ++i)
    check(got.diego[i].seq>got.diego[i-1].seq && got.diego[i].time>=got.diego[i-1].time,
          "npc states come with growing seq and time");

  std::this_thread::sleep_for(std::chrono::milliseconds(NetSession::NpcStateIntervalMs+10));
  check(host.session->npcStatesDue(1), "npc states are due after NpcStateIntervalMs");
  host.session->setNpcStates(1, {near, far});
  check(!host.session->npcStatesDue(1), "the next npc states wait for NpcStateIntervalMs");

  // unchanged, and past NpcRepeatMs: nothing until NpcRefreshMs; a change is sent at once
  pumpNpcs(host, diego, milten, {near, far}, int(NetSession::NpcRepeatMs));
  got = pumpNpcs(host, diego, milten, {near, far}, 300);
  check(got.diego.empty() && got.milten.empty(), "an unchanged npc isn't sent again");
  near.anims = {"S_SIT"};
  got = pumpNpcs(host, diego, milten, {near, far}, 100);
  check(!got.diego.empty() && got.diego.front().anims==near.anims, "a changed npc is sent");
  got = pumpNpcs(host, diego, milten, {near, far}, int(NetSession::NpcRefreshMs)+300);
  check(got.count(got.diego, 50)>=2 && got.count(got.diego, 50)<=10, "an unchanged npc is refreshed now and then");

  // many npcs with long animation names: split into packets small enough, none lost
  std::vector<NetSession::NpcState> many;
  for(uint32_t i=0; i<300; ++i) {
    NetSession::NpcState s = near;
    s.entityId = 1000+i;
    s.x        = 100+float(i);
    s.anims    = {std::string(NetProtocol::MaxAnimNameLength, 'A'), "S_RUN", "S_WALK", "T_DIALOGGESTURE_01"};
    many.push_back(s);
    }
  got = pumpNpcs(host, diego, milten, many, 150);
  std::vector<bool> seen(300);
  for(auto& s:got.diego)
    if(s.entityId>=1000 && s.entityId<1300)
      seen[s.entityId-1000] = true;
  check(std::count(seen.begin(), seen.end(), true)==300, "many npc states are split into packets and all arrive");

  // an npc's arrow reaches the clients near it, with the host's clock (MP-34)
  const auto w = host.session->worldId();
  host.session->sendNpcAttack({w, 50, 0, 15, NetProtocol::AttackMove::Shoot, 1, 0, 0, 0, 0}, near.x, near.y, near.z);
  host.session->sendNpcAttack({w, 51, 0, 0, NetProtocol::AttackMove::Shoot, 1, 0, 0, 0, 0}, far.x, far.y, far.z);
  diego.session->sendNpcAttack({w, 52, 0, 0, NetProtocol::AttackMove::Shoot, 1, 0, 0, 0, 0}, near.x, near.y, near.z);
  std::vector<NetSession::NpcAttack> diegoShots, miltenShots;
  bool ok = runUntil({&host,&diego,&milten}, [&]{
    for(auto& a:diego.session->takeNpcAttacks())  diegoShots.push_back(a);
    for(auto& a:milten.session->takeNpcAttacks()) miltenShots.push_back(a);
    return !diegoShots.empty() && !miltenShots.empty();
    });
  check(ok && diegoShots.size()==1 && miltenShots.size()==1, "an npc's shot reaches the clients near it");
  if(!diegoShots.empty())
    check(diegoShots[0].entityId==50 && diegoShots[0].target==15 && diegoShots[0].time>0 &&
          diegoShots[0].move==NetProtocol::AttackMove::Shoot, "an npc's shot arrives intact");
  runUntil({&host,&diego,&milten}, [&]{ return false; });
  check(diego.session->takeNpcAttacks().empty() && host.session->takeNpcAttacks().empty(),
        "shots of npcs out of view are not sent, clients send none");
  }

void testSession(uint16_t port) {
  Player host, diego, milten;
  host.session = NetSession::host(port, "Lee", "NEWWORLD.ZEN");
  if(host.session==nullptr) {
    check(false, "host listens");
    return;
    }
  host.attach("Lee");
  check(host.session->isHost() && host.session->state()==NetSession::State::Online, "host is online at once");

  diego.session = NetSession::connect("127.0.0.1", port, "Diego");
  check(diego.session!=nullptr, "first client starts connecting");
  if(diego.session==nullptr)
    return;
  diego.attach("Diego");

  bool ok = runUntil({&host,&diego}, [&]{ return diego.session->state()==NetSession::State::Online; });
  check(ok, "first client is welcomed");
  check(diego.session->worldName()=="NEWWORLD.ZEN", "client learns the host's world");
  auto joined = diego.session->takeJoinedWorld();
  check(joined && *joined=="NEWWORLD.ZEN", "client is told once to load the host's world");
  check(!diego.session->takeJoinedWorld(), "the host's world is taken only once");
  check(!host.session->takeJoinedWorld(), "the host joins no world");

  // the host spawned characters for itself and Diego before Milten came
  host.session->setAvatar({NetSession::HostPlayer, 10, 0, 1, 2, 3, 90});
  host.session->setAvatar({diego.session->playerId(), 11, 0, 4, 5, 6, 180});
  host.session->setAvatar({99, 12, 0, 0, 0, 0, 0}); // no such player
  diego.session->setAvatar({diego.session->playerId(), 13, 0, 0, 0, 0, 0}); // clients can't
  ok = runUntil({&host,&diego}, [&]{
    auto a = diego.session->avatar(diego.session->playerId());
    return diego.session->avatar(NetSession::HostPlayer)!=nullptr && a!=nullptr && a->entityId==11;
    });
  check(ok, "client learns the characters of the host and its own");
  check(diego.session->avatar(NetSession::HostPlayer)->entityId==10 &&
        diego.session->avatar(NetSession::HostPlayer)->rotation==90, "character data arrives intact");
  check(host.session->avatar(99)==nullptr, "no character for an unknown player");

  // world time: 8:00 on day 0, then a minute later (too soon to send), then after sleeping
  const int64_t hour = 60*60*1000;
  std::optional<int64_t> time;
  host.session->setWorldTime(8*hour);
  diego.session->setWorldTime(20*hour); // clients can't
  ok = runUntil({&host,&diego}, [&]{ time = diego.session->takeWorldTime(); return time.has_value(); });
  check(ok && *time==8*hour, "client gets the host's time");
  check(!host.session->takeWorldTime(), "the host takes no time from anyone");
  host.session->setWorldTime(8*hour+60*1000);
  for(int i=0; i<50; ++i) { // let anything sent arrive, well within WorldTimeIntervalMs
    host.session->poll();
    diego.session->poll();
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
  check(!diego.session->takeWorldTime(), "the time is sent at most every WorldTimeIntervalMs");
  host.session->setWorldTime(22*hour);
  ok = runUntil({&host,&diego}, [&]{ time = diego.session->takeWorldTime(); return time.has_value(); });
  check(ok && *time==22*hour, "a jump of the clock is sent at once");
  check(!diego.session->takeWorldTime(), "a time is taken only once");

  milten.session = NetSession::connect("127.0.0.1", port, "Milten");
  check(milten.session!=nullptr, "second client starts connecting");
  if(milten.session==nullptr)
    return;
  milten.attach("Milten");

  ok = runUntil({&host,&diego,&milten}, [&]{
    return milten.session->state()==NetSession::State::Online && diego.saw("Milten joined the game");
    });
  check(ok, "second client is welcomed and announced");
  check(host.session->playerCount()==3 && diego.session->playerCount()==3 && milten.session->playerCount()==3,
        "everyone knows all three players");
  check(milten.session->playerName(NetSession::HostPlayer)=="Lee", "clients know the host's name");
  check(milten.session->playerName(diego.session->playerId())=="Diego", "a newcomer knows who was there before");
  check(diego.session->playerId()!=milten.session->playerId() &&
        diego.session->playerId()!=NetSession::HostPlayer, "players get distinct ids");
  check(host.saw("Diego joined the game") && host.saw("Milten joined the game"), "host announces newcomers");
  check(!milten.saw("Diego joined the game"), "players already there are not announced as newcomers");

  ok = runUntil({&host,&diego,&milten}, [&]{
    return milten.session->avatar(NetSession::HostPlayer)!=nullptr && milten.session->avatar(diego.session->playerId())!=nullptr;
    });
  check(ok, "a newcomer gets the characters already in the world");
  check(milten.session->avatar(milten.session->playerId())==nullptr, "the newcomer's own character isn't spawned yet");
  time = milten.session->takeWorldTime();
  check(time && *time==22*hour, "a newcomer gets the host's time");

  host.session->setAvatar({milten.session->playerId(), 14, 0, 7, 8, 9, 0});
  // the same id again (a moved character) is not resent, a new id is
  host.session->setAvatar({NetSession::HostPlayer, 10, 0, 50, 50, 50, 0});
  host.session->setAvatar({diego.session->playerId(), 15, 0, 4, 5, 6, 180});
  ok = runUntil({&host,&diego,&milten}, [&]{
    auto m = diego.session->avatar(milten.session->playerId());
    auto d = milten.session->avatar(diego.session->playerId());
    return m!=nullptr && m->entityId==14 && d!=nullptr && d->entityId==15;
    });
  check(ok, "new and respawned characters reach every client");
  check(diego.session->avatar(NetSession::HostPlayer)->x==1, "an unchanged id is not sent again");

  // client -> everyone
  check(diego.session->sendChat("Hello from the Old Camp"), "client sends chat");
  ok = runUntil({&host,&diego,&milten}, [&]{
    return host.saw("Diego: Hello from the Old Camp") && milten.saw("Diego: Hello from the Old Camp");
    });
  check(ok, "client chat reaches the host and the other client");
  check(diego.saw("Diego: Hello from the Old Camp"), "sender sees own chat line");

  // host -> everyone
  check(host.session->sendChat("Welcome to the New Camp"), "host sends chat");
  ok = runUntil({&host,&diego,&milten}, [&]{
    return diego.saw("Lee: Welcome to the New Camp") && milten.saw("Lee: Welcome to the New Camp");
    });
  check(ok, "host chat reaches both clients");

  // no echo back to the sender, no empty lines
  size_t diegoCount = 0;
  for(auto& l:diego.lines)
    if(l=="Diego: Hello from the Old Camp")
      ++diegoCount;
  check(diegoCount==1, "sender does not get its chat line back");
  check(!host.session->sendChat("   "), "blank chat is not sent");

  // character states: client -> host -> other client, and host -> clients
  const auto diegoId = diego.session->playerId();
  NetSession::PlayerState ds;
  ds.playerId = 77; // ignored, the sender's id goes out
  ds.entityId = 15;
  ds.x = 100; ds.y = 200; ds.z = 300; ds.rotation = 45;
  ds.bodyState = 3; ds.anim = 2; ds.walkMode = 1; ds.weaponState = 4;
  check(diego.session->sendPlayerState(ds), "client sends its state");
  check(!diego.session->sendPlayerState(ds), "the next state waits for StateIntervalMs");
  ds.entityId = 0;
  check(!host.session->sendPlayerState(ds), "a state without a character is not sent");
  ok = runUntil({&host,&diego,&milten}, [&]{
    return host.session->playerState(diegoId)!=nullptr && milten.session->playerState(diegoId)!=nullptr;
    });
  check(ok, "client state reaches the host and the other client");
  if(ok) {
    auto m = milten.session->playerState(diegoId);
    check(m->playerId==diegoId && m->entityId==15 && m->x==100 && m->y==200 && m->z==300 && m->rotation==45 &&
          m->bodyState==3 && m->anim==2 && m->walkMode==1 && m->weaponState==4 && m->seq==1,
          "state arrives intact with the sender's id");
    }
  check(diego.session->playerState(diegoId)==nullptr, "a player gets no state of its own back");

  NetSession::PlayerState hs;
  hs.entityId = 10;
  hs.x = -5;
  check(host.session->sendPlayerState(hs), "host sends its state");
  ok = runUntil({&host,&diego,&milten}, [&]{
    auto d = diego.session->playerState(NetSession::HostPlayer);
    auto m = milten.session->playerState(NetSession::HostPlayer);
    return d!=nullptr && d->x==-5 && m!=nullptr && m->x==-5;
    });
  check(ok, "host state reaches both clients");

  std::this_thread::sleep_for(std::chrono::milliseconds(NetSession::StateIntervalMs+10));
  ds.entityId = 15;
  ds.x = 110;
  check(diego.session->sendPlayerState(ds), "client sends again after StateIntervalMs");
  ok = runUntil({&host,&diego,&milten}, [&]{
    auto m = milten.session->playerState(diegoId);
    return m!=nullptr && m->x==110 && m->seq==2;
    });
  check(ok, "a newer state replaces the older one");

  // attacks: client -> host -> other client, and host -> clients
  std::vector<NetSession::PlayerAttack> hostAtk, diegoAtk, miltenAtk;
  auto collectAttacks = [&]{
    for(auto& a:host.session->takeAttacks())   hostAtk.push_back(a);
    for(auto& a:diego.session->takeAttacks())  diegoAtk.push_back(a);
    for(auto& a:milten.session->takeAttacks()) miltenAtk.push_back(a);
    };
  check(diego.session->sendAttack({77, 15, 0, 10, NetProtocol::AttackMove::SwingLeft}), "client sends an attack");
  check(diego.session->sendAttack({77, 11, 0, 10, NetProtocol::AttackMove::Swing}), "client sends an attack with a foreign character");
  check(!diego.session->sendAttack({77, 0, 0, 10, NetProtocol::AttackMove::Swing}), "an attack without a character is not sent");
  check(host.session->sendAttack({0, 10, 0, 15, NetProtocol::AttackMove::Parade}), "host sends an attack");
  ok = runUntil({&host,&diego,&milten}, [&]{
    collectAttacks();
    return !hostAtk.empty() && !diegoAtk.empty() && miltenAtk.size()>=2;
    });
  check(ok, "attacks reach the host and the other players");
  for(int i=0; i<50; ++i) { // let anything else sent arrive
    for(auto p:{&host,&diego,&milten})
      p->session->poll();
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
  collectAttacks();
  check(hostAtk.size()==1 && hostAtk[0].playerId==diegoId && hostAtk[0].entityId==15 && hostAtk[0].target==10 &&
        hostAtk[0].move==NetProtocol::AttackMove::SwingLeft, "the host gets the client's attack intact");
  check(miltenAtk.size()==2, "an attack with another player's character is dropped");
  check(diegoAtk.size()==1 && diegoAtk[0].playerId==NetSession::HostPlayer && diegoAtk[0].move==NetProtocol::AttackMove::Parade,
        "a player gets no attack of its own back");

  // items: client -> host -> other client, host -> clients; the host answers a take to its player only
  using NetProtocol::ItemMove;
  std::vector<NetSession::PlayerItem> hostItm, diegoItm, miltenItm;
  std::vector<NetSession::ItemTaken>  diegoAns, miltenAns;
  auto collectItems = [&]{
    for(auto& e:host.session->takeItems())     hostItm.push_back(e);
    for(auto& e:diego.session->takeItems())    diegoItm.push_back(e);
    for(auto& e:milten.session->takeItems())   miltenItm.push_back(e);
    for(auto& a:diego.session->takeAnswers())  diegoAns.push_back(a);
    for(auto& a:milten.session->takeAnswers()) miltenAns.push_back(a);
    };
  NetSession::PlayerItem take;
  take.entityId = 15; take.move = ItemMove::Take; take.item = 40; take.instance = 500; take.count = 2;
  NetSession::PlayerItem foreign = take;
  foreign.entityId = 11;
  NetSession::PlayerItem use;
  use.entityId = 10; use.move = ItemMove::Use; use.instance = 501; use.count = 1;
  check(diego.session->sendItem(take), "client takes an item");
  check(diego.session->sendItem(foreign), "client sends an item with a foreign character");
  check(host.session->sendItem(use), "host uses an item");
  ok = runUntil({&host,&diego,&milten}, [&]{
    collectItems();
    return !hostItm.empty() && !diegoItm.empty() && miltenItm.size()>=2;
    });
  check(ok, "items reach the host and the other players");
  host.session->answerTake(diegoId, {40, true});
  diego.session->answerTake(diegoId, {41, true}); // clients can't
  ok = runUntil({&host,&diego,&milten}, [&]{ collectItems(); return !diegoAns.empty(); });
  check(ok, "the host's answer reaches the player");
  for(int i=0; i<50; ++i) {
    for(auto p:{&host,&diego,&milten})
      p->session->poll();
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
  collectItems();
  check(hostItm.size()==1 && hostItm[0].playerId==diegoId && hostItm[0].item==40 && hostItm[0].count==2 &&
        hostItm[0].move==ItemMove::Take, "the host gets the client's take intact");
  check(miltenItm.size()==2 && diegoItm.size()==1 && diegoItm[0].playerId==NetSession::HostPlayer &&
        diegoItm[0].instance==501, "a take with another player's character is dropped, a use arrives intact");
  check(diegoAns.size()==1 && diegoAns[0].item==40 && diegoAns[0].granted && miltenAns.empty(),
        "only the player asking gets the answer");

  // inventories: client -> host -> other client, host -> clients; sent again only when they change (MP-23)
  constexpr int64_t Always = std::numeric_limits<int64_t>::max();
  NetSession::PlayerInventory dinv;
  dinv.playerId = 77; // ignored, the sender's id goes out
  dinv.entityId = 15;
  dinv.items    = {{500, 3, false, 0}, {600, 1, true, 0}, {700, 1, true, NetProtocol::FirstSpellSlot+1}};
  // what the host's world gives the client's character (MP-36): what its inventories are checked against
  host.session->setFirstInventory(diegoId, {{500, 3}, {600, 1}, {700, 1}});
  check(diego.session->sendInventory(dinv), "client sends its inventory");
  check(!diego.session->sendInventory(dinv), "an unchanged inventory is not sent again");
  NetSession::PlayerInventory hinv;
  hinv.entityId = 10;
  hinv.items    = {{800, 1, true, 0}};
  check(host.session->sendInventory(hinv), "host sends its inventory");
  std::optional<NetSession::PlayerInventory> hostInv, miltenInv, diegoHostInv, miltenHostInv;
  auto collectInventories = [&]{
    host.session->checkInventories();
    if(auto i = host.session->takeInventory(diegoId, Always))                  hostInv       = i;
    if(auto i = milten.session->takeInventory(diegoId, Always))                miltenInv     = i;
    if(auto i = diego.session->takeInventory(NetSession::HostPlayer, Always))  diegoHostInv  = i;
    if(auto i = milten.session->takeInventory(NetSession::HostPlayer, Always)) miltenHostInv = i;
    };
  ok = runUntil({&host,&diego,&milten}, [&]{
    collectInventories();
    return hostInv && miltenInv && diegoHostInv && miltenHostInv;
    });
  check(ok, "inventories reach the host and the other players");
  if(ok) {
    check(hostInv->playerId==diegoId && hostInv->entityId==15 && hostInv->items==dinv.items &&
          *miltenInv==*hostInv, "an inventory arrives intact with the sender's id");
    check(diegoHostInv->playerId==NetSession::HostPlayer && diegoHostInv->items==hinv.items,
          "the host's inventory arrives intact");
    }
  check(!diego.session->takeInventory(diegoId, Always), "a player gets no inventory of its own back");
  // a change waits for InventoryIntervalMs; one with another player's character is dropped by the host
  auto foreignInv = dinv;
  foreignInv.entityId = 11;
  for(int i=0; i<60; ++i) {
    for(auto p:{&host,&diego,&milten})
      p->session->poll();
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
  check(diego.session->sendInventory(foreignInv), "client sends an inventory with a foreign character");
  dinv.items[0].count = 2; // an arrow shot
  for(int i=0; i<60; ++i) {
    for(auto p:{&host,&diego,&milten})
      p->session->poll();
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
  check(diego.session->sendInventory(dinv), "a changed inventory is sent");
  hostInv.reset();
  miltenInv.reset();
  ok = runUntil({&host,&diego,&milten}, [&]{ collectInventories(); return hostInv && miltenInv; });
  check(ok && hostInv->entityId==15 && hostInv->items[0].count==2 && miltenInv->entityId==15,
        "an inventory with another player's character is dropped, the change arrives");
  // what is taken is the newest one up to the playback time; the ones before it go with it
  dinv.items[0].count = 1;
  for(int i=0; i<60; ++i) {
    for(auto p:{&host,&diego,&milten})
      p->session->poll();
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
  check(diego.session->sendInventory(dinv), "another change is sent");
  for(int i=0; i<60; ++i) { // let it arrive
    for(auto p:{&host,&diego,&milten})
      p->session->poll();
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
  host.session->checkInventories();
  const int64_t before = int64_t(hostInv->time); // the time of the one taken last, earlier than the new one's
  check(!host.session->takeInventory(diegoId, before), "an inventory waits for the playback to reach its time");
  auto newest = host.session->takeInventory(diegoId, Always);
  check(newest && newest->items[0].count==1 && !host.session->takeInventory(diegoId, Always),
        "the waiting inventory is taken once the playback reaches it");
  testInventoryChecks(host, diego, milten, dinv);

  // stats (MP-29): host -> clients, changes client -> host only
  {
  NetSession::PlayerStats hs, ds;
  hs.playerId = NetSession::HostPlayer; hs.entityId = 10;
  hs.stats.attributes = {40, 40, 10, 10, 20, 15, 0, 0};
  hs.stats.level = 1;
  ds.playerId = diegoId; ds.entityId = 15; ds.ack = 0;
  ds.stats.attributes = {30, 40, 0, 0, 10, 10, 0, 0};
  host.session->setStats(hs);
  host.session->setStats(ds);
  diego.session->setStats(hs); // clients can't
  check(host.session->playerStats(diegoId)!=nullptr && *host.session->playerStats(diegoId)==ds,
        "the host keeps the stats it sets");
  std::optional<NetSession::PlayerStats> own;
  ok = runUntil({&host,&diego,&milten}, [&]{
    if(auto o = diego.session->takeOwnStats()) own = o;
    auto mh = milten.session->playerStats(NetSession::HostPlayer);
    auto md = milten.session->playerStats(diegoId);
    return own && mh && md;
    });
  check(ok && *own==ds && *milten.session->playerStats(diegoId)==ds &&
        *milten.session->playerStats(NetSession::HostPlayer)==hs && !milten.session->takeOwnStats(),
        "stats reach every client, a player's own ones it takes once");
  NetSession::PlayerStatChange c;
  c.playerId = 77; // ignored
  c.entityId = 15; c.seq = 1; c.delta.attributes[0] = 50; c.delta.attributes[4] = 3;
  check(diego.session->sendStatChange(c), "a client sends a change of its stats");
  check(!host.session->sendStatChange(c), "the host sends no changes");
  std::vector<NetSession::PlayerStatChange> changes;
  ok = runUntil({&host,&diego,&milten}, [&]{
    for(auto& x:host.session->takeStatChanges()) changes.push_back(x);
    return !changes.empty();
    });
  check(ok && changes.size()==1 && changes[0].playerId==diegoId && changes[0].seq==1 && changes[0].delta==c.delta,
        "the host gets a client's change with the client's id");
  // an answer with the change applied and acknowledged; the same stats again are not sent
  for(int i=0; i<60; ++i) {
    for(auto p:{&host,&diego,&milten})
      p->session->poll();
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
  ds.ack = 1;
  ds.stats.attributes[0] = 40; ds.stats.attributes[4] = 13;
  host.session->setStats(ds);
  host.session->setStats(ds);
  own.reset();
  int got = 0;
  ok = runUntil({&host,&diego,&milten}, [&]{
    if(auto o = diego.session->takeOwnStats()) { own = o; ++got; }
    return own.has_value();
    });
  for(int i=0; i<30; ++i) {
    for(auto p:{&host,&diego,&milten})
      p->session->poll();
    if(diego.session->takeOwnStats()) ++got;
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
  check(ok && own->ack==1 && own->stats.attributes[4]==13 && got==1, "changed stats are sent once");
  }

  // hits: host -> clients only
  host.session->sendHit(1, {10, 15, 80, 20, NetSession::Hit::Effect|NetSession::Hit::Stumble});
  diego.session->sendHit(1, {15, 10, 0, 999, 0}); // clients can't
  std::vector<NetSession::Hit> diegoHits, miltenHits;
  ok = runUntil({&host,&diego,&milten}, [&]{
    for(auto& h:diego.session->takeHits())  diegoHits.push_back(h);
    for(auto& h:milten.session->takeHits()) miltenHits.push_back(h);
    return !diegoHits.empty() && !miltenHits.empty();
    });
  check(ok, "hits reach every client");
  check(diegoHits.size()==1 && diegoHits[0].attacker==10 && diegoHits[0].target==15 && diegoHits[0].hp==80 &&
        diegoHits[0].damage==20 && diegoHits[0].flags==(NetSession::Hit::Effect|NetSession::Hit::Stumble),
        "a hit arrives intact");
  check(host.session->takeHits().empty(), "the host takes no hits from anyone");

  // respawn: reaches every client once, a newcomer gets the character without the flag
  host.session->setAvatar({diegoId, 16, 0, 1, 2, 3, 45, NetSession::Avatar::Respawn});
  std::vector<NetSession::Avatar> diegoResp, miltenResp;
  ok = runUntil({&host,&diego,&milten}, [&]{
    for(auto& a:diego.session->takeRespawns())  diegoResp.push_back(a);
    for(auto& a:milten.session->takeRespawns()) miltenResp.push_back(a);
    return !diegoResp.empty() && !miltenResp.empty();
    });
  check(ok, "a respawn reaches every client");
  check(diegoResp.size()==1 && diegoResp[0].playerId==diegoId && diegoResp[0].entityId==16 && diegoResp[0].rotation==45 &&
        diegoResp[0].flags==NetSession::Avatar::Respawn && diego.session->avatar(diegoId)->entityId==16,
        "a respawn arrives intact and replaces the character");
  check(host.session->takeRespawns().empty(), "the host takes no respawns");

  // npcs: 30 and 31 spawned, then 31 gone, 30 moved (not sent), 32 new and 33 new with 30's old instance
  using Ent = NetSession::Entity;
  const auto Npc = NetProtocol::EntityKind::Npc;
  diego.session->setEntities(1, {{40, 0, Npc, 7}}); // clients can't
  host.session->setEntities(1, {{31, 0, Npc, 200, 1, 2, 3, 90, 50}, {30, 0, Npc, 100, 4, 5, 6, 0, 40, Ent::Unconscious}});
  ok = runUntil({&host,&diego,&milten}, [&]{
    return diego.session->entities(1).size()==2 && milten.session->entities(1).size()==2;
    });
  check(ok, "npcs reach every client");
  check(host.session->entitiesVersion()==0 && diego.session->entitiesVersion()==2, "only clients count npc changes");
  if(ok) {
    auto& e = diego.session->entities(1).at(30);
    check(e.instance==100 && e.x==4 && e.hp==40 && e.flags==Ent::Unconscious, "an npc arrives intact");
    }
  host.session->setEntities(1, {{30, 0, Npc, 100, 7, 8, 9, 0, 0, Ent::Dead}, {32, 0, Npc, 300}, {33, 0, Npc, 100}});
  ok = runUntil({&host,&diego,&milten}, [&]{
    return diego.session->entities(1).count(33)>0 && milten.session->entities(1).count(33)>0;
    });
  check(ok && diego.session->entities(1).count(31)==0 && diego.session->entities(1).size()==3,
        "npcs gone from the host's world are despawned, new ones spawned");
  check(ok && diego.session->entities(1).at(30).x==4, "a known npc isn't sent again");
  check(diego.session->entitiesVersion()==5, "every spawn and despawn counts");
  host.session->setEntities(1, {{30, 0, Npc, 101}, {32, 0, Npc, 300}, {33, 0, Npc, 100}});
  ok = runUntil({&host,&diego,&milten}, [&]{ return diego.session->entities(1).at(30).instance==101; });
  check(ok, "an id naming another npc is spawned again");

  // items on the ground are entities too, with a count and an orientation (MP-22)
  const auto Item = NetProtocol::EntityKind::Item;
  Ent gold{34, 0, Item, 500, 10, 20, 30, 0, 0, Ent::Dynamic};
  gold.count = 25;
  gold.axes  = {0,0,1, 0,1,0, -1,0,0};
  host.session->setEntities(1, {{30, 0, Npc, 101}, {32, 0, Npc, 300}, {33, 0, Npc, 100}, gold});
  ok = runUntil({&host,&diego,&milten}, [&]{ return diego.session->entities(1).count(34)>0; });
  check(ok && diego.session->entities(1).at(34).kind==Item && diego.session->entities(1).at(34).count==25 &&
        diego.session->entities(1).at(34).axes==gold.axes, "an item arrives intact");
  host.session->setEntities(1, {{30, 0, Npc, 101}, {32, 0, Npc, 300}, {33, 0, Npc, 100}});
  ok = runUntil({&host,&diego,&milten}, [&]{ return diego.session->entities(1).count(34)==0; });
  check(ok, "an item taken from the ground is despawned");

  testNpcStates(host, diego, milten);

  // mobs (MP-24): the host sends every change of its mobs, the clients send what their characters did
  using Mob = NetSession::MobState;
  diego.session->setMob({1, 50, 1}); // clients can't
  host.session->setMob({1, 50, 1, Mob::Cracked, NetProtocol::MobTrigger::Trigger, diegoId});
  host.session->setMob({1, 51, 0, 0, NetProtocol::MobTrigger::None, 0, {{600, 3}}});
  std::vector<Mob> diegoMobs, miltenMobs;
  ok = runUntil({&host,&diego,&milten}, [&]{
    for(auto& m:diego.session->takeMobChanges())  diegoMobs.push_back(m);
    for(auto& m:milten.session->takeMobChanges()) miltenMobs.push_back(m);
    return diegoMobs.size()>=2 && miltenMobs.size()>=2;
    });
  check(ok, "mob changes reach every client");
  check(ok && miltenMobs[0].mob==50 && miltenMobs[0].state==1 && miltenMobs[0].flags==Mob::Cracked &&
        miltenMobs[0].trigger==NetProtocol::MobTrigger::Trigger && miltenMobs[1].items.size()==1,
        "a mob change arrives intact, with its trigger");
  check(ok && diegoMobs[0].trigger==NetProtocol::MobTrigger::None, "the trigger of a player's own change is left out");
  check(diego.session->mobs(1).size()==2 && diego.session->mobs(1).at(50).trigger==NetProtocol::MobTrigger::None,
        "a client keeps the mobs without their triggers");
  host.session->setMob({1, 50, 1, Mob::Cracked});
  host.session->setMob({1, 51, 1, 0, NetProtocol::MobTrigger::None, 0, {{600, 3}}});
  diegoMobs.clear();
  ok = runUntil({&host,&diego,&milten}, [&]{
    for(auto& m:diego.session->takeMobChanges()) diegoMobs.push_back(m);
    return !diegoMobs.empty();
    });
  check(ok && diegoMobs.size()==1 && diegoMobs[0].mob==51, "an unchanged mob is not sent again");

  NetSession::PlayerMob dmob{0, 16, 1, 51, NetProtocol::MobMove::Take, NetProtocol::NoMobState, 0,
                             NetProtocol::MobTrigger::None, 600, 2};
  check(diego.session->sendMob(dmob), "client sends what its character did with a mob");
  check(!host.session->sendMob(dmob), "the host sends no mob use");
  auto foreignMob = dmob;
  foreignMob.entityId = 10;
  diego.session->sendMob(foreignMob);
  std::vector<NetSession::PlayerMob> hostMobs;
  ok = runUntil({&host,&diego,&milten}, [&]{
    for(auto& m:host.session->takePlayerMobs()) hostMobs.push_back(m);
    return !hostMobs.empty();
    });
  runUntil({&host,&diego,&milten}, [&]{
    for(auto& m:host.session->takePlayerMobs()) hostMobs.push_back(m);
    return false;
    });
  check(ok && hostMobs.size()==1 && hostMobs[0].playerId==diegoId && hostMobs[0].count==2,
        "the host gets a player's mob use, not one with another's character");
  host.session->answerMobTake(diegoId, {1, 51, 600, 2, 1});
  std::vector<NetSession::MobTaken> diegoAnswers;
  ok = runUntil({&host,&diego,&milten}, [&]{
    for(auto& a:diego.session->takeMobAnswers()) diegoAnswers.push_back(a);
    return !diegoAnswers.empty();
    });
  check(ok && diegoAnswers[0].granted==1 && milten.session->takeMobAnswers().empty(),
        "the answer to a take from a container reaches only its player");

  // movers (MP-32): the host sends every change of its movers, a newcomer gets the latest of each
  using Mover = NetSession::MoverState;
  diego.session->setMover({1, 3, NetProtocol::MoverMotion::Open, 0, 0, 2, 0}); // clients can't
  host.session->setMover({1, 3, NetProtocol::MoverMotion::Open, 0, 0, 2, 0});
  host.session->setMover({1, 3, NetProtocol::MoverMotion::Open, 0, 0, 2, 0});
  host.session->setMover({1, 3, NetProtocol::MoverMotion::Idle, 0, 2, 2, 0});
  host.session->setMover({1, 4, NetProtocol::MoverMotion::Loop, 0, 0, NetProtocol::NoMoverFrame, 0});
  host.session->setMover({9, 5, NetProtocol::MoverMotion::Loop, 0, 0, NetProtocol::NoMoverFrame, 0}); // no such world
  std::vector<Mover> miltenMovers;
  ok = runUntil({&host,&diego,&milten}, [&]{
    for(auto& m:milten.session->takeMoverChanges()) miltenMovers.push_back(m);
    return miltenMovers.size()>=3;
    });
  check(ok && miltenMovers.size()==3 && miltenMovers[0].motion==NetProtocol::MoverMotion::Open &&
        miltenMovers[1].motion==NetProtocol::MoverMotion::Idle && miltenMovers[1].frame==2 && miltenMovers[2].mover==4,
        "mover changes reach the clients in order, an unchanged one not again");
  check(diego.session->movers(1).size()==2 && diego.session->movers(1).at(3).frame==2,
        "a client keeps the latest state of every mover");

  // what the host's scripts showed for a player's character (MP-30) goes to that player only
  host.session->sendNotice(diegoId, {NetProtocol::ScriptNotice::Kind::Print, "Experience + 40", "FONT_OLD_10_WHITE.TGA", -1, 55, 2});
  host.session->sendNotice(diegoId, {NetProtocol::ScriptNotice::Kind::Sound, "LEVELUP"});
  host.session->sendNotice(NetSession::HostPlayer, {NetProtocol::ScriptNotice::Kind::Sound, "LEVELUP"});
  diego.session->sendNotice(milten.session->playerId(), {NetProtocol::ScriptNotice::Kind::Sound, "LEVELUP"}); // clients can't
  std::vector<NetSession::ScriptNotice> diegoNotices;
  ok = runUntil({&host,&diego,&milten}, [&]{
    for(auto& n:diego.session->takeNotices()) diegoNotices.push_back(n);
    return diegoNotices.size()>=2;
    });
  check(ok && diegoNotices[0].text=="Experience + 40" && diegoNotices[0].y==55 &&
        diegoNotices[1].kind==NetProtocol::ScriptNotice::Kind::Sound, "notices reach their player in order");
  runUntil({&host,&diego,&milten}, [&]{ return false; });
  check(milten.session->takeNotices().empty() && host.session->takeNotices().empty() && diego.session->takeNotices().empty(),
        "notices reach no other player");

  // a spell that reached a player's character on the host goes to that player only; heals go to the host (MP-33)
  host.session->sendMagicHit(diegoId, {7, 16, 3});
  host.session->sendMagicHit(NetSession::HostPlayer, {7, 1, 3});
  diego.session->sendMagicHit(milten.session->playerId(), {7, 16, 3}); // clients can't
  std::vector<NetSession::MagicHit> diegoMagic;
  ok = runUntil({&host,&diego,&milten}, [&]{
    for(auto& m:diego.session->takeMagicHits()) diegoMagic.push_back(m);
    return !diegoMagic.empty();
    });
  check(ok && diegoMagic.size()==1 && diegoMagic[0]==NetSession::MagicHit{7, 16, 3}, "a spell reaches its player");
  check(diego.session->sendAttributeChange({0, 21, NetProtocol::Attribute::HitPoints, 40}), "a client sends a heal");
  check(!host.session->sendAttributeChange({0, 16, NetProtocol::Attribute::HitPoints, 40}), "the host sends no heals");
  std::vector<NetSession::AttributeChange> heals;
  ok = runUntil({&host,&diego,&milten}, [&]{
    for(auto& c:host.session->takeAttributeChanges()) heals.push_back(c);
    return !heals.empty();
    });
  check(ok && heals.size()==1 && heals[0].playerId==diegoId && heals[0].target==21 && heals[0].value==40,
        "a heal reaches the host with its sender");
  check(milten.session->takeMagicHits().empty() && host.session->takeMagicHits().empty(), "spells reach no other player");

  // creatures a client summons go to the host, next to the client's own character only (MP-34)
  const auto w = host.session->worldId();
  check(diego.session->sendSummon({0, 16, w, 0x999, 2}), "a client sends a summon");
  check(diego.session->sendSummon({0, 15, w, 0x999, 1}), "a summon next to another character is sent too");
  check(!diego.session->sendSummon({0, 16, w, 0x999, 0}), "a summon of nothing isn't sent");
  check(!host.session->sendSummon({0, 10, w, 0x999, 1}), "the host sends no summons");
  std::vector<NetSession::PlayerSummon> summoned;
  ok = runUntil({&host,&diego,&milten}, [&]{
    for(auto& c:host.session->takeSummons()) summoned.push_back(c);
    return !summoned.empty();
    });
  runUntil({&host,&diego,&milten}, [&]{
    for(auto& c:host.session->takeSummons()) summoned.push_back(c);
    return false;
    });
  check(ok && summoned.size()==1 && summoned[0]==NetSession::PlayerSummon{diegoId, 16, w, 0x999, 2},
        "a summon reaches the host with its sender, only next to the sender's character");

  Player gorn;
  gorn.session = NetSession::connect("127.0.0.1", port, "Gorn");
  gorn.attach("Gorn");
  ok = runUntil({&host,&diego,&milten,&gorn}, [&]{
    return gorn.session->avatar(diegoId)!=nullptr && gorn.session->entities(1).size()==3;
    });
  check(ok && gorn.session->avatar(diegoId)->entityId==16 && gorn.session->avatar(diegoId)->flags==0 &&
        gorn.session->takeRespawns().empty(), "a newcomer gets a respawned character as a plain one");
  check(ok && gorn.session->entities(1).at(30).instance==101 && gorn.session->entities(1).at(32).instance==300,
        "a newcomer gets the npcs as they are now");
  ok = runUntil({&host,&diego,&milten,&gorn}, [&]{ return gorn.session->mobs(1).size()==2; });
  {
  auto gm = gorn.session->takeMobChanges();
  check(ok && gm.size()==2 && gm[0].trigger==NetProtocol::MobTrigger::None && gm[1].state==1,
        "a newcomer gets every changed mob as it is now, without triggers");
  }
  ok = runUntil({&host,&diego,&milten,&gorn}, [&]{ return gorn.session->movers(1).size()==2; });
  {
  auto gm = gorn.session->takeMoverChanges();
  check(ok && gm.size()==2 && gm[0].mover==3 && gm[0].motion==NetProtocol::MoverMotion::Idle && gm[1].mover==4,
        "a newcomer gets every changed mover as it is now");
  }
  {
  auto gd = gorn.session->takeInventory(diegoId, std::numeric_limits<int64_t>::max());
  auto gh = gorn.session->takeInventory(NetSession::HostPlayer, std::numeric_limits<int64_t>::max());
  check(gd && gd->playerId==diegoId && gd->items[0].count==1 && gh && gh->items.size()==1 && gh->items[0].instance==800,
        "a newcomer gets the latest inventory of every player");
  }
  ok = runUntil({&host,&diego,&milten,&gorn}, [&]{
    return gorn.session->playerStats(diegoId)!=nullptr && gorn.session->playerStats(NetSession::HostPlayer)!=nullptr;
    });
  check(ok && gorn.session->playerStats(diegoId)->stats.attributes[4]==13 && !gorn.session->takeOwnStats(),
        "a newcomer gets the latest stats of every player");
  gorn.session.reset();
  ok = runUntil({&host,&diego,&milten}, [&]{ return diego.saw("Gorn left the game"); });
  check(ok, "the newcomer leaves again");

  const auto miltenId = milten.session->playerId();
  // worlds (MP-38, MP-31): the host's first world keeps the id of Welcome; a world it loads later gets a new one, and
  // every player is sent there
  check(host.session->worldId()==1 && diego.session->worldId()==1 && host.session->playerWorld(diegoId)==1,
        "every player starts in the host's world");
  check(host.session->attachWorld("NEWWORLD.ZEN")==1, "the host's first world takes the id of the session");
  check(diego.session->attachWorld("NEWWORLD.ZEN")==1, "a client's world is the one of its player");
  check(!diego.session->takeWorldChange(), "no world change before the host has one");

  // passages: a client asks the host, only with its own character in the world it is in, at most every PortalIntervalMs
  check(!host.session->sendPortal({0, 23, 1, "ADDONWORLD.ZEN", "ADW_ENTRANCE"}), "the host asks nobody");
  check(diego.session->sendPortal({0, 16, 1, "ADDONWORLD.ZEN", "ADW_ENTRANCE"}), "a client asks to go through a passage");
  check(!diego.session->sendPortal({0, 16, 1, "ADDONWORLD.ZEN", "ADW_ENTRANCE"}), "a client doesn't ask again at once");
  check(milten.session->sendPortal({0, 16, 1, "ADDONWORLD.ZEN", ""}), "a client may name another's character");
  std::vector<NetSession::PlayerPortal> asked;
  runUntil({&host,&diego,&milten}, [&]{
    for(auto& p:host.session->takePortals()) asked.push_back(p);
    return false;
    });
  check(asked.size()==1 && asked[0].playerId==diegoId && asked[0].entityId==16 && asked[0].name=="ADDONWORLD.ZEN" &&
        asked[0].wayPoint=="ADW_ENTRANCE", "the host gets a passage of a player's own character only");

  host.session->setArrival("ADW_ENTRANCE");
  check(host.session->attachWorld("ADDONWORLD.ZEN")==2 && host.session->worldId()==2 &&
        host.session->entities(1).empty() && host.session->arrival(2)=="ADW_ENTRANCE",
        "a world loaded later gets a new id, the old one is dropped");
  check(host.session->playerWorld(miltenId)==2 && host.session->avatar(miltenId)==nullptr,
        "the players' characters are spawned again in the host's new world");
  std::optional<NetSession::ChangeWorld> dch, mch;
  ok = runUntil({&host,&diego,&milten}, [&]{
    if(!dch) dch = diego.session->takeWorldChange();
    if(!mch) mch = milten.session->takeWorldChange();
    return dch && mch;
    });
  check(ok && dch->world==2 && dch->name=="ADDONWORLD.ZEN" && dch->wayPoint=="ADW_ENTRANCE" && mch->world==2,
        "every client is sent to the host's new world, to the passage's waypoint");
  check(diego.session->worldId()==2 && diego.session->worldName()=="ADDONWORLD.ZEN" &&
        diego.session->entities(1).empty() && diego.session->arrival(2)=="ADW_ENTRANCE" &&
        !diego.session->takeWorldChange(), "a client leaves what it had of the old world behind");
  check(!diego.session->takeJoinedWorld(), "a world change is no join");

  host.session->setAvatar({diegoId, 21, 0, 1, 2, 3, 0});
  host.session->setAvatar({NetSession::HostPlayer, 23, 0, 0, 0, 0, 0});
  host.session->setEntities(2, {{60, 0, Npc, 100}});
  ok = runUntil({&host,&diego,&milten}, [&]{
    return diego.session->entities(2).count(60)>0 && milten.session->entities(2).count(60)>0;
    });
  check(ok && diego.session->avatar(diegoId)->world==2, "the clients get the new world's npcs and characters");
  diego.session->sendMob(dmob); // about world 1, which the host has left
  hostMobs.clear();
  runUntil({&host,&diego,&milten}, [&]{
    for(auto& m:host.session->takePlayerMobs()) hostMobs.push_back(m);
    return false;
    });
  check(hostMobs.empty(), "the host ignores what a player does in a world its character is not in");
  {
  NetSession::PlayerState ds;
  ds.entityId = 21;
  ok = runUntil({&host,&diego,&milten}, [&]{
    diego.session->sendPlayerState(ds);
    return host.session->playerState(diegoId)!=nullptr;
    });
  check(ok, "the characters move on in the new world");
  }

  // leaving
  milten.session.reset();
  ok = runUntil({&host,&diego}, [&]{ return diego.saw("Milten left the game") && host.saw("Milten left the game"); });
  check(ok, "a leaving client is announced");
  check(diego.session->avatar(miltenId)==nullptr && host.session->avatar(miltenId)==nullptr,
        "the character of a leaving player is forgotten");
  check(host.session->playerState(diegoId)!=nullptr, "states of the remaining players stay");
  check(host.session->playerCount()==2 && diego.session->playerCount()==2, "player lists shrink");
  check(diego.session->avatar(NetSession::HostPlayer)!=nullptr && host.session->avatar(NetSession::HostPlayer)!=nullptr,
        "characters of the remaining players stay");

  // host gone: the client notices and closes
  host.session.reset();
  ok = runUntil({&diego}, [&]{ return diego.session->state()==NetSession::State::Closed; });
  check(ok, "client notices the host is gone");
  check(!diego.session->sendChat("anyone?"), "no chat once closed");
  check(diego.session->entities(1).empty(), "the npcs are forgotten once closed");
  }

void testNoHost(uint16_t port) {
  // nobody listens on this port: the client gives up and reports it
  Player lost;
  lost.session = NetSession::connect("127.0.0.1", port, "Lester");
  if(lost.session==nullptr) {
    check(false, "client starts connecting");
    return;
    }
  lost.attach("Lester");
  bool ok = runUntil({&lost}, [&]{ return lost.session->state()==NetSession::State::Closed; });
  check(ok, "connecting to nobody fails");
  check(lost.saw("Unable to connect to the host"), "failure is reported");
  }

bool parsePort(const char* str, uint16_t& port) {
  char* end = nullptr;
  long  v   = std::strtol(str, &end, 10);
  if(end==str || *end!='\0' || v<=0 || v>65535)
    return false;
  port = uint16_t(v);
  return true;
  }

}

int main(int argc, char** argv) {
  uint16_t port = 0;
  if(argc!=2 || !parsePort(argv[1], port)) {
    std::fprintf(stderr, "usage: %s <port>\n", argv[0]);
    return 2;
    }
  testSession(port);
  testNoHost(port);
  if(failures>0) {
    std::fprintf(stderr, "%d check(s) failed\n", failures);
    return 1;
    }
  std::printf("all checks passed\n");
  return 0;
  }
