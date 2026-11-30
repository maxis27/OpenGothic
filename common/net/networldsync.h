#pragma once

#include <cstdint>
#include <deque>
#include <map>
#include <optional>

#include "netprotocol.h"

class Interactive;
class NetSession;
class Npc;
class World;

// Keeps the player characters of a World in line with a NetSession (listen server):
//  - host: spawns a character for every other player at the world's start point and
//    announces the network id of every player's character, its own hero included;
//  - client: takes the ids over from the host: its own hero gets its id, the other players'
//    characters are spawned where the host has them;
//  - every player sends the state of its own character (NetSession::sendPlayerState) and
//    plays back the states received for the other players' characters (NetInterpolator);
//  - every player sends the attacks of its own character; the others replay them on their copy
//    of it as the playback of its movement reaches them. Only the host deals damage: it sends
//    every hit, the clients play its effects and take the hit points over (MP-15);
//  - a shot is fired again by the copies of the shooter, at the target where each world has it; only the
//    arrow of the host's copy deals damage, like a blow (MP-17);
//  - a spell is drawn, charged and cast again by the copies of the caster: its projectile at the target where
//    each world has it, its other effects on the target; only the host's copy deals damage and the host's Hit
//    carries the spell, for its effect on the target. The spell's scripts (mana, summons, transformations)
//    run only for the caster's own character (MP-18);
//  - a character falls dead or unconscious as the host's Hit or its own player says, gets up when its
//    player's does; the host respawns a dead one at the start point after RespawnDelayMs (MP-16);
//  - the host sends the npcs of its world, the clients have only these: they create none of their own, not even
//    the ones of the world's startup scripts (World::addNpc); an npc the host no longer has is removed (MP-19).
//    They run no AI (NetProxy): the host sends what its npcs near each player do (NpcStates: position, walk
//    mode, weapon, the animations playing, so routines as much as walks and blows), changes only, and the
//    clients play it back like the players' characters (MP-20). The arrows the host's npcs shoot and the spells they
//    emit are sent as they fly (NpcAttack) and fired again by the clients' npcs when their playback reaches that
//    moment; only the host's deal damage. An npc holding a spell holds the same rune in the clients' worlds (MP-34);
//  - a client's scripts summon no creatures of their own: what the hero's spell calls up (Wld_SpawnNpcRange) is spawned
//    by the host next to its copy of the hero, as that player's (Npc::netOwner). A summon follows the character of the
//    player who summoned it, not the host's hero (hero is that character in its scripts; once the player is gone it
//    follows nobody), and the experience for its kills is that player's (MP-34);
//  - the items on the ground are the host's too (MP-22): the clients have only the ones it spawns, none of their own
//    (World::addItem). A player picking one up asks the host, which grants it to the first one only and despawns it
//    for everyone; until then the item is held aside. What a player drops (a weapon falling from its hand too) is
//    put down by the host where the player dropped it. Using an item (eating, drinking) is sent as its animation
//    starts; the item's effect runs only for the player's own character, its copies take the change of hit points
//    over. The copies play the animations of all of it at the moment of the player's movement it was done in;
//  - every player sends the items of its own character when they change (MP-23): what it has, how many, what it has
//    equipped. The copies of the character get the same items, made by the scripts of their own world, at the moment
//    of the player's movement the change came in, and equip the same weapons, armor, runes; the item's own scripts
//    (on_equip) run for the copies too;
//  - the mobs (doors, chests, levers, benches, ...) are the host's too (MP-24): every character uses the mobs of its
//    own world, a client sends what its hero did (the state the mob went to, the trigger it sent to a gate, the items
//    taken out of a container or put into it) and the host does the same to its mob. The host sends every change of
//    its mobs to the clients (a newcomer gets all of them), which follow it, except for the mob their hero is using at
//    the moment. Only the first player to take an item out of a container gets it. The copies of a player's
//    character play the animations of the mob its player uses;
//  - the triggers are the host's too (MP-32): npcs and the characters of every player walk into the ones of its world (a
//    pressure plate, a trap, a passage's other triggers), the other players' characters as players; the clients' worlds
//    fire none by touch, their heroes get hurt by the host's traps through their hit points. Its movers (gates, lifts,
//    drawbridges) follow: the host sends every one that starts, turns or stops (a newcomer gets all of them), and the
//    clients' movers do what the host's do, moved by nothing of their own world but its start;
//  - the host owns the stats of every player's character (MP-29): hit points, mana, attributes, protection, weapon
//    skills, level, experience. Its copies of the other players' characters regenerate and die of what its scripts do
//    to them (a swampdrone's explosion) like its npcs, with a Hit for the clients. A client's own world changes the
//    stats of its hero too (an item's effect, a fall, the mana of a spell): it reports each change to the host, which
//    applies it to its copy; putting items on and off it leaves out, the host's copy does that itself (MP-23). The
//    host sends the stats of every character whenever they change; a client takes the ones of its hero over with the
//    changes the host hasn't applied yet on top, and the ones of the other players' characters as they are. The
//    hero of a client doesn't regenerate on its own;
//  - the experience for a kill (ZS_Dead, ZS_Unconscious, B_MagicHurtNpc) is the killer's (MP-30): the host's scripts give
//    it to its copy of the player's character, or of the player whose character summoned the killer, and the player
//    gets what they showed and played for it (the experience, a level up and its sound). Killing another player gives
//    none;
//  - the host sends the time of day of its world, the clients take it over (MP-12);
//  - a player walking into a passage to another world doesn't go by itself: the host lets every player go once all of
//    their characters are near the passage, and tells them to gather otherwise (MP-31). The host loads the world, the
//    clients follow it (NetSession::takeWorldChange) and keep their characters as a passage does in singleplayer; the
//    host spawns its copies of them at the passage's waypoint, with their stats;
//  - characters of players who left are removed, all of them once the session is gone;
//  - every world is attached to the session under a WorldId of its own (MP-38): what the world sends is about that
//    world, what it takes is only what is about it, and only the players whose characters are in it get a copy of
//    them in it. Today the host has one world at a time and every player is in it.
// Called every frame, for every world of the game (today: the one). A newly loaded world has no remote players yet and
// is filled again. Everything kept from one frame to the next is kept in the world (World::netSync), nothing in
// global or static variables, so several worlds can be synced side by side (parallel worlds, MP-41).
namespace NetWorldSync {
  // how long a player's character lies dead before the host brings it back
  constexpr uint64_t RespawnDelayMs = 5000;
  // how far from another player's character (on the host, which sees it a little late) an item it takes or drops can
  // be, cm
  constexpr float    ItemReach      = 1000.f;
  // how far from another player's character (on the host) a mob it uses can be, cm
  constexpr float    MobReach       = 1500.f;
  // how near the character at a passage the other players' characters must be for everybody to go (MP-31), cm
  constexpr float    PortalGather   = 1500.f;
  // how often the players are told to gather at a passage while somebody waits there
  constexpr uint64_t GatherNoticeMs = 3000;
  void tick(NetSession* session, World& world);

  // What the sync keeps of one world from frame to frame (World::netSync); starts over with another session.
  struct State final {
    const NetSession*           session = nullptr;
    // the session's id of the world, NoWorld until attached
    NetProtocol::WorldId        world   = NetProtocol::NoWorld;

    // host: since when each player's character in this world has been dead, by player
    std::map<uint32_t,uint64_t> deadSince;
    // host: the latest change of the stats of each player's character applied (PlayerStats::ack), by player
    std::map<uint32_t,uint32_t> statAcks;
    // host: the attacks each npc had started (Npc::attackCount) when they were last looked at, by entity id (MP-34)
    std::map<uint32_t,uint32_t> npcAttacks;

    // host: the players are on their way to another world (MP-31); when they were last told to gather at a passage
    bool                        leaving      = false;
    uint64_t                    gatherToldAt = 0;

    // client: the local hero, the attacks it had started (Npc::attackCount) when they were last looked at
    const Npc*                  attackHero  = nullptr;
    uint32_t                    attacksSent = 0;
    // client: the local hero and the mob it is using or used last
    const Npc*                  mobHero     = nullptr;
    Interactive*                lastMob     = nullptr;
    // client: the stats of the local hero as the host has them, and the changes its own world has made to them that
    // the host hasn't applied yet (MP-29)
    uint32_t                    ownEntity   = 0;
    std::deque<NetProtocol::PlayerStatChange> ownPending;
    NetProtocol::Stats          ownExpected;   // what the hero had at the end of the last frame
    // client: NetSession::statsVersion the copies of the other players last took their stats over at
    std::optional<uint64_t>     statsSeen;
    };
  }
