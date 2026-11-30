#pragma once

#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <variant>
#include <vector>

#include "netprotocol.h"
#include "nettransport.h"

// Multiplayer session on top of NetTransport and NetProtocol: the handshake, the list of
// players, their characters in the host's world, their movement and chat. The host is a player too
// (id HostPlayer) and relays chat between clients.
// Independent of the game itself; poll() must be called regularly (every frame) from one thread.
class NetSession final {
  public:
    using PlayerId = uint32_t;
    static constexpr PlayerId NoPlayer   = 0;
    static constexpr PlayerId HostPlayer = 1;

    enum class State : uint8_t {
      Connecting, // client: waiting for the connection or for Welcome
      Online,
      Closed,     // rejected, disconnected or failed; the session can be dropped
      };

    NetSession(const NetSession&) = delete;
    NetSession& operator = (const NetSession&) = delete;
    ~NetSession();

    // Returns nullptr when the port can't be opened.
    static std::unique_ptr<NetSession> host   (uint16_t port, std::string_view name, std::string_view world);
    // Returns nullptr when connecting can't even start (e.g. unknown host name).
    static std::unique_ptr<NetSession> connect(std::string_view hostName, uint16_t port, std::string_view name);

    bool     isHost()   const { return server; }
    State    state()    const { return st; }
    PlayerId playerId() const { return self; }
    size_t   playerCount() const { return players.size(); }
    // Players in the session by id, this one included.
    auto     playerList() const -> const std::map<PlayerId,std::string>& { return players; }
    // Name of a player in the session, empty when unknown.
    auto     playerName(PlayerId id) const -> std::string_view;
    // Worlds of the session (MP-38). Every world the host loads gets a WorldId of its own (another one when loaded
    // again); a client follows only the world its player is in. Today the host has one world at a time and every
    // player is in it; later players may be in different worlds at once (parallel worlds, MP-39..MP-41).
    using WorldId = NetProtocol::WorldId;
    // The world this player is in: on the host its current world, on a client the one of Welcome; NoWorld before it.
    WorldId  worldId() const { return curWorld; }
    // Name of the world this player is in, empty before Welcome.
    auto     worldName() const -> std::string_view { return worldName(curWorld); }
    // Name of world id as this player knows it (WorldInfo), empty when unknown.
    auto     worldName(WorldId id) const -> std::string_view;
    // A world of the game is synced with the session from now on (NetWorldSync, once for every World loaded); returns
    // its id. Host: the first world attached takes the id the session was created with (and the name it was loaded
    // under); every later one gets a new id and becomes the host's world, and every client is sent there
    // (ChangeWorld, with the wayPoint of setArrival). One world at a time for now: what the host kept of the previous
    // one (entities, mobs, the players' characters) is dropped, so every player is in the new one. Client: the id of
    // the world its player is in (worldId()).
    WorldId  attachWorld(std::string_view name);
    // The world the character of player id is in: as the host last set it (setAvatar); else, for a player not spawned
    // yet, the host's world.
    WorldId  playerWorld(PlayerId id) const;

    // Passages between worlds (MP-31). A player whose character walks into one asks the host; the host decides who goes
    // where. When the host attaches a new world, every client is sent there (ChangeWorld): one world at a time for now.
    using PlayerPortal = NetProtocol::PlayerPortal;
    using ChangeWorld  = NetProtocol::ChangeWorld;
    // a client asks again at most this often while its character stays in a passage
    static constexpr uint64_t PortalIntervalMs = 1000;
    // Client: this player's character has walked into a passage (playerId is filled in here); false when offline, on
    // the host, and when the last one was sent less than PortalIntervalMs ago.
    bool     sendPortal(const PlayerPortal& p);
    // Host: the passages the clients' characters have walked into since the last call, oldest first; only the ones
    // with the player's own character, in the world it is in.
    auto     takePortals() -> std::vector<PlayerPortal>;
    // Host: the players go to wayPoint (empty: the start point) of the next world it attaches; ChangeWorld tells the
    // clients. Ignored on a client.
    void     setArrival(std::string_view wayPoint);
    // Where the players arrived in world w (ChangeWorld::wayPoint), empty: at its start point or unknown.
    auto     arrival(WorldId w) const -> std::string_view;
    // Client: the world the host has sent this player to since the last call (worldId() is that one already), nothing
    // when none; the game loads it and puts the hero at its wayPoint.
    auto     takeWorldChange() -> std::optional<ChangeWorld>;
    // Client: the host's world once, right after Welcome, so the game can load it; nothing otherwise.
    auto     takeJoinedWorld() -> std::optional<std::string>;

    // Character of a player in the host's world, nullptr while the host hasn't spawned it.
    using Avatar = NetProtocol::PlayerSpawn;
    auto     avatar(PlayerId id) const -> const Avatar*;
    // Host: the character of a player in the session is in the world a.world (NoWorld: the host's world). The clients
    // are told when it is new or has another entity id or world than before; newcomers get all of them right after
    // Welcome. Ignored on a client and for players not in the session.
    // A respawned character (MP-16) is set with Avatar::Respawn and a new entity id.
    void     setAvatar(const Avatar& a);
    // Client: the characters the host has respawned since the last call (Avatar::Respawn), oldest first;
    // avatar() already has them.
    auto     takeRespawns() -> std::vector<Avatar>;

    // Movement of the players' characters. Every player moves its own character and sends
    // its state; the host relays the states of each player to the others.
    using PlayerState = NetProtocol::PlayerState;
    // at most this often a player's state is sent (20 Hz)
    static constexpr uint64_t StateIntervalMs = 50;
    // Sends the state of this player's character (playerId, seq and time are filled in here)
    // when StateIntervalMs have passed since the last one; false when not sent.
    bool     sendPlayerState(const PlayerState& s);
    // Latest state received from another player, nullptr when none yet.
    auto     playerState(PlayerId id) const -> const PlayerState*;

    // Attacks of the players' characters and the hits they deal. Every player sends the attacks
    // of its own character, the host relays them to the others. Only the host deals damage:
    // it sends every hit on a character with a network id to the clients.
    using PlayerAttack = NetProtocol::PlayerAttack;
    using Hit          = NetProtocol::Hit;
    // attacks and hits received are kept until taken, at most this many of each
    static constexpr size_t MaxPending = 256;
    // Sends an attack of this player's character (playerId and time are filled in here);
    // false when offline.
    bool     sendAttack(const PlayerAttack& a);
    // Attacks of the other players' characters received since the last call, oldest first.
    auto     takeAttacks() -> std::vector<PlayerAttack>;
    // Host: a hit in its world w, sent to every client whose player is in it. Ignored on a client.
    void     sendHit(WorldId w, const Hit& h);
    // Client: hits received from the host since the last call, oldest first.
    auto     takeHits() -> std::vector<Hit>;

    // What the players' characters do with items (MP-22). Every player sends what its own character does, the
    // host relays it to the others (for the animations) and alone changes what lies on the ground.
    using PlayerItem = NetProtocol::PlayerItem;
    using ItemTaken  = NetProtocol::ItemTaken;
    // Sends what this player's character did with an item (playerId and time are filled in here);
    // false when offline.
    bool     sendItem(const PlayerItem& e);
    // What the other players' characters did with items since the last call, oldest first.
    auto     takeItems() -> std::vector<PlayerItem>;
    // Host: the answer to a Take of player pid. Ignored on a client and for players not in the session.
    void     answerTake(PlayerId pid, const ItemTaken& answer);
    // Client: the host's answers to this player's Takes since the last call, oldest first.
    auto     takeAnswers() -> std::vector<ItemTaken>;

    // Inventories of the players' characters (MP-23). Every player sends its own character's, the host relays them to
    // the others and keeps the latest of each player for newcomers.
    using PlayerInventory = NetProtocol::PlayerInventory;
    // at most this often a player's inventory is sent while it keeps changing
    static constexpr uint64_t InventoryIntervalMs = 100;
    // inventories received and not taken yet, per player; the oldest go
    static constexpr size_t   MaxPendingInventories = 16;
    // Sends the inventory of this player's character (playerId and time are filled in here), called every frame: it is
    // sent when its items or its entityId differ from the last one sent and InventoryIntervalMs have passed since
    // then; false when not sent.
    bool     sendInventory(const PlayerInventory& inv);
    // The newest inventory of player id received with a time up to upTo (the sender's clock, like
    // PlayerState::time), nothing when none; the older ones up to upTo are dropped with it.
    auto     takeInventory(PlayerId id, int64_t upTo) -> std::optional<PlayerInventory>;

    // The host checks the clients' inventories (MP-36): it keeps what each client's character has had in its last
    // inventory taken, adds what the host has given it since (from the ground, a container, an npc) and takes away
    // what it has given up (dropped, put into a container). A client's Drop and Put are kept back until the
    // inventories received before them are checked, and pass only when the character has the items; a client's
    // inventory reaches the others and takeInventory only checked, without what the character can't have.
    using ItemCount    = NetProtocol::ItemCount;
    using InventoryChange = NetProtocol::InventoryChange;
    using LootTaken    = NetProtocol::LootTaken;
    // client events kept back per player until checked; the oldest go
    static constexpr size_t   MaxPendingChecks = 256;
    // Host: the items the character of player pid has when the host's world creates it (its script's), what its
    // first inventory is checked against. Ignored when the host has checked one of the player's already.
    void     setFirstInventory(PlayerId pid, const std::vector<ItemCount>& items);
    // Host: items a character drops without having them in its inventory (a burning torch it holds)
    void     setHandItems(std::vector<uint32_t> instances);
    // Host: player pid's character has got count items of instance from the host's world (Take, Put of a container,
    // Loot): the next inventories may have that many more of them.
    void     grantItems(PlayerId pid, uint32_t instance, uint32_t count);
    // Host: checks the inventories, Drops and Puts the clients have sent, in the order they came. Called every frame
    // after the takes are answered (grantItems): the Drops and Puts that pass come with the next takeItems and
    // takePlayerMobs, the inventories go to the others.
    // Returns what was refused: the items of an inventory the character can't have, and Drops and Puts of items it
    // hasn't got.
    struct Refused {
      PlayerId  playerId = NoPlayer;
      ItemCount item;
      };
    auto     checkInventories() -> std::vector<Refused>;
    // Host (MP-43): the host's world changes what player pid's character has: another player takes items from the
    // felled character, or the host's scripts take or give items. Of take, as many as the host knows the character has
    // leave what its inventories are checked against; give is added to it. The player is told to do the same
    // (InventoryChange). Returns what is taken, sorted by instance. Ignored on a client and for players not in the session.
    auto     changePlayerItems(PlayerId pid, const std::vector<ItemCount>& take,
                               const std::vector<ItemCount>& give) -> std::vector<ItemCount>;
    // Client: the host's changes of the player's inventory received since the last call, oldest first. The player
    // removes their removed items from its character and adds the added ones before it sends its inventory again: that inventory tells the host so.
    auto     takeInventoryChanges() -> std::vector<InventoryChange>;
    // Host: the answer to a Loot of player pid. Ignored on a client and for players not in the session.
    void     answerLoot(PlayerId pid, const LootTaken& answer);
    // Client: the host's answers to this player's Loots since the last call, oldest first.
    auto     takeLootAnswers() -> std::vector<LootTaken>;

    // Stats of the players' characters (MP-29): hit points, mana, attributes, protection, weapon skills, level,
    // experience. The host owns them: it computes them in its world, every player reports what its own world changed
    // (an item's effect, a fall, the mana of a spell) and the host sends them back to everybody.
    using PlayerStats      = NetProtocol::PlayerStats;
    using PlayerStatChange = NetProtocol::PlayerStatChange;
    // at most this often the host sends the stats of one player while they keep changing
    static constexpr uint64_t StatsIntervalMs = 100;
    // Host: the stats of the character of player s.playerId in its world, called every frame for every player, its
    // own included. Sent to every client when they differ from the last ones sent for the player and StatsIntervalMs
    // have passed since then; newcomers get the latest of every player right after Welcome. Ignored on a client and
    // for players not in the session.
    void     setStats(const PlayerStats& s);
    // Latest stats of player id: on the host as set, on a client as received; nullptr when none.
    auto     playerStats(PlayerId id) const -> const PlayerStats*;
    // Grows with every PlayerStats a client receives. Stays 0 on the host.
    uint64_t statsVersion() const { return statsVer; }
    // Client: the newest stats of this player's own character received since the last call, nothing when none came.
    auto     takeOwnStats() -> std::optional<PlayerStats>;
    // Client: sends a change of the stats of this player's character to the host (playerId is filled in here); false
    // when offline, and on the host.
    bool     sendStatChange(const PlayerStatChange& c);
    // Client: the seq of the next change of the stats of this player's character; grows for the whole session, in
    // every world, never 0.
    uint32_t nextStatChangeSeq();
    // Host: the changes the clients have sent since the last call, oldest first, with playerId of the sender (its
    // entityId may name the character it had before a respawn).
    auto     takeStatChanges() -> std::vector<PlayerStatChange>;

    // What the host's scripts showed or played for the character of a player (MP-30): the experience for a kill, a
    // level up.
    using ScriptNotice = NetProtocol::ScriptNotice;
    // Host: sends notice to player pid. Ignored on a client, for the host itself and for players not in the session.
    void     sendNotice(PlayerId pid, const ScriptNotice& notice);
    // Client: the notices received from the host since the last call, oldest first.
    auto     takeNotices() -> std::vector<ScriptNotice>;

    // Magic states and heals from other players (MP-33). The host's copy of a player's character runs no scripts: a
    // spell that reaches it there is sent to its player, whose own world puts the character into the spell's state;
    // what a player's scripts do to the hit points or mana of another player's character goes to the host, which owns
    // the stats (MP-29).
    using MagicHit        = NetProtocol::MagicHit;
    using AttributeChange = NetProtocol::AttributeChange;
    // Host: sends a spell that has reached the character of player pid. Ignored on a client, for the host itself and
    // for players not in the session.
    void     sendMagicHit(PlayerId pid, const MagicHit& m);
    // Client: the spells received from the host since the last call, oldest first.
    auto     takeMagicHits() -> std::vector<MagicHit>;
    // Client: sends a change of the hit points or mana of another player's character to the host (playerId is filled
    // in here); false when offline, and on the host.
    bool     sendAttributeChange(const AttributeChange& c);
    // Host: the changes the clients have sent since the last call, oldest first, with playerId of the sender.
    auto     takeAttributeChanges() -> std::vector<AttributeChange>;

    // Time of day in the host's world (gtime::toInt()): the host owns the clock, the clients follow.
    // at most this often the host sends its time while the clock runs normally
    static constexpr uint64_t WorldTimeIntervalMs = 1000;
    // a clock this far off the last sent time (game ms) has jumped, e.g. by sleeping: sent at once
    static constexpr int64_t  WorldTimeJump       = 60*60*1000;
    // Host: the current time of its world, called every frame. Sent to the clients every
    // WorldTimeIntervalMs or at once when it has jumped; newcomers get it right after Welcome.
    // Ignored on a client and for negative times.
    void     setWorldTime(int64_t time);
    // Client: the host's time received since the last call, nothing when none came.
    auto     takeWorldTime() -> std::optional<int64_t>;

    // Npcs and items on the ground of the host's world (MP-19, MP-22): the host has them all, the clients create
    // only the ones the host spawns.
    using Entity = NetProtocol::SpawnEntity;
    // Host: every npc of its world w other than the players' characters and every item on the ground, called every
    // frame. The clients whose players are in w are sent the ones they don't have yet (a new id, or an id now naming
    // another instance) and told which are gone; the rest only keeps what newcomers get right after Welcome up to
    // date. Ignored on a client and for worlds not attached.
    void     setEntities(WorldId w, std::vector<Entity> list);
    // Entities of world w by id: on the host as last set, on a client as spawned by the host (only for its own world).
    auto     entities(WorldId w) const -> const std::map<uint32_t,Entity>&;
    // Grows with every change of entities() on a client: its world needs to follow when it differs from the
    // one it followed last. Stays 0 on the host.
    uint64_t entitiesVersion() const { return entityVersion; }

    // What the npcs of the host's world are doing (MP-20): the host runs their AI and routines and sends where
    // they are and which animations they play; a client moves its copies along.
    using NpcState = NetProtocol::NpcState;
    // at most this often the host sends npc states (20 Hz)
    static constexpr uint64_t NpcStateIntervalMs = 50;
    // npcs farther than this from a player's character are not sent to its player
    static constexpr float    NpcViewDistance    = 6000.f;
    // an npc that has changed is sent again for this long, so a lost packet costs no more than a frame
    static constexpr uint64_t NpcRepeatMs        = 200;
    // an npc in view is sent at least this often, even when nothing changes
    static constexpr uint64_t NpcRefreshMs       = 1000;
    // npc states are split into packets of at most about this size, below the usual MTU
    static constexpr size_t   NpcPacketBytes     = 1100;
    // client: npc states received and not taken yet, at most this many (the oldest go)
    static constexpr size_t   MaxPendingNpcStates = 8192;
    // Host: true when NpcStateIntervalMs have passed since the npc states of world w were last sent.
    bool     npcStatesDue(WorldId w) const;
    // Host: the states of the npcs of its world w (seq and time are filled in here), at least of the ones near a
    // player. When due, every client whose player is in w gets the ones near its player's character (its latest
    // PlayerState, else where it was spawned) that it hasn't got yet, that have changed within NpcRepeatMs or haven't
    // been sent for NpcRefreshMs. Ignored on a client, for worlds not attached and while not due.
    void     setNpcStates(WorldId w, const std::vector<NpcState>& list);
    // Client: the npc states received from the host since the last call, oldest first.
    auto     takeNpcStates() -> std::vector<NpcState>;

    // Shots and spells of the npcs of the host's world, and the creatures the players summon (MP-34). The host runs the
    // npcs: their animations come with NpcStates, their arrows and spells with NpcAttack, for the clients to fire them
    // again. A client's scripts create no npcs: the creatures its player's spell calls up are spawned by the host.
    using NpcAttack    = NetProtocol::NpcAttack;
    using PlayerSummon = NetProtocol::PlayerSummon;
    // Host: an npc at x,y,z of its world a.world has shot or emitted a spell (time is filled in here). Sent to every client
    // whose player is in that world and whose character is within NpcViewDistance of it, as setNpcStates picks them.
    // Ignored on a client and for worlds not attached.
    void     sendNpcAttack(const NpcAttack& a, float x, float y, float z);
    // Client: the npc attacks of its world received from the host since the last call, oldest first.
    auto     takeNpcAttacks() -> std::vector<NpcAttack>;
    // Client: the scripts of its world have summoned creatures next to this player's character (playerId is filled in
    // here); false when offline, on the host, and for a count out of 1..MaxSummonCount.
    bool     sendSummon(const PlayerSummon& s);
    // Host: the summons the clients have sent since the last call, oldest first; only next to the player's own
    // character, in the world it is in.
    auto     takeSummons() -> std::vector<PlayerSummon>;

    // Mobs of the host's world: doors, chests, levers, ... (MP-24). The host owns them: every player's character uses
    // the mobs of its own world, a client sends what its character did with them to the host, and the host sends every
    // change of its mobs to the clients.
    using MobState  = NetProtocol::MobState;
    using PlayerMob = NetProtocol::PlayerMob;
    using MobTaken  = NetProtocol::MobTaken;
    // Host: a mob of its world m.world is not as the world file placed it any more, or has changed again. Sent to every
    // client whose player is in that world when it differs from the last one set for the mob or carries a trigger;
    // newcomers get the latest one of every mob of their world (without the trigger) right after Welcome. Ignored on a
    // client and for worlds not attached.
    void     setMob(const MobState& m);
    // The mobs of world w that have changed, by mob: on the host as set, on a client as received (only for its own
    // world), all without their triggers.
    auto     mobs(WorldId w) const -> const std::map<uint32_t,MobState>&;
    // client: mob changes received and not taken yet, at most this many (the oldest go)
    static constexpr size_t MaxPendingMobs = 4096;
    // Client: the mob changes of its world received from the host since the last call, oldest first, with their triggers; the
    // trigger of a change this player's own character made (MobState::by) is left out: its world has sent it already.
    auto     takeMobChanges() -> std::vector<MobState>;
    // Client: sends what this player's character did with a mob to the host (playerId is filled in here); false when
    // offline, and on the host.
    bool     sendMob(const PlayerMob& e);
    // Host: what the clients' characters did with mobs of the worlds they are in since the last call, oldest first.
    auto     takePlayerMobs() -> std::vector<PlayerMob>;
    // Host: the answer to a Take of player pid. Ignored on a client and for players not in the session.
    void     answerMobTake(PlayerId pid, const MobTaken& answer);
    // Client: the host's answers to this player's Takes since the last call, oldest first.
    auto     takeMobAnswers() -> std::vector<MobTaken>;

    // Movers of the host's world: gates, lifts, ... (MP-32). The host owns the triggers that move them; the clients'
    // movers follow the host's.
    using MoverState = NetProtocol::MoverState;
    // Host: a mover of its world m.world has started, turned or stopped. Sent to every client whose player is in that
    // world when it differs from the last one set for the mover; newcomers get the latest one of every mover of their
    // world right after Welcome. Ignored on a client and for worlds not attached.
    void     setMover(const MoverState& m);
    // The movers of world w that have changed, by mover: on the host as set, on a client as received (only for its own
    // world).
    auto     movers(WorldId w) const -> const std::map<uint32_t,MoverState>&;
    // Client: the mover changes of its world received from the host since the last call, oldest first; at most
    // MaxPendingMobs of them (the oldest go).
    auto     takeMoverChanges() -> std::vector<MoverState>;

    // Service the network: handshake, chat, players joining and leaving.
    void     poll(uint32_t timeoutMs = 0);
    // Send a chat line to the other players; false when offline or the text is empty.
    // The line is also reported through onMessage, like the ones from other players.
    bool     sendChat(std::string_view text);

    // Chat lines and session notices ("X joined", rejections, ...) to show to the player.
    std::function<void(std::string_view)> onMessage;

  private:
    NetSession(bool server, std::string_view name);

    void     hostEvent  (const NetTransport::Event& e);
    void     clientEvent(const NetTransport::Event& e);
    void     onHello    (NetTransport::PeerId peer, const NetProtocol::Hello& hello);
    void     reject     (NetTransport::PeerId peer, const NetProtocol::Reject& r);

    void     onPlayerState(PlayerId from, NetProtocol::PlayerState s, NetTransport::PeerId peer);
    void     onAttack     (PlayerId from, NetProtocol::PlayerAttack a, NetTransport::PeerId peer);
    void     onItem       (PlayerId from, NetProtocol::PlayerItem e, NetTransport::PeerId peer);
    void     onInventory  (PlayerId from, NetProtocol::PlayerInventory inv, NetTransport::PeerId peer);
    void     acceptInventory(PlayerId from, NetProtocol::PlayerInventory inv, NetTransport::PeerId peer);
    void     relayItem    (PlayerId from, const NetProtocol::PlayerItem& e, NetTransport::PeerId peer);
    void     checkPending (PlayerId pid, std::vector<Refused>& refused);
    bool     spendItems   (PlayerId pid, uint32_t instance, uint32_t count);
    void     sendChange   (PlayerId pid, InventoryChange change);
    auto     peerOf       (PlayerId pid) const -> NetTransport::PeerId;
    void     forgetPlayer (PlayerId id);
    void     clearWorld   ();

    void     send       (NetTransport::PeerId peer, const NetProtocol::Message& msg,
                         NetTransport::Channel ch = NetTransport::Reliable);
    void     sendOthers (NetTransport::PeerId except, const NetProtocol::Message& msg,
                         NetTransport::Channel ch = NetTransport::Reliable);
    // host: to every client whose player is in world w, but except
    void     sendWorld  (WorldId w, NetTransport::PeerId except, const NetProtocol::Message& msg,
                         NetTransport::Channel ch = NetTransport::Reliable);
    void     notify     (const std::string& text);
    void     chatLine   (PlayerId from, std::string_view text);

    NetTransport                                     net;
    const bool                                       server = false;
    State                                            st     = State::Connecting;
    PlayerId                                         self   = NoPlayer;
    std::string                                      name;
    // what the session has of each world: on the host of the ones attached, on a client the names of all and the
    // contents of its own
    struct WorldData {
      std::string                                    name;
      std::map<uint32_t,Entity>                      entities;
      std::map<uint32_t,MobState>                    mobs;
      std::map<uint32_t,MoverState>                  movers;
      std::string                                    arrival;
      uint32_t                                       npcSeq    = 0;
      uint64_t                                       npcSentAt = 0;
      };
    std::map<WorldId,WorldData>                      worlds;
    WorldId                                          curWorld    = NetProtocol::NoWorld;
    WorldId                                          lastWorld   = NetProtocol::NoWorld;
    bool                                             curAttached = false;
    // host: where the players go in the next world attached; client: the host's ChangeWorld not taken yet
    std::string                                      nextArrival;
    std::optional<ChangeWorld>                       worldChange;
    // host: passages taken by the clients' characters not taken yet; client: when its last one was sent
    std::vector<PlayerPortal>                        portals;
    uint64_t                                         portalSentAt = 0;
    bool                                             worldJoined = false;
    uint64_t                                         startTime = 0;

    std::map<PlayerId,std::string>                   players;
    std::map<PlayerId,Avatar>                        avatars;
    std::map<PlayerId,PlayerState>                   states;
    uint32_t                                         stateSeq  = 0;
    uint64_t                                         stateSent = 0;
    std::vector<PlayerAttack>                        attacks;
    std::vector<Hit>                                 hits;
    std::vector<PlayerItem>                          itemEvents;
    std::vector<ItemTaken>                           answers;
    std::vector<Avatar>                              respawns;
    // received inventories not taken yet (oldest first), and on the host the latest of every player, its own included
    std::map<PlayerId,std::deque<PlayerInventory>>   inventories;
    std::map<PlayerId,PlayerInventory>               latestInventory;
    std::optional<PlayerInventory>                   inventorySent;
    uint64_t                                         inventorySentAt = 0;
    // host: what each client's character may have (MP-36), and what the client has sent that waits for the check
    struct Pending {
      std::variant<PlayerInventory,PlayerItem,PlayerMob> msg;
      NetTransport::PeerId                           peer = NetTransport::InvalidPeer;
      };
    struct InventoryCheck {
      bool                                           known = false; // first inventory set
      std::map<uint32_t,uint32_t>                    have;    // by instance, as last checked
      std::map<uint32_t,uint64_t>                    granted; // given by the host since
      uint32_t                                       changeSent = 0;
      std::deque<Pending>                            pending;
      };
    std::map<PlayerId,InventoryCheck>                invChecks;
    std::vector<uint32_t>                            handItems;
    // client: the host's changes not taken yet, and the last one taken (sent as PlayerInventory::changeSeq)
    std::vector<InventoryChange>                        invChanges;
    uint32_t                                         changeApplied = 0;
    std::vector<LootTaken>                           lootAnswers;
    // host: the latest stats set of every player and the last ones sent (with when); client: as received
    std::map<PlayerId,PlayerStats>                   statsMap;
    std::map<PlayerId,std::pair<PlayerStats,uint64_t>> statsSent;
    std::optional<PlayerStats>                       ownStats;
    uint64_t                                         statsVer = 0;
    std::vector<PlayerStatChange>                    statChanges;
    uint32_t                                         statSeq = 0;
    uint64_t                                         entityVersion = 0;
    std::vector<MobState>                            mobChanges;
    std::vector<PlayerMob>                           mobEvents;
    std::vector<MobTaken>                            mobAnswers;
    std::vector<MoverState>                          moverChanges;
    std::vector<ScriptNotice>                        notices;
    std::vector<MagicHit>                            magicHits;
    std::vector<AttributeChange>                     attributeChanges;
    std::vector<NpcAttack>                           npcAttacks;
    std::vector<PlayerSummon>                        summons;
    // host: what each client has been sent of each npc; client: the npc states not taken yet
    struct NpcSent {
      NpcState st;
      uint64_t changed = 0;
      uint64_t sent    = 0;
      };
    std::map<PlayerId,std::unordered_map<uint32_t,NpcSent>> npcSent;
    std::vector<NpcState>                            npcStates;
    // host: last time of its world set and last one sent (with when); client: the host's time not taken yet
    std::optional<int64_t>                           worldTime;
    std::optional<int64_t>                           worldTimeSent;
    uint64_t                                         worldTimeSentAt = 0;
    // host: player of each connected peer, NoPlayer until its Hello is accepted
    std::unordered_map<NetTransport::PeerId,PlayerId> peers;
    PlayerId                                         nextPlayer = HostPlayer+1;
    // client: the connection to the host
    NetTransport::PeerId                             hostPeer = NetTransport::InvalidPeer;
  };
