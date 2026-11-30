// NetProtocol test, run in a single process:
//  - every message survives an encode/decode round trip, malformed packets are refused;
//  - over a real NetTransport on localhost, a client with the current protocol version is
//    welcomed and can chat, while a client with another version is rejected with a message
//    and disconnected.
// Usage: NetProtocolTest <port>. Exits with 0 on success.

#include "net/netprotocol.h"
#include "net/nettransport.h"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

using namespace NetProtocol;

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

template<class T>
const T* roundTrip(const T& msg, std::optional<Message>& storage) {
  auto pkg = encode(msg);
  storage = decode(pkg.data(), pkg.size());
  return storage ? std::get_if<T>(&*storage) : nullptr;
  }

void testEncoding() {
  std::optional<Message> s;

  auto hello = roundTrip(Hello{Version, "Diego"}, s);
  check(hello!=nullptr && hello->version==Version && hello->name=="Diego", "Hello round trip");

  auto welcome = roundTrip(Welcome{7, "NEWWORLD.ZEN", 0x1122334455667788ull, 3}, s);
  check(welcome!=nullptr && welcome->playerId==7 && welcome->worldName=="NEWWORLD.ZEN" &&
        welcome->serverTick==0x1122334455667788ull && welcome->worldId==3, "Welcome round trip");
  auto noWorldWelcome = encode(Welcome{7, "NEWWORLD.ZEN", 1, NoWorld});
  check(!decode(noWorldWelcome.data(), noWorldWelcome.size()), "Welcome without world is refused");

  // worlds (MP-38)
  auto info = roundTrip(WorldInfo{5, "ADDONWORLD.ZEN"}, s);
  check(info!=nullptr && info->world==5 && info->name=="ADDONWORLD.ZEN", "WorldInfo round trip");
  auto noWorldInfo = encode(WorldInfo{NoWorld, "ADDONWORLD.ZEN"});
  check(!decode(noWorldInfo.data(), noWorldInfo.size()), "WorldInfo without world is refused");
  auto noNameInfo = encode(WorldInfo{5, ""});
  check(!decode(noNameInfo.data(), noNameInfo.size()), "WorldInfo without name is refused");
  // passages (MP-31)
  auto portal = roundTrip(PlayerPortal{2, 17, 1, "ADDONWORLD.ZEN", "ADW_ENTRANCE"}, s);
  check(portal!=nullptr && portal->playerId==2 && portal->entityId==17 && portal->world==1 &&
        portal->name=="ADDONWORLD.ZEN" && portal->wayPoint=="ADW_ENTRANCE", "PlayerPortal round trip");
  auto noIdPortal = encode(PlayerPortal{2, 0, 1, "ADDONWORLD.ZEN", ""});
  check(!decode(noIdPortal.data(), noIdPortal.size()), "PlayerPortal without character is refused");
  auto noWorldPortal = encode(PlayerPortal{2, 17, NoWorld, "ADDONWORLD.ZEN", ""});
  check(!decode(noWorldPortal.data(), noWorldPortal.size()), "PlayerPortal without world is refused");
  auto noNamePortal = encode(PlayerPortal{2, 17, 1, "", ""});
  check(!decode(noNamePortal.data(), noNamePortal.size()), "PlayerPortal without a world to go to is refused");
  auto change = roundTrip(ChangeWorld{3, "OLDWORLD.ZEN", ""}, s);
  check(change!=nullptr && change->world==3 && change->name=="OLDWORLD.ZEN" && change->wayPoint.empty(),
        "ChangeWorld round trip");
  auto noWorldChange = encode(ChangeWorld{NoWorld, "OLDWORLD.ZEN", ""});
  check(!decode(noWorldChange.data(), noWorldChange.size()), "ChangeWorld without world is refused");
  auto noNameChange = encode(ChangeWorld{3, "", "WP"});
  check(!decode(noNameChange.data(), noNameChange.size()), "ChangeWorld without name is refused");
  auto longWp = roundTrip(ChangeWorld{3, "OLDWORLD.ZEN", std::string(MaxWayPointLength+10, 'W')}, s);
  check(longWp!=nullptr && longWp->wayPoint.size()==MaxWayPointLength, "ChangeWorld waypoint is limited");
  auto noWorldSpawn = encode(PlayerSpawn{4, 17, NoWorld});
  check(!decode(noWorldSpawn.data(), noWorldSpawn.size()), "PlayerSpawn without world is refused");
  auto noWorldEnt = encode(SpawnEntity{21, NoWorld, EntityKind::Npc, 0x1234});
  check(!decode(noWorldEnt.data(), noWorldEnt.size()), "SpawnEntity without world is refused");
  auto noWorldDespawn = encode(DespawnEntity{21, NoWorld});
  check(!decode(noWorldDespawn.data(), noWorldDespawn.size()), "DespawnEntity without world is refused");
  auto noWorldMob = encode(MobState{NoWorld, 120});
  check(!decode(noWorldMob.data(), noWorldMob.size()), "MobState without world is refused");
  auto noWorldUse = encode(PlayerMob{2, 17, NoWorld, 120});
  check(!decode(noWorldUse.data(), noWorldUse.size()), "PlayerMob without world is refused");
  auto noWorldTaken = encode(MobTaken{NoWorld, 7, 0x200, 10, 4});
  check(!decode(noWorldTaken.data(), noWorldTaken.size()), "MobTaken without world is refused");
  NpcStates noWorldNpcs;
  auto noWorldNpcsPkg = encode(noWorldNpcs);
  check(!decode(noWorldNpcsPkg.data(), noWorldNpcsPkg.size()), "NpcStates without world is refused");

  auto reject = roundTrip(Reject{RejectReason::ServerFull, Version, "8/8"}, s);
  check(reject!=nullptr && reject->reason==RejectReason::ServerFull && reject->text=="8/8", "Reject round trip");

  auto chat = roundTrip(Chat{3, "Hello, Khorinis! \xC5\xBC\xC3\xB3\xC5\x82w"}, s);
  check(chat!=nullptr && chat->playerId==3 && chat->text=="Hello, Khorinis! \xC5\xBC\xC3\xB3\xC5\x82w", "Chat round trip");

  auto joined = roundTrip(PlayerJoined{4, "Lares"}, s);
  check(joined!=nullptr && joined->playerId==4 && joined->name=="Lares", "PlayerJoined round trip");

  auto left = roundTrip(PlayerLeft{4}, s);
  check(left!=nullptr && left->playerId==4, "PlayerLeft round trip");

  auto spawn = roundTrip(PlayerSpawn{4, 17, 2, 1.5f, -200.25f, 3e4f, 270.f, PlayerSpawn::Respawn}, s);
  check(spawn!=nullptr && spawn->playerId==4 && spawn->entityId==17 && spawn->world==2 && spawn->x==1.5f &&
        spawn->y==-200.25f && spawn->z==3e4f && spawn->rotation==270.f && spawn->flags==PlayerSpawn::Respawn,
        "PlayerSpawn round trip");
  auto badSpawn = encode(PlayerSpawn{4, 17, 2, 0, 0, 0, 0, 0x02});
  check(!decode(badSpawn.data(), badSpawn.size()), "PlayerSpawn with unknown flags is refused");
  auto nanSpawn = encode(PlayerSpawn{4, 17, 2, std::numeric_limits<float>::quiet_NaN(), 0, 0, 0});
  check(!decode(nanSpawn.data(), nanSpawn.size()), "PlayerSpawn with NaN position is refused");
  auto noIdSpawn = encode(PlayerSpawn{4, 0, 2, 0, 0, 0, 0});
  check(!decode(noIdSpawn.data(), noIdSpawn.size()), "PlayerSpawn without entity id is refused");

  auto state = roundTrip(PlayerState{4, 17, 0xFFFFFFF0u, 123456, -1.f, 2.5f, 3e5f, 90.f, 0x18003, 2, 1, 3, 0x1234}, s);
  check(state!=nullptr && state->playerId==4 && state->entityId==17 && state->seq==0xFFFFFFF0u &&
        state->time==123456 && state->x==-1.f && state->y==2.5f && state->z==3e5f && state->rotation==90.f &&
        state->bodyState==0x18003 && state->anim==2 && state->walkMode==1 && state->weaponState==3 &&
        state->spell==0x1234,
        "PlayerState round trip");
  check(state!=nullptr && state->anims.empty(), "PlayerState without mob animations round trip");
  PlayerState diver{4, 17, 3};
  diver.walkMode = 16; // WalkBit::WM_Dive
  diver.pitch    = -40.f;
  diver.flags    = PlayerState::Torch;
  auto dv = roundTrip(diver, s);
  check(dv!=nullptr && dv->walkMode==16 && dv->pitch==-40.f && dv->flags==PlayerState::Torch,
        "PlayerState of a diver with a torch round trip");
  diver.pitch = 91.f;
  auto steep = encode(diver);
  check(!decode(steep.data(), steep.size()), "PlayerState with pitch beyond 90 degrees is refused");
  diver.pitch = 0.f;
  diver.flags = uint8_t(PlayerState::AllFlags+1);
  auto diverFlags = encode(diver);
  check(!decode(diverFlags.data(), diverFlags.size()), "PlayerState with unknown flags is refused");
  PlayerState mobUser{4, 17, 2};
  mobUser.anims = {"T_DOOR_FRONT_S0_2_S1", "S_CHESTSMALL_S1"};
  auto mu = roundTrip(mobUser, s);
  check(mu!=nullptr && mu->anims==mobUser.anims, "PlayerState with mob animations round trip");
  mobUser.anims = {"A", "B", "C", "D", "E"};
  auto mu4 = roundTrip(mobUser, s);
  check(mu4!=nullptr && mu4->anims.size()==MaxNpcAnims, "PlayerState animations are limited to MaxNpcAnims");
  mobUser.anims = {""};
  auto emptyMobAnim = encode(mobUser);
  check(!decode(emptyMobAnim.data(), emptyMobAnim.size()), "PlayerState with an empty animation name is refused");
  auto infState = encode(PlayerState{4, 17, 1, 0, 0, 0, 0, std::numeric_limits<float>::infinity()});
  check(!decode(infState.data(), infState.size()), "PlayerState with infinite rotation is refused");
  auto noIdState = encode(PlayerState{4, 0, 1});
  check(!decode(noIdState.data(), noIdState.size()), "PlayerState without entity id is refused");
  auto cutState = encode(PlayerState{4, 17, 1});
  check(!decode(cutState.data(), cutState.size()-1), "truncated PlayerState is refused");

  // day 12, 21:37 in game milliseconds
  auto time = roundTrip(WorldTime{((12*24+21)*60+37)*60000ll}, s);
  check(time!=nullptr && time->time==((12*24+21)*60+37)*60000ll, "WorldTime round trip");
  auto negTime = encode(WorldTime{-1});
  check(!decode(negTime.data(), negTime.size()), "negative WorldTime is refused");
  auto cutTime = encode(WorldTime{1});
  check(!decode(cutTime.data(), cutTime.size()-1), "truncated WorldTime is refused");

  auto attack = roundTrip(PlayerAttack{3, 17, 98765, 21, AttackMove::SwingLeft}, s);
  check(attack!=nullptr && attack->playerId==3 && attack->entityId==17 && attack->time==98765 &&
        attack->target==21 && attack->move==AttackMove::SwingLeft, "PlayerAttack round trip");
  auto noIdAttack = encode(PlayerAttack{3, 0, 1, 0, AttackMove::Swing});
  check(!decode(noIdAttack.data(), noIdAttack.size()), "PlayerAttack without entity id is refused");
  auto shot = roundTrip(PlayerAttack{3, 17, 98765, 0, AttackMove::Shoot, 2.5f, 0.25f, -1.5f}, s);
  check(shot!=nullptr && shot->move==AttackMove::Shoot && shot->target==0 &&
        shot->dx==2.5f && shot->dy==0.25f && shot->dz==-1.5f, "PlayerAttack shot round trip");
  auto nanShot = encode(PlayerAttack{3, 17, 1, 0, AttackMove::Shoot, std::nanf(""), 0, 0});
  check(!decode(nanShot.data(), nanShot.size()), "PlayerAttack shot with NaN direction is refused");
  auto invest = roundTrip(PlayerAttack{3, 17, 555, 21, AttackMove::Invest, 0, 0, 0, 0x2345}, s);
  check(invest!=nullptr && invest->move==AttackMove::Invest && invest->spell==0x2345 && invest->level==0,
        "PlayerAttack invest round trip");
  auto release = roundTrip(PlayerAttack{3, 17, 666, 21, AttackMove::Release, 0, 0, 0, 0x2345}, s);
  check(release!=nullptr && release->move==AttackMove::Release && release->spell==0x2345 && release->level==0,
        "PlayerAttack release round trip");
  auto noSpellRelease = encode(PlayerAttack{3, 17, 1, 0, AttackMove::Release});
  check(!decode(noSpellRelease.data(), noSpellRelease.size()), "PlayerAttack release without spell is refused");
  auto cast = roundTrip(PlayerAttack{3, 17, 777, 0, AttackMove::Cast, 0.5f, -0.5f, 3.f, 0x2345, 4}, s);
  check(cast!=nullptr && cast->move==AttackMove::Cast && cast->spell==0x2345 && cast->level==4 &&
        cast->dx==0.5f && cast->dy==-0.5f && cast->dz==3.f, "PlayerAttack cast round trip");
  auto noSpellCast = encode(PlayerAttack{3, 17, 1, 0, AttackMove::Cast, 0, 0, 0, 0, 1});
  check(!decode(noSpellCast.data(), noSpellCast.size()), "PlayerAttack cast without spell is refused");
  auto spellSwing = encode(PlayerAttack{3, 17, 1, 0, AttackMove::Swing, 0, 0, 0, 0x2345});
  check(!decode(spellSwing.data(), spellSwing.size()), "PlayerAttack swing with spell is refused");
  auto noLevelCast = encode(PlayerAttack{3, 17, 1, 0, AttackMove::Cast, 0, 0, 0, 0x2345, 0});
  check(!decode(noLevelCast.data(), noLevelCast.size()), "PlayerAttack cast without level is refused");
  auto highLevelCast = encode(PlayerAttack{3, 17, 1, 0, AttackMove::Cast, 0, 0, 0, 0x2345, uint8_t(MaxSpellLevel+1)});
  check(!decode(highLevelCast.data(), highLevelCast.size()), "PlayerAttack cast above the highest level is refused");
  auto badMove = encode(PlayerAttack{3, 17, 1, 0, AttackMove(10)});
  check(!decode(badMove.data(), badMove.size()), "PlayerAttack with unknown move is refused");
  auto cutAttack = encode(PlayerAttack{3, 17, 1, 0, AttackMove::Finish});
  check(!decode(cutAttack.data(), cutAttack.size()-1), "truncated PlayerAttack is refused");

  auto hit = roundTrip(Hit{17, 21, 115, 45, Hit::Effect|Hit::Stumble|Hit::DontKill}, s);
  check(hit!=nullptr && hit->attacker==17 && hit->target==21 && hit->hp==115 && hit->damage==45 &&
        hit->flags==(Hit::Effect|Hit::Stumble|Hit::DontKill), "Hit round trip");
  auto noTargetHit = encode(Hit{17, 0, 1, 1, 0});
  check(!decode(noTargetHit.data(), noTargetHit.size()), "Hit without target is refused");
  auto negHit = encode(Hit{17, 21, -5, 1, 0});
  check(!decode(negHit.data(), negHit.size()), "Hit with negative hit points is refused");
  auto dead = roundTrip(Hit{17, 21, 0, 3, Hit::Effect|Hit::Dead}, s);
  check(dead!=nullptr && dead->hp==0 && dead->flags==(Hit::Effect|Hit::Dead), "Hit felling the target round trip");
  auto badFlags = encode(Hit{17, 21, 0, 1, Hit::Dead|Hit::Unconscious});
  check(!decode(badFlags.data(), badFlags.size()), "Hit leaving the target both dead and unconscious is refused");
  auto noSpellHit = roundTrip(Hit{17, 21, 1, 1, 0}, s);
  check(noSpellHit!=nullptr && noSpellHit->spell==-1, "Hit without spell round trip");
  auto spellHit = roundTrip(Hit{17, 21, 40, 60, Hit::Scream, 0}, s);
  check(spellHit!=nullptr && spellHit->spell==0 && spellHit->damage==60, "Hit by a spell round trip");
  auto badSpellHit = encode(Hit{17, 21, 40, 60, 0, -2});
  check(!decode(badSpellHit.data(), badSpellHit.size()), "Hit with invalid spell is refused");
  auto cutHit = encode(Hit{17, 21, 1, 1, 0});
  check(!decode(cutHit.data(), cutHit.size()-1), "truncated Hit is refused");

  using Ent = SpawnEntity;
  auto ent = roundTrip(Ent{21, 1, EntityKind::Npc, 0x1234, 1.5f, -2.f, 3.25f, 270.f, 120, 0}, s);
  check(ent!=nullptr && ent->entityId==21 && ent->world==1 && ent->kind==EntityKind::Npc && ent->instance==0x1234 && ent->x==1.5f &&
        ent->y==-2.f && ent->z==3.25f && ent->rotation==270.f && ent->hp==120 && ent->flags==0, "SpawnEntity round trip");
  auto deadEnt = roundTrip(Ent{21, 1, EntityKind::Npc, 0x1234, 0, 0, 0, 0, 0, Ent::Dead}, s);
  check(deadEnt!=nullptr && deadEnt->flags==Ent::Dead && deadEnt->hp==0, "SpawnEntity of a dead npc round trip");
  NpcStates ns;
  ns.world = 1;
  ns.seq  = 9;
  ns.time = 1234;
  NpcState n1;
  n1.entityId = 21; n1.x = 1; n1.y = -2; n1.z = 3; n1.rotation = 90; n1.bodyState = 5; n1.hp = 12;
  n1.walkMode = 2; n1.weaponState = 3; n1.spell = 0x777; n1.anims = {"S_SIT", "T_JOINT_RANDOM_1"};
  NpcState n2;
  n2.entityId = 22;
  ns.npcs = {n1, n2};
  auto states = roundTrip(ns, s);
  check(states!=nullptr && states->world==1 && states->seq==9 && states->time==1234 && states->npcs.size()==2, "NpcStates round trip");
  if(states!=nullptr && states->npcs.size()==2) {
    auto& a = states->npcs[0];
    check(a.entityId==21 && a.seq==9 && a.time==1234 && a.x==1 && a.y==-2 && a.z==3 && a.rotation==90 &&
          a.bodyState==5 && a.hp==12 && a.walkMode==2 && a.weaponState==3 && a.spell==0x777 && a.anims==n1.anims &&
          states->npcs[1].anims.empty() && states->npcs[1].spell==0, "NpcState round trip");
    }
  auto noIdNpc = ns;
  noIdNpc.npcs[1].entityId = 0;
  auto noIdNpcPkg = encode(noIdNpc);
  check(!decode(noIdNpcPkg.data(), noIdNpcPkg.size()), "NpcState without entity id is refused");
  auto emptyAnim = ns;
  emptyAnim.npcs[0].anims = {""};
  auto emptyAnimPkg = encode(emptyAnim);
  check(!decode(emptyAnimPkg.data(), emptyAnimPkg.size()), "NpcState with an empty animation name is refused");
  auto nanNpc = ns;
  nanNpc.npcs[0].x = std::nanf("");
  auto nanNpcPkg = encode(nanNpc);
  check(!decode(nanNpcPkg.data(), nanNpcPkg.size()), "NpcState with a NaN position is refused");
  auto noIdEnt = encode(Ent{0, 1, EntityKind::Npc, 0x1234});
  check(!decode(noIdEnt.data(), noIdEnt.size()), "SpawnEntity without entity id is refused");
  auto noInstEnt = encode(Ent{21, 1, EntityKind::Npc, 0});
  check(!decode(noInstEnt.data(), noInstEnt.size()), "SpawnEntity without instance is refused");
  auto badKindEnt = encode(Ent{21, 1, EntityKind(3), 0x1234});
  check(!decode(badKindEnt.data(), badKindEnt.size()), "SpawnEntity of an unknown kind is refused");
  auto nanEnt = encode(Ent{21, 1, EntityKind::Npc, 0x1234, std::nanf(""), 0, 0, 0});
  check(!decode(nanEnt.data(), nanEnt.size()), "SpawnEntity with NaN position is refused");
  auto negEnt = encode(Ent{21, 1, EntityKind::Npc, 0x1234, 0, 0, 0, 0, -1});
  check(!decode(negEnt.data(), negEnt.size()), "SpawnEntity with negative hit points is refused");
  auto bothEnt = encode(Ent{21, 1, EntityKind::Npc, 0x1234, 0, 0, 0, 0, 0, Ent::Dead|Ent::Unconscious});
  check(!decode(bothEnt.data(), bothEnt.size()), "SpawnEntity both dead and unconscious is refused");
  auto flagEnt = encode(Ent{21, 1, EntityKind::Npc, 0x1234, 0, 0, 0, 0, 0, 1<<3});
  check(!decode(flagEnt.data(), flagEnt.size()), "SpawnEntity with unknown flags is refused");
  auto dynNpc = encode(Ent{21, 1, EntityKind::Npc, 0x1234, 0, 0, 0, 0, 0, Ent::Dynamic});
  check(!decode(dynNpc.data(), dynNpc.size()), "SpawnEntity of an npc with an item's flag is refused");

  // items on the ground (MP-22)
  Ent item{22, 1, EntityKind::Item, 0x777, 10.f, 20.f, -30.f, 0, 0, Ent::Dynamic};
  item.count = 50;
  item.axes  = {0,0,1, 0,1,0, -1,0,0};
  auto itm = roundTrip(item, s);
  check(itm!=nullptr && itm->kind==EntityKind::Item && itm->instance==0x777 && itm->x==10.f && itm->y==20.f &&
        itm->z==-30.f && itm->count==50 && itm->axes==item.axes && itm->flags==Ent::Dynamic, "SpawnEntity of an item round trip");
  check(encode(item).size()==encode(Ent{22, 1, EntityKind::Npc, 0x777}).size()+4+9*4, "only items carry count and axes");
  auto noCount = item;
  noCount.count = 0;
  auto noCountPkg = encode(noCount);
  check(!decode(noCountPkg.data(), noCountPkg.size()), "SpawnEntity of no items is refused");
  auto deadItem = item;
  deadItem.flags = Ent::Dead;
  auto deadItemPkg = encode(deadItem);
  check(!decode(deadItemPkg.data(), deadItemPkg.size()), "SpawnEntity of a dead item is refused");
  auto hpItem = item;
  hpItem.hp = 5;
  auto hpItemPkg = encode(hpItem);
  check(!decode(hpItemPkg.data(), hpItemPkg.size()), "SpawnEntity of an item with hit points is refused");
  auto nanAxes = item;
  nanAxes.axes[4] = std::nanf("");
  auto nanAxesPkg = encode(nanAxes);
  check(!decode(nanAxesPkg.data(), nanAxesPkg.size()), "SpawnEntity of an item with NaN axes is refused");
  auto cutItem = encode(item);
  check(!decode(cutItem.data(), cutItem.size()-1), "truncated SpawnEntity of an item is refused");

  {
  // stats of a player's character (MP-29)
  PlayerStats st;
  st.playerId = 2; st.entityId = 5; st.ack = 41;
  st.stats.attributes = {30, 40, 5, 10, 20, 15, 0, 0};
  st.stats.protection = {0, -1, 25, 25, 10, 0, 0, 0};
  st.stats.hitChance  = {0, 30, 10, 20, 0};
  st.stats.level = 3; st.stats.exp = 1200; st.stats.expNext = 1500; st.stats.lp = 10;
  auto sr = roundTrip(st, s);
  check(sr!=nullptr && *sr==st, "PlayerStats round trip");
  auto refusedStats = [&](PlayerStats m, const char* what) {
    auto pkg = encode(m);
    check(!decode(pkg.data(), pkg.size()), what);
    };
  auto bs = st; bs.entityId = 0;            refusedStats(bs, "PlayerStats without character is refused");
  bs = st; bs.stats.attributes[0] = -1;     refusedStats(bs, "PlayerStats with negative hit points is refused");
  bs = st; bs.stats.attributes[0] = 41;     refusedStats(bs, "PlayerStats with hit points above the maximum is refused");
  bs = st; bs.stats.attributes = {0,0,0,0,0,0,0,0}; refusedStats(bs, "PlayerStats with no maximum hit points is refused");
  bs = st; bs.stats.attributes[0] = 0;
  check(roundTrip(bs, s)!=nullptr, "PlayerStats of a character at 0 hit points round trip");

  PlayerStatChange ch;
  ch.playerId = 2; ch.entityId = 5; ch.seq = 42;
  ch.delta.attributes[0] = -12; ch.delta.attributes[4] = 3; ch.delta.protection[2] = 15; ch.delta.lp = -5;
  auto cr = roundTrip(ch, s);
  check(cr!=nullptr && cr->playerId==2 && cr->entityId==5 && cr->seq==42 && cr->delta==ch.delta,
        "PlayerStatChange round trip with negative changes");
  auto bc = ch; bc.seq = 0;
  auto pkg = encode(bc);
  check(!decode(pkg.data(), pkg.size()), "PlayerStatChange without seq is refused");
  bc = ch; bc.entityId = 0;
  pkg = encode(bc);
  check(!decode(pkg.data(), pkg.size()), "PlayerStatChange without character is refused");
  pkg = encode(ch);
  pkg.pop_back();
  check(!decode(pkg.data(), pkg.size()), "truncated PlayerStatChange is refused");
  }

  PlayerItem take;
  take.playerId = 2; take.entityId = 5; take.time = 900; take.move = ItemMove::Take;
  take.item = 22; take.instance = 0x777; take.count = 50; take.x = 1; take.y = 2; take.z = 3;
  auto tk = roundTrip(take, s);
  check(tk!=nullptr && tk->playerId==2 && tk->entityId==5 && tk->time==900 && tk->move==ItemMove::Take &&
        tk->item==22 && tk->instance==0x777 && tk->count==50 && tk->x==1 && tk->y==2 && tk->z==3, "PlayerItem Take round trip");
  PlayerItem drop;
  drop.entityId = 5; drop.move = ItemMove::Drop; drop.instance = 0x778; drop.count = 3;
  drop.axes = {0,1,0, 1,0,0, 0,0,1}; drop.flags = PlayerItem::Animated;
  auto dr = roundTrip(drop, s);
  check(dr!=nullptr && dr->move==ItemMove::Drop && dr->item==0 && dr->count==3 && dr->axes==drop.axes &&
        dr->flags==PlayerItem::Animated, "PlayerItem Drop round trip");
  PlayerItem use;
  use.entityId = 5; use.move = ItemMove::Use; use.instance = 0x779; use.count = 1;
  auto us = roundTrip(use, s);
  check(us!=nullptr && us->move==ItemMove::Use && us->instance==0x779 && us->count==1, "PlayerItem Use round trip");
  auto refused = [&](PlayerItem m, const char* what) {
    auto pkg = encode(m);
    check(!decode(pkg.data(), pkg.size()), what);
    };
  auto bad = take; bad.item = 0;         refused(bad, "PlayerItem Take without item is refused");
  bad = drop; bad.item = 22;             refused(bad, "PlayerItem Drop of an entity is refused");
  bad = take; bad.entityId = 0;          refused(bad, "PlayerItem without character is refused");
  bad = take; bad.instance = 0;          refused(bad, "PlayerItem without instance is refused");
  bad = drop; bad.count = 0;             refused(bad, "PlayerItem Drop of nothing is refused");
  bad = drop; bad.count = MaxItemCount+1; refused(bad, "PlayerItem Drop of too many is refused");
  bad = use;  bad.count = 2;             refused(bad, "PlayerItem Use of two is refused");
  bad = take; bad.flags = PlayerItem::Animated; refused(bad, "PlayerItem Take with a Drop flag is refused");
  bad = drop; bad.flags = 1<<1;          refused(bad, "PlayerItem with unknown flags is refused");
  bad = drop; bad.axes[0] = std::nanf(""); refused(bad, "PlayerItem with NaN axes is refused");
  bad = use;  bad.move = ItemMove(5);    refused(bad, "PlayerItem with unknown move is refused");
  PlayerItem loot;
  loot.entityId = 5; loot.move = ItemMove::Loot; loot.item = 23; loot.instance = 0x77a; loot.count = 4;
  auto lt = roundTrip(loot, s);
  check(lt!=nullptr && lt->move==ItemMove::Loot && lt->item==23 && lt->count==4, "PlayerItem Loot round trip");
  bad = loot; bad.item = 0;              refused(bad, "PlayerItem Loot without npc is refused");
  bad = loot; bad.count = 0;             refused(bad, "PlayerItem Loot of nothing is refused");

  auto lta = roundTrip(LootTaken{23, 0x77a, 4, 3}, s);
  check(lta!=nullptr && *lta==LootTaken{23, 0x77a, 4, 3}, "LootTaken round trip");
  for(auto bl:{LootTaken{0, 0x77a, 4, 3}, LootTaken{23, 0, 4, 3}, LootTaken{23, 0x77a, 0, 0}, LootTaken{23, 0x77a, 4, 5},
               LootTaken{23, 0x77a, MaxItemCount+1, 0}}) {
    auto pkg = encode(bl);
    check(!decode(pkg.data(), pkg.size()), "LootTaken without npc, instance or count, or granting more, is refused");
    }
  InventoryChange fix{3, {{0x100, 2}, {0x300, 1}}, {{0x200, 5}}};
  auto fx = roundTrip(fix, s);
  check(fx!=nullptr && *fx==fix, "InventoryChange round trip");
  for(auto ok:{InventoryChange{3, {{0x100, 2}}, {}}, InventoryChange{3, {}, {{0x100, 2}}}}) {
    auto ox = roundTrip(ok, s);
    check(ox!=nullptr && *ox==ok, "InventoryChange that only removes or only adds round trip");
    }
  for(auto bf:{InventoryChange{0, {{0x100, 2}}, {}}, InventoryChange{3, {}, {}}, InventoryChange{3, {{0x300, 2}, {0x100, 1}}, {}},
               InventoryChange{3, {{0x100, 0}}, {}}, InventoryChange{3, {}, {{0x300, 2}, {0x100, 1}}},
               InventoryChange{3, {}, {{0x100, 0}}}}) {
    auto pkg = encode(bf);
    check(!decode(pkg.data(), pkg.size()), "InventoryChange without seq or items, unsorted or of none is refused");
    }
  auto cutTake = encode(take);
  check(!decode(cutTake.data(), cutTake.size()-1), "truncated PlayerItem is refused");

  PlayerInventory inv;
  inv.playerId = 2; inv.entityId = 5; inv.time = 777; inv.changeSeq = 9;
  inv.items = {{0x100, 1500, false, 0}, {0x200, 1, true, 0}, {0x300, 2, true, FirstSpellSlot+7}};
  auto iv = roundTrip(inv, s);
  check(iv!=nullptr && *iv==inv, "PlayerInventory round trip");
  auto empty = roundTrip(PlayerInventory{2, 5, 1, {}}, s);
  check(empty!=nullptr && empty->items.empty(), "empty PlayerInventory round trip");
  PlayerInventory full = inv;
  full.items.clear();
  for(uint32_t i=1; i<=MaxInventoryItems+10; ++i)
    full.items.push_back({i, 1, false, 0});
  auto fl = roundTrip(full, s);
  check(fl!=nullptr && fl->items.size()==MaxInventoryItems, "PlayerInventory is limited to MaxInventoryItems");
  auto refusedInv = [&](PlayerInventory m, const char* what) {
    auto pkg = encode(m);
    check(!decode(pkg.data(), pkg.size()), what);
    };
  auto badInv = inv; badInv.entityId = 0;                 refusedInv(badInv, "PlayerInventory without character is refused");
  badInv = inv; badInv.items[0].instance = 0;             refusedInv(badInv, "PlayerInventory item without instance is refused");
  badInv = inv; badInv.items[1].count = 0;                refusedInv(badInv, "PlayerInventory item of none is refused");
  badInv = inv; badInv.items[0].count = MaxInventoryCount+1; refusedInv(badInv, "PlayerInventory item of too many is refused");
  badInv = inv; badInv.items[2].instance = 0x100;         refusedInv(badInv, "PlayerInventory unsorted items are refused");
  badInv = inv; badInv.items[1].instance = 0x100;         refusedInv(badInv, "PlayerInventory instance twice is refused");
  badInv = inv; badInv.items[0].slot = FirstSpellSlot;    refusedInv(badInv, "PlayerInventory slot of an item not equipped is refused");
  badInv = inv; badInv.items[2].slot = FirstSpellSlot+SpellSlots; refusedInv(badInv, "PlayerInventory slot past the magic slots is refused");
  badInv = inv; badInv.items[2].slot = 2;                 refusedInv(badInv, "PlayerInventory slot below the magic slots is refused");
  auto boolInv = encode(inv);
  boolInv[boolInv.size()-2] = 2; // the last item's equipped flag
  check(!decode(boolInv.data(), boolInv.size()), "PlayerInventory with an invalid equipped flag is refused");
  auto cutInv = encode(inv);
  check(!decode(cutInv.data(), cutInv.size()-1), "truncated PlayerInventory is refused");

  // movers (MP-32)
  MoverState gate{1, 42, MoverMotion::Open, 0, 0, 3, 250};
  auto gm = roundTrip(gate, s);
  check(gm!=nullptr && *gm==gate, "MoverState round trip");
  MoverState loop{1, 7, MoverMotion::Loop, MoverState::Disabled, 2, NoMoverFrame, 0};
  auto lm = roundTrip(loop, s);
  check(lm!=nullptr && *lm==loop, "MoverState without target round trip");
  auto refusedMover = [&](MoverState m, const char* what) {
    auto b = encode(m);
    check(!decode(b.data(), b.size()), what);
    };
  auto badMover = gate; badMover.world = NoWorld;           refusedMover(badMover, "MoverState without world is refused");
  badMover = gate; badMover.motion = MoverMotion(6);         refusedMover(badMover, "MoverState with an unknown motion is refused");
  badMover = gate; badMover.flags = 0x80;                    refusedMover(badMover, "MoverState with unknown flags is refused");
  badMover = gate; badMover.frame = MaxMoverFrames;          refusedMover(badMover, "MoverState frame past MaxMoverFrames is refused");
  badMover = gate; badMover.target = MaxMoverFrames;         refusedMover(badMover, "MoverState target past MaxMoverFrames is refused");
  auto cutMover = encode(gate);
  check(!decode(cutMover.data(), cutMover.size()-1), "truncated MoverState is refused");

  // magic states (MP-33)
  MagicHit freeze{12, 34, 5};
  auto fm = roundTrip(freeze, s);
  check(fm!=nullptr && *fm==freeze, "MagicHit round trip");
  auto refusedMagic = [&](const Message& m, const char* what) {
    auto b = encode(m);
    check(!decode(b.data(), b.size()), what);
    };
  auto badHit = freeze; badHit.target = 0;      refusedMagic(badHit, "MagicHit without target is refused");
  badHit = freeze; badHit.spell = -1;           refusedMagic(badHit, "MagicHit without spell is refused");
  auto cutMagic = encode(freeze);
  check(!decode(cutMagic.data(), cutMagic.size()-1), "truncated MagicHit is refused");
  AttributeChange heal{3, 34, Attribute::HitPoints, 50};
  auto hm = roundTrip(heal, s);
  check(hm!=nullptr && hm->playerId==3 && hm->target==34 && hm->attribute==Attribute::HitPoints && hm->value==50,
        "AttributeChange round trip");
  AttributeChange drain{3, 34, Attribute::Mana, -20};
  auto mm = roundTrip(drain, s);
  check(mm!=nullptr && mm->attribute==Attribute::Mana && mm->value==-20, "AttributeChange of mana round trip");
  auto badAtr = heal; badAtr.target = 0;                     refusedMagic(badAtr, "AttributeChange without target is refused");
  badAtr = heal; badAtr.value = 0;                           refusedMagic(badAtr, "AttributeChange of nothing is refused");
  badAtr = heal; badAtr.value = MaxAttributeChange+1;        refusedMagic(badAtr, "AttributeChange past MaxAttributeChange is refused");
  badAtr = heal; badAtr.attribute = Attribute(1);            refusedMagic(badAtr, "AttributeChange of another attribute is refused");

  // shots and spells of npcs, summons of players (MP-34)
  NpcAttack arrow{1, 21, 5000, 15, AttackMove::Shoot, 1.f, -2.f, 3.f, 0, 0};
  auto am = roundTrip(arrow, s);
  check(am!=nullptr && *am==arrow, "NpcAttack Shoot round trip");
  NpcAttack fireball{1, 21, 5001, 0, AttackMove::Cast, 0, 0, 0, 0x555, 3};
  auto fb = roundTrip(fireball, s);
  check(fb!=nullptr && *fb==fireball, "NpcAttack Cast round trip");
  auto refusedMsg = [&](const Message& m, const char* what) {
    auto b = encode(m);
    check(!decode(b.data(), b.size()), what);
    };
  auto badAttack = arrow; badAttack.world = NoWorld;          refusedMsg(badAttack, "NpcAttack without world is refused");
  badAttack = arrow; badAttack.entityId = 0;                  refusedMsg(badAttack, "NpcAttack without npc is refused");
  badAttack = arrow; badAttack.move = AttackMove::Swing;      refusedMsg(badAttack, "NpcAttack of a blow is refused");
  badAttack = arrow; badAttack.move = AttackMove::Invest;     refusedMsg(badAttack, "NpcAttack of a charge is refused");
  badAttack = arrow; badAttack.spell = 0x555;                 refusedMsg(badAttack, "NpcAttack Shoot with a spell is refused");
  badAttack = fireball; badAttack.spell = 0;                  refusedMsg(badAttack, "NpcAttack Cast without spell is refused");
  badAttack = fireball; badAttack.level = 0;                  refusedMsg(badAttack, "NpcAttack Cast without level is refused");
  badAttack = fireball; badAttack.level = MaxSpellLevel+1;    refusedMsg(badAttack, "NpcAttack Cast past MaxSpellLevel is refused");
  badAttack = arrow; badAttack.dx = std::nanf("");            refusedMsg(badAttack, "NpcAttack with a NaN velocity is refused");
  auto cutNpcAttack = encode(arrow);
  check(!decode(cutNpcAttack.data(), cutNpcAttack.size()-1), "truncated NpcAttack is refused");
  PlayerSummon skeleton{3, 16, 1, 0x999, 2};
  auto sm = roundTrip(skeleton, s);
  check(sm!=nullptr && *sm==skeleton, "PlayerSummon round trip");
  auto badSummon = skeleton; badSummon.entityId = 0;          refusedMsg(badSummon, "PlayerSummon without summoner is refused");
  badSummon = skeleton; badSummon.world = NoWorld;            refusedMsg(badSummon, "PlayerSummon without world is refused");
  badSummon = skeleton; badSummon.instance = 0;               refusedMsg(badSummon, "PlayerSummon without creature is refused");
  badSummon = skeleton; badSummon.count = 0;                  refusedMsg(badSummon, "PlayerSummon of nothing is refused");
  badSummon = skeleton; badSummon.count = MaxSummonCount+1;   refusedMsg(badSummon, "PlayerSummon past MaxSummonCount is refused");
  auto cutSummon = encode(skeleton);
  check(!decode(cutSummon.data(), cutSummon.size()-1), "truncated PlayerSummon is refused");

  // mobs (MP-24)
  MobState door{1, 120, 1, MobState::Cracked, MobTrigger::Trigger, 3, {}};
  auto dm = roundTrip(door, s);
  check(dm!=nullptr && *dm==door, "MobState round trip");
  MobState chest{1, 7, NoMobState, 0, MobTrigger::None, 0, {{0x100, 1}, {0x200, 25}}};
  auto cm = roundTrip(chest, s);
  check(cm!=nullptr && *cm==chest, "MobState of a container round trip");
  auto refusedMob = [&](MobState m, const char* what) {
    auto pkg = encode(m);
    check(!decode(pkg.data(), pkg.size()), what);
    };
  auto badMob = door; badMob.state = NoMobState-1;       refusedMob(badMob, "MobState below NoMobState is refused");
  badMob = door; badMob.state = MaxMobState+1;           refusedMob(badMob, "MobState past MaxMobState is refused");
  badMob = door; badMob.flags = 0x80;                    refusedMob(badMob, "MobState with unknown flags is refused");
  badMob = door; badMob.trigger = MobTrigger(3);         refusedMob(badMob, "MobState with an unknown trigger is refused");
  badMob = chest; badMob.items[0].instance = 0;          refusedMob(badMob, "MobState item without instance is refused");
  badMob = chest; badMob.items[1].count = 0;             refusedMob(badMob, "MobState item of none is refused");
  badMob = chest; badMob.items[1].instance = 0x100;      refusedMob(badMob, "MobState instance twice is refused");
  auto cutMob = encode(chest);
  check(!decode(cutMob.data(), cutMob.size()-1), "truncated MobState is refused");

  PlayerMob mobUse{2, 17, 1, 120, MobMove::State, 1, MobState::Cracked, MobTrigger::Untrigger};
  auto pu = roundTrip(mobUse, s);
  check(pu!=nullptr && pu->playerId==2 && pu->entityId==17 && pu->world==1 && pu->mob==120 && pu->move==MobMove::State &&
        pu->state==1 && pu->flags==MobState::Cracked && pu->trigger==MobTrigger::Untrigger, "PlayerMob State round trip");
  PlayerMob takeMob{2, 17, 1, 7, MobMove::Take, NoMobState, 0, MobTrigger::None, 0x200, 10};
  auto pt = roundTrip(takeMob, s);
  check(pt!=nullptr && pt->move==MobMove::Take && pt->instance==0x200 && pt->count==10, "PlayerMob Take round trip");
  auto refusedUse = [&](PlayerMob m, const char* what) {
    auto pkg = encode(m);
    check(!decode(pkg.data(), pkg.size()), what);
    };
  auto badUse = mobUse; badUse.entityId = 0;                refusedUse(badUse, "PlayerMob without character is refused");
  badUse = mobUse; badUse.move = MobMove(4);                refusedUse(badUse, "PlayerMob with an unknown move is refused");
  badUse = mobUse; badUse.instance = 5;                     refusedUse(badUse, "PlayerMob State with an item is refused");
  badUse = takeMob; badUse.instance = 0;                 refusedUse(badUse, "PlayerMob Take without item is refused");
  badUse = takeMob; badUse.count = MaxInventoryCount+1;  refusedUse(badUse, "PlayerMob Take of too many is refused");
  badUse = takeMob; badUse.state = 1;                    refusedUse(badUse, "PlayerMob Take with a state is refused");
  badUse = takeMob; badUse.move = MobMove::Put; badUse.trigger = MobTrigger::Trigger;
  refusedUse(badUse, "PlayerMob Put with a trigger is refused");

  auto mt = roundTrip(MobTaken{1, 7, 0x200, 10, 4}, s);
  check(mt!=nullptr && mt->world==1 && mt->mob==7 && mt->instance==0x200 && mt->count==10 && mt->granted==4, "MobTaken round trip");
  auto overGranted = encode(MobTaken{1, 7, 0x200, 10, 11});
  check(!decode(overGranted.data(), overGranted.size()), "MobTaken granting more than asked is refused");
  auto noInstTaken = encode(MobTaken{1, 7, 0, 10, 0});
  check(!decode(noInstTaken.data(), noInstTaken.size()), "MobTaken without item is refused");

  using Notice = ScriptNotice;
  auto xp = roundTrip(Notice{Notice::Kind::Print, "Experience + 40", "FONT_OLD_10_WHITE.TGA", -1, 55, 2}, s);
  check(xp!=nullptr && xp->kind==Notice::Kind::Print && xp->text=="Experience + 40" && xp->font=="FONT_OLD_10_WHITE.TGA" &&
        xp->x==-1 && xp->y==55 && xp->time==2, "ScriptNotice print round trip");
  auto snd = roundTrip(Notice{Notice::Kind::Sound, "LEVELUP"}, s);
  check(snd!=nullptr && snd->kind==Notice::Kind::Sound && snd->text=="LEVELUP", "ScriptNotice sound round trip");
  auto noText = encode(Notice{Notice::Kind::Print, ""});
  check(!decode(noText.data(), noText.size()), "ScriptNotice without text is refused");
  auto badKind = encode(Notice{Notice::Kind::Sound, "LEVELUP"});
  badKind[1] = 7;
  check(!decode(badKind.data(), badKind.size()), "ScriptNotice of an unknown kind is refused");
  auto cutNotice = encode(Notice{Notice::Kind::Sound, "LEVELUP"});
  check(!decode(cutNotice.data(), cutNotice.size()-1), "truncated ScriptNotice is refused");

  auto yes = roundTrip(ItemTaken{22, true}, s);
  check(yes!=nullptr && yes->item==22 && yes->granted, "ItemTaken round trip");
  auto no = roundTrip(ItemTaken{22, false}, s);
  check(no!=nullptr && !no->granted, "refused ItemTaken round trip");
  auto noItem = encode(ItemTaken{0, true});
  check(!decode(noItem.data(), noItem.size()), "ItemTaken without item is refused");
  auto cutEnt = encode(Ent{21, 1, EntityKind::Npc, 0x1234});
  check(!decode(cutEnt.data(), cutEnt.size()-1), "truncated SpawnEntity is refused");
  auto despawn = roundTrip(DespawnEntity{21, 1}, s);
  check(despawn!=nullptr && despawn->entityId==21 && despawn->world==1, "DespawnEntity round trip");
  auto noIdDespawn = encode(DespawnEntity{0, 1});
  check(!decode(noIdDespawn.data(), noIdDespawn.size()), "DespawnEntity without entity id is refused");

  // too long strings are cut on encode
  auto longChat = roundTrip(Chat{1, std::string(MaxChatLength+100, 'a')}, s);
  check(longChat!=nullptr && longChat->text.size()==MaxChatLength, "Chat text is limited");

  // a Hello from another version decodes to just its version, whatever follows it
  auto future = encode(Hello{uint16_t(Version+1), "Lester"});
  future.push_back(0xFF);
  s = decode(future.data(), future.size());
  hello = s ? std::get_if<Hello>(&*s) : nullptr;
  check(hello!=nullptr && hello->version==Version+1, "Hello with foreign version decodes");

  // truncated packets are refused
  auto pkg = encode(Welcome{1, "WORLD", 42, 1});
  for(size_t i=0; i<pkg.size(); ++i)
    check(!decode(pkg.data(), i), "truncated Welcome is refused");

  // trailing garbage, unknown type, wrong magic
  pkg.push_back(0);
  check(!decode(pkg.data(), pkg.size()), "Welcome with trailing bytes is refused");
  const uint8_t unknown[] = {0xEE, 1, 2, 3};
  check(!decode(unknown, sizeof(unknown)), "unknown message type is refused");
  auto badMagic = encode(Hello{Version, "Milten"});
  badMagic[1] ^= 0xFF;
  check(!decode(badMagic.data(), badMagic.size()), "Hello with wrong magic is refused");

  // string length beyond the limit
  auto bigName = encode(Hello{Version, "x"});
  bigName[7] = uint8_t(MaxNameLength+1);
  check(!decode(bigName.data(), bigName.size()), "oversized name is refused");

  // server-side handshake checks
  check(!checkHello(Hello{Version, "Gorn"}), "valid Hello is accepted");
  auto r = checkHello(Hello{uint16_t(Version+1), "Gorn"});
  check(r && r->reason==RejectReason::VersionMismatch && r->serverVersion==Version, "foreign version is rejected");
  r = checkHello(Hello{Version, ""});
  check(r && r->reason==RejectReason::BadName, "empty name is rejected");
  r = checkHello(Hello{Version, "Go\nrn"});
  check(r && r->reason==RejectReason::BadName, "name with control characters is rejected");
  }

// Minimal listen server: answers Hello with Welcome or Reject and relays chat to everyone.
class Server {
  public:
    bool start(uint16_t port) { return net.host(port, 4); }

    void poll() {
      net.poll([&](const NetTransport::Event& e) {
        if(e.type==NetTransport::EventType::Disconnect)
          players.erase(e.peer);
        if(e.type!=NetTransport::EventType::Receive)
          return;
        auto msg = decode(e.data, e.size);
        if(!msg) {
          reject(e.peer, Reject{RejectReason::Malformed, Version, "malformed packet"});
          return;
          }
        if(auto hello = std::get_if<Hello>(&*msg)) {
          if(auto r = checkHello(*hello)) {
            reject(e.peer, *r);
            return;
            }
          const uint32_t id = nextPlayer++;
          players[e.peer] = id;
          send(e.peer, Welcome{id, "NEWWORLD.ZEN", 1000, 1});
          return;
          }
        if(auto chat = std::get_if<Chat>(&*msg)) {
          auto it = players.find(e.peer);
          if(it==players.end())
            return; // no chat before the handshake
          auto pkg = encode(Chat{it->second, chat->text});
          for(auto& [peer,id]:players)
            net.send(peer, NetTransport::Reliable, pkg.data(), pkg.size());
          }
        });
      }

    size_t rejected = 0;

  private:
    void send(NetTransport::PeerId peer, const Message& msg) {
      auto pkg = encode(msg);
      net.send(peer, NetTransport::Reliable, pkg.data(), pkg.size());
      }

    void reject(NetTransport::PeerId peer, const Reject& r) {
      send(peer, r);
      net.disconnect(peer); // delivers the queued Reject first
      ++rejected;
      }

    NetTransport net;
    uint32_t     nextPlayer = 1;
    std::unordered_map<NetTransport::PeerId,uint32_t> players;
  };

// Client that sends Hello with the given version and records what the server answered.
struct Client {
  NetTransport         net;
  NetTransport::PeerId server = NetTransport::InvalidPeer;
  uint16_t             version = Version;
  std::string          name;

  bool                   connected    = false;
  bool                   disconnected = false;
  std::optional<Welcome> welcome;
  std::optional<Reject>  reject;
  std::vector<Chat>      chat;

  bool start(uint16_t port) {
    server = net.connect("127.0.0.1", port);
    return server!=NetTransport::InvalidPeer;
    }

  void send(const Message& msg) {
    auto pkg = encode(msg);
    net.send(server, NetTransport::Reliable, pkg.data(), pkg.size());
    }

  void poll() {
    net.poll([&](const NetTransport::Event& e) {
      switch(e.type) {
        case NetTransport::EventType::Connect:
          connected = true;
          send(Hello{version, name});
          break;
        case NetTransport::EventType::Disconnect:
          disconnected = true;
          break;
        case NetTransport::EventType::Receive: {
          auto msg = decode(e.data, e.size);
          if(!msg)
            break;
          if(auto m = std::get_if<Welcome>(&*msg))
            welcome = *m;
          if(auto m = std::get_if<Reject>(&*msg))
            reject = *m;
          if(auto m = std::get_if<Chat>(&*msg))
            chat.push_back(*m);
          break;
          }
        }
      });
    }
  };

template<class Pred>
bool runUntil(Server& srv, Client& a, Client& b, Pred done) {
  auto deadline = Clock::now() + Timeout;
  while(Clock::now()<deadline) {
    srv.poll();
    a.poll();
    b.poll();
    if(done())
      return true;
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
  return false;
  }

void testHandshake(uint16_t port) {
  Server srv;
  if(!srv.start(port)) {
    check(false, "server listens");
    return;
    }

  Client good, old;
  good.name    = "Vatras";
  old.name     = "Xardas";
  old.version  = uint16_t(Version+1);
  check(good.start(port), "good client connects");
  check(old.start(port),  "outdated client connects");

  bool ok = runUntil(srv, good, old, [&]{ return good.welcome && old.reject && old.disconnected; });
  check(ok, "handshake finishes in time");
  check(good.welcome && good.welcome->worldName=="NEWWORLD.ZEN", "good client is welcomed");
  check(!good.reject, "good client is not rejected");
  check(!old.welcome, "outdated client is not welcomed");
  check(old.reject && old.reject->reason==RejectReason::VersionMismatch, "outdated client gets VersionMismatch");
  check(srv.rejected==1, "server rejected exactly one client");
  if(old.reject) {
    const std::string text = describe(*old.reject, old.version);
    std::printf("outdated client: %s\n", text.c_str());
    check(text.find(std::to_string(Version))!=std::string::npos &&
          text.find(std::to_string(Version+1))!=std::string::npos, "rejection message names both versions");
    }

  good.send(Chat{0, "Hi there"});
  ok = runUntil(srv, good, old, [&]{ return !good.chat.empty(); });
  check(ok, "chat is relayed in time");
  check(!good.chat.empty() && good.chat[0].text=="Hi there" && good.welcome &&
        good.chat[0].playerId==good.welcome->playerId, "chat carries the sender's player id");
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
  testEncoding();
  testHandshake(port);
  if(failures>0) {
    std::fprintf(stderr, "%d check(s) failed\n", failures);
    return 1;
    }
  std::printf("all checks passed\n");
  return 0;
  }
