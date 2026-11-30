#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <variant>
#include <vector>

// Binary message format of the multiplayer protocol, independent of the transport.
//
// Every packet starts with a one-byte MsgType followed by the message fields.
// Integers are little-endian, strings are a u16 byte length followed by UTF-8 bytes.
//
// Handshake: the client sends Hello; the server answers with Welcome or with Reject and
// then drops the connection. The layout of Hello's first fields (magic, version) and of
// Reject must never change: that is what lets an old client and a new server tell each
// other that their versions differ.
namespace NetProtocol {

  // bump on every incompatible change of any message
  constexpr uint16_t Version = 26;
  // "OGMP", identifies OpenGothic multiplayer traffic
  constexpr uint32_t Magic   = 0x504D474F;

  // animations of a character sent in NpcState and PlayerState, and the length of their names
  constexpr size_t   MaxNpcAnims       = 4;
  constexpr size_t   MaxAnimNameLength = 48;

  // players in one session, the host included
  constexpr size_t   MaxPlayers     = 8;

  constexpr size_t   MaxNameLength  = 32;
  constexpr size_t   MaxWorldLength = 64;
  constexpr size_t   MaxChatLength  = 512;
  constexpr size_t   MaxReasonLength = 256;
  constexpr size_t   MaxWayPointLength = 64;

  // A world of the server (MP-38). The server gives every world it loads a new id, a world loaded again (another
  // visit) too, so that what is still under way for an earlier one is told apart. Every message about the contents of
  // a world carries its id, or names an entity: entity ids are unique in the whole session, across all of its worlds.
  // A client follows only the world its player is in and ignores the others; the server ignores what a player sends
  // about a world its character is not in. Today the server has one world at a time; later players may be in
  // different worlds at once (parallel worlds, MP-39..MP-41).
  using WorldId = uint16_t;
  constexpr WorldId NoWorld = 0;

  enum class MsgType : uint8_t {
    Hello   = 1,
    Welcome = 2,
    Reject  = 3,
    Chat    = 4,
    PlayerJoined = 5,
    PlayerLeft   = 6,
    PlayerSpawn  = 7,
    PlayerState  = 8,
    WorldTime    = 9,
    PlayerAttack = 10,
    Hit          = 11,
    SpawnEntity  = 12,
    DespawnEntity = 13,
    NpcStates    = 14,
    PlayerItem   = 15,
    ItemTaken    = 16,
    PlayerInventory = 17,
    MobState     = 18,
    PlayerMob    = 19,
    MobTaken     = 20,
    PlayerStats  = 21,
    PlayerStatChange = 22,
    ScriptNotice = 23,
    WorldInfo    = 24,
    PlayerPortal = 25,
    ChangeWorld  = 26,
    MoverState   = 27,
    MagicHit     = 28,
    AttributeChange = 29,
    NpcAttack    = 30,
    PlayerSummon = 31,
    InventoryChange = 32,
    LootTaken    = 33,
    };

  enum class RejectReason : uint8_t {
    VersionMismatch = 1,
    BadName         = 2,
    ServerFull      = 3,
    Malformed       = 4,
    };

  // client -> server, first message after connecting
  struct Hello {
    uint16_t    version = Version;
    std::string name;
    };

  // server -> client, handshake accepted: the client's player is in world worldId, named worldName (MP-38)
  struct Welcome {
    uint32_t    playerId   = 0;
    std::string worldName;
    uint64_t    serverTick = 0;
    WorldId     worldId    = NoWorld; // never NoWorld
    };

  // server -> client, reliable: world id of the server is the world named name (MP-38). Sent to every client when the
  // server loads a world, and to a newcomer right after Welcome for every other world of the server, before anything
  // that refers to it.
  struct WorldInfo {
    WorldId     world = NoWorld; // never NoWorld
    std::string name;            // never empty
    };

  // server -> client, handshake refused; the server disconnects right after
  struct Reject {
    RejectReason reason        = RejectReason::Malformed;
    uint16_t     serverVersion = Version;
    std::string  text;
    };

  // client -> server: playerId is ignored, the server fills it in and relays to everyone
  struct Chat {
    uint32_t    playerId = 0;
    std::string text;
    };

  // server -> client: a player is in the session; right before Welcome the server sends one
  // for every player already there (the host included), later one for every newcomer
  struct PlayerJoined {
    uint32_t    playerId = 0;
    std::string name;
    };

  // server -> client: a player has left the session
  struct PlayerLeft {
    uint32_t    playerId = 0;
    };

  // server -> client: the character of a player is in the server's world under network id
  // entityId (see NetEntityId), at position x,y,z turned by rotation (degrees, Npc::rotation()).
  // Sent when a character is spawned or respawned with a new id, and to a newcomer right after
  // Welcome for every character already there. For its own player the client only takes over the id,
  // unless the character is respawned (MP-16).
  struct PlayerSpawn {
    enum Flag : uint8_t {
      Respawn  = 1<<0, // the character was dead and is back to life here, with full hit points and a new id;
                       // never set in the ones a newcomer gets
      AllFlags = (1<<1)-1,
      };
    uint32_t    playerId = 0;
    uint32_t    entityId = 0;
    WorldId     world    = NoWorld; // the world the character is in (MP-38), never NoWorld
    float       x = 0, y = 0, z = 0;
    float       rotation = 0;
    uint8_t     flags    = 0;   // Flag
    };

  // player -> server -> other players, over the unreliable channel ~20 times a second: where a
  // player's own character is and what it is doing. Each player moves its own character;
  // the server relays the states (with playerId filled in) and applies them to its world.
  // seq grows with every state of one player, so a late packet can be told from a newer one;
  // time is the sender's session clock in ms, for interpolation (MP-11).
  struct PlayerState {
    uint32_t    playerId    = 0;
    uint32_t    entityId    = 0;   // character the state belongs to (PlayerSpawn::entityId)
    uint32_t    seq         = 0;
    uint32_t    time        = 0;
    float       x = 0, y = 0, z = 0;
    float       rotation    = 0;   // degrees, Npc::rotation()
    uint32_t    bodyState   = 0;   // BodyState, Npc::bodyStateMasked()
    uint16_t    anim        = 0;   // AnimationSolver::Anim last started by the character
    uint8_t     walkMode    = 0;   // WalkBit, with being in water, swimming or diving (MP-35)
    uint8_t     weaponState = 0;   // WeaponState
    uint32_t    spell       = 0;   // script symbol of the rune or scroll in hand (weaponState Mage), 0: none (MP-18);
                                   // the weapons the character has on come with PlayerInventory (MP-23)
    float       pitch       = 0;   // degrees, -90..90, Npc::rotationY(): up or down while diving (MP-35)
    uint8_t     flags       = 0;   // Flag

    enum Flag : uint8_t {
      Torch    = 1<<0, // the character holds a burning torch (MP-35)
      AllFlags = (1<<1)-1,
      };
    // while the character uses a mob (MP-24): the names of the animations playing, like NpcState::anims (at most
    // MaxNpcAnims of MaxAnimNameLength); empty otherwise, when anim says what the character does
    std::vector<std::string> anims;
    };

  // server -> client, about once a second and after every jump of the clock: the time of day in
  // the server's world (gtime::toInt(), game milliseconds since day 0, 0:00). Clients keep their
  // clock running in between but always take this one over (MP-12).
  struct WorldTime {
    int64_t     time = 0;      // never negative
    };

  // moves of PlayerAttack, the combat actions of PlayerIntent that start one
  enum class AttackMove : uint8_t {
    Swing      = 1, // ActForward: fists or weapon forward, continuing a combo
    SwingLeft  = 2, // ActLeft
    SwingRight = 3, // ActRight
    Parade     = 4, // ActBack
    Finish     = 5, // ActKill: finishing move on an unconscious character
    Shoot      = 6, // ActForward with a bow or crossbow drawn: an arrow or bolt is fired (MP-17)
    Invest     = 7, // ActForward with a spell drawn: the player starts charging a spell (MP-18)
    Cast       = 8, // the spell is released: its projectile or effect is emitted (MP-18)
    Release    = 9, // the cast animation of a spell starts, before Cast emits it
    };

  // player -> server -> other players, reliable: a player's character has started an attack.
  // The others replay it on their copy of the character when their playback of its states
  // (NetInterpolator) reaches time; only the host's copy deals damage, see Hit.
  // A shot is fired again by the copy: at target, where the receiver has it, like the sender aimed at its
  // own view of it; without a target (or one unknown to the receiver) along dx,dy,dz.
  struct PlayerAttack {
    uint32_t    playerId = 0;
    uint32_t    entityId = 0;   // attacking character (PlayerSpawn::entityId)
    uint32_t    time     = 0;   // sender's session clock in ms, the clock of PlayerState::time
    uint32_t    target   = 0;   // entity id of the character aimed at, 0: none
    AttackMove  move     = AttackMove::Swing;
    float       dx = 0, dy = 0, dz = 0; // Shoot, Cast: initial velocity of the arrow or spell projectile; 0,0,0 otherwise
    uint32_t    spell    = 0;   // Invest, Release, Cast: script symbol of the rune or scroll (never 0); 0 otherwise
    uint8_t     level    = 0;   // Cast: level the spell was charged to, 1..MaxSpellLevel; 0 otherwise
    };

  // highest level of a charged spell (Npc cast states CS_Emit_0..CS_Emit_Last)
  constexpr uint8_t MaxSpellLevel = 16;

  // server -> client, reliable: a character with a network id was hit in the server's world.
  // The server alone deals damage; a client plays the effects and takes the hit points over.
  struct Hit {
    enum Flag : uint8_t {
      Effect   = 1<<0, // the weapon's hit effect (sound, blood)
      Blocked  = 1<<1, // parried: block effect, no damage
      Stumble  = 1<<2, // the target is thrown back (stumble animation)
      StumbleB = 1<<3, // with the StumbleB animation instead of StumbleA
      DontKill = 1<<4, // at no hit points the target falls unconscious instead of dying
      Scream   = 1<<5, // the target cries out
      // the state of the target after the hit (MP-16), at most one of them
      Dead        = 1<<6, // dead
      Unconscious = 1<<7, // fallen unconscious
      AllFlags    = 0xFF,
      };
    uint32_t    attacker = 0;   // entity id, 0: none or unknown to the network
    uint32_t    target   = 0;   // entity id, never 0
    int32_t     hp       = 0;   // hit points of the target after the hit, >= 0
    int32_t     damage   = 0;   // hit points taken, >= 0
    uint8_t     flags    = 0;   // Flag
    int32_t     spell    = -1;  // spell id (C_ITEM::spell) of the spell that hit, -1: none (MP-18)
    };

  // kinds of entities the server spawns in the clients' worlds
  enum class EntityKind : uint8_t {
    Npc  = 1,
    Item = 2, // an item on the ground (MP-22)
    };

  // orientation of an item in the world: the x, y and z axes of its matrix, 3 floats each
  using ItemAxes = std::array<float,9>;
  constexpr ItemAxes IdentityAxes = {1,0,0, 0,1,0, 0,0,1};

  // server -> client, reliable: an entity of the server's world, other than a player's character
  // (PlayerSpawn), is in the client's world too under network id entityId (MP-19). Clients create no npcs and
  // no items on the ground of their own: they have only the ones the server spawns (items: MP-22). Sent when the server's world gets the entity, and to
  // a newcomer right after Welcome for every entity already there, with what the entity is like then.
  // An entity id that comes again names a new entity: the client replaces the one it had under that id.
  struct SpawnEntity {
    enum Flag : uint8_t {
      Dead        = 1<<0, // lies dead
      Unconscious = 1<<1, // lies unconscious; at most one of them
      Dynamic     = 1<<2, // item: dropped in the game rather than placed with the world, falls and rolls (physics)
      AllFlags    = (1<<3)-1,
      NpcFlags    = Dead|Unconscious,
      ItemFlags   = Dynamic,
      };
    uint32_t    entityId = 0;   // never 0
    WorldId     world    = NoWorld; // never NoWorld (MP-38)
    EntityKind  kind     = EntityKind::Npc;
    uint32_t    instance = 0;   // script symbol of the instance (C_NPC, C_ITEM) the entity is made from, never 0
    float       x = 0, y = 0, z = 0;
    float       rotation = 0;   // npc: degrees, Npc::rotation(); item: 0
    int32_t     hp       = 0;   // npc: hit points, >= 0; item: 0
    uint8_t     flags    = 0;   // Flag, only the ones of its kind
    // items only, not encoded for npcs
    uint32_t    count    = 0;   // how many of the item lie there (a stack), >= 1
    ItemAxes    axes     = IdentityAxes;
    };

  // server -> client, reliable: the entity is gone from the server's world, e.g. removed by the scripts
  struct DespawnEntity {
    uint32_t    entityId = 0;   // never 0
    WorldId     world    = NoWorld; // never NoWorld (MP-38)
    };

  // npcs in one NpcStates packet (the sender splits them to stay under the MTU)
  constexpr size_t MaxNpcStates      = 255;

  // what an npc of the server's world is doing (MP-20), one entry of NpcStates. Npcs run their AI and routines
  // only in the server's world; a client moves its copy along these and plays the same animations.
  struct NpcState {
    uint32_t    entityId    = 0;   // SpawnEntity::entityId, never 0
    uint32_t    seq         = 0;   // of the NpcStates it came in, not encoded per npc
    uint32_t    time        = 0;   // likewise
    float       x = 0, y = 0, z = 0;
    float       rotation    = 0;   // degrees, Npc::rotation()
    uint32_t    bodyState   = 0;   // BodyState, Npc::bodyStateMasked()
    int32_t     hp          = 0;   // hit points, >= 0
    uint8_t     walkMode    = 0;   // WalkBit
    uint8_t     weaponState = 0;   // WeaponState
    uint32_t    spell       = 0;   // script symbol of the rune or scroll in hand (weaponState Mage), 0: none (MP-34)
    // names of the animations playing (one per layer of the pose, lowest layer first), at most MaxNpcAnims of
    // MaxAnimNameLength: the npc's routine (sitting, sweeping, praying, ...) as much as its walk or its blows
    std::vector<std::string> anims;

    bool operator == (const NpcState& o) const = default;
    };

  // server -> client over the unreliable channel ~20 times a second: the npcs near the client's player that have
  // changed lately (and each of them at least once a second); seq grows with every NpcStates of the server,
  // time is the server's session clock in ms, like PlayerState::time
  struct NpcStates {
    WorldId               world = NoWorld; // never NoWorld (MP-38)
    uint32_t              seq  = 0;
    uint32_t              time = 0;
    std::vector<NpcState> npcs; // at most MaxNpcStates
    };

  // what a player's character does with an item (MP-22)
  enum class ItemMove : uint8_t {
    Take = 1, // picks an item up from the ground
    Drop = 2, // drops an item from its inventory: puts it down, loses its weapon when felled, throws its torch away
    Use  = 3, // eats, drinks or reads an item from its inventory (an item with an animation of its own)
    Loot = 4, // takes items from a felled or dead npc or player's character (MP-36, MP-43): the server only, never relayed
    };

  // how many of one item a player can drop at once
  constexpr uint32_t MaxItemCount = 1000000;

  // player -> server -> other players, reliable, sent as the character's animation starts: a player's character has
  // done something with an item. The others play the animation on their copy of the character when their playback
  // of its states reaches time, like PlayerAttack. Only the server changes what lies on the ground:
  //  - Take asks the server for the item; the server answers the player with ItemTaken, and the item is despawned
  //    for everyone (DespawnEntity) when it was granted. Until then the player holds the item aside;
  //  - Drop has the server put the item down where the player dropped it, and spawn it for everyone (SpawnEntity);
  //  - Use changes nothing on the ground: the item's effect (its script) runs only for the player's own character,
  //    the copies play the animation; what the effect did to the character's stats reaches the server with
  //    PlayerStatChange and everybody with PlayerStats (MP-29);
  //  - Loot goes to the server only: the character has taken items from a felled or dead npc, or another player's
  //    felled character (item: its entity id), which the server answers with LootTaken (MP-36, MP-43).
  struct PlayerItem {
    enum Flag : uint8_t {
      Animated = 1<<0, // Drop: the character plays the drop animation (not when a weapon falls from its hand)
      AllFlags = (1<<1)-1,
      };
    uint32_t    playerId = 0;
    uint32_t    entityId = 0;   // the character (PlayerSpawn::entityId)
    uint32_t    time     = 0;   // sender's session clock in ms, the clock of PlayerState::time
    ItemMove    move     = ItemMove::Take;
    uint32_t    item     = 0;   // Take: entity id of the item on the ground (SpawnEntity), Loot: of the npc, never 0;
                                // 0 otherwise
    uint32_t    instance = 0;   // script symbol of the item (C_ITEM), never 0
    uint32_t    count    = 0;   // Take, Drop, Loot: how many, 1..MaxItemCount; Use: 1
    float       x = 0, y = 0, z = 0; // Take: where the item lies; Drop: where it is dropped
    ItemAxes    axes     = IdentityAxes; // Drop: orientation of the dropped item
    uint8_t     flags    = 0;   // Flag
    };

  // server -> player, reliable: the answer to the player's Take of item (PlayerItem::item). Granted: the item was
  // still there and is now the player's, the player puts it into its inventory. Refused: somebody else was quicker,
  // or the character is too far away; the player lets go of it.
  struct ItemTaken {
    uint32_t    item    = 0;    // entity id, never 0
    bool        granted = false;
    };

  // items in one PlayerInventory, and the highest count of one of them
  constexpr size_t   MaxInventoryItems = 1024;
  constexpr uint32_t MaxInventoryCount = 100000000;
  // magic slots of equipped runes and scrolls (Item::slot()): the first one and how many there are
  constexpr uint8_t  FirstSpellSlot = 3;
  constexpr uint8_t  SpellSlots     = 8;

  // one item of a PlayerInventory: all of the character's items of one instance
  struct InventoryItem {
    uint32_t    instance = 0;     // script symbol of the item (C_ITEM), never 0
    uint32_t    count    = 0;     // how many, 1..MaxInventoryCount
    bool        equipped = false; // worn or in a weapon slot: armor, belt, amulet, ring, weapon, shield, rune, scroll
    uint8_t     slot     = 0;     // equipped rune or scroll: its magic slot, FirstSpellSlot..FirstSpellSlot+SpellSlots-1;
                                  // 0 otherwise (the other items have one slot of their kind)

    bool operator == (const InventoryItem& o) const = default;
    };

  // player -> server -> other players, reliable, whenever the player's character has other items than when last sent
  // (and again for a new entityId): the whole inventory of the character (MP-23). Each player keeps its own character's
  // inventory; the others give their copy of the character these items (made by their own scripts from the instance),
  // equip what is equipped and drop the rest, when their playback of its states reaches time, so that items come and go
  // with the animations of PlayerItem and PlayerAttack. A newcomer gets the latest of every player right after Welcome.
  // The server checks every one against the last one it took from the player (MP-36): an item may only come from the
  // ground (ItemTaken), a container (MobTaken), an npc (LootTaken), or be in the character's first inventory; what
  // else the player has more of is taken out of the inventory before the server keeps it and sends it on, and the
  // player is told to remove it (InventoryChange).
  struct PlayerInventory {
    uint32_t    playerId = 0;
    uint32_t    entityId = 0;   // the character (PlayerSpawn::entityId)
    uint32_t    time     = 0;   // sender's session clock in ms, the clock of PlayerState::time
    uint32_t    changeSeq   = 0;   // the last InventoryChange the player has applied, 0: none
    std::vector<InventoryItem> items; // at most MaxInventoryItems, every instance at most once, sorted by instance

    bool operator == (const PlayerInventory& o) const = default;
    };

  // one item and how many of it: in a container, or taken out of an inventory
  struct ItemCount {
    uint32_t    instance = 0;     // script symbol of the item (C_ITEM), never 0
    uint32_t    count    = 0;     // how many, 1..MaxInventoryCount

    bool operator == (const ItemCount& o) const = default;
    };

  // server -> player, reliable: the server changes what the player's character has (MP-36, MP-43). Items the player's
  // PlayerInventory had without getting them from the server, items another player has taken from the felled character,
  // or items the server's scripts have taken (removed) or given (added). The player removes the removed ones from its
  // character (as many as it still has), adds the added ones, and sends seq as PlayerInventory::changeSeq from then on;
  // until then the server takes the removed items out of every inventory of the player without another change.
  struct InventoryChange {
    uint32_t    seq      = 0;   // never 0, one more than the last change sent to the player
    std::vector<ItemCount> removed; // 0..MaxInventoryItems of them, sorted by instance
    std::vector<ItemCount> added;   // likewise; removed and added are not both empty

    bool operator == (const InventoryChange& o) const = default;
    };

  // server -> player, reliable: the answer to the player's Loot (MP-36): how many of the items the npc still had, or
  // gives away at all (not to a living npc, not when too far away), are the player's now; the player gives the rest back
  // (its character has taken them already). Another player's felled character gives what the server knows it has; that
  // player is told to remove them (InventoryChange, MP-43).
  struct LootTaken {
    uint32_t    npc      = 0;   // entity id of the npc or the other player's character, never 0
    uint32_t    instance = 0;   // never 0
    uint32_t    count    = 0;   // asked for, 1..MaxItemCount
    uint32_t    granted  = 0;   // 0..count

    bool operator == (const LootTaken& o) const = default;
    };

  // Mobs (MP-24): the doors, chests, levers, benches, ... placed with the world. A mob is named by its place among the
  // mobs of the world (World::mobsiById), the same in every world loaded from the same world file.
  // highest state of a mob (Interactive::stateCount), and the state of one nobody has used (-1)
  constexpr int32_t  MaxMobState = 64;
  constexpr int32_t  NoMobState  = -1;

  // the trigger event a mob sends to its target (a gate moved by a lever, ...) as it is used
  enum class MobTrigger : uint8_t {
    None      = 0,
    Trigger   = 1,
    Untrigger = 2,
    };

  // one item in a container: all of its items of one instance
  using MobItem = ItemCount;

  // server -> client, reliable: a mob of the server's world is in another state than the world file placed it in, or
  // has other contents (MP-24). The server owns the mobs: sent whenever one changes, and to a newcomer right after
  // Welcome for every mob changed since the world was loaded. Npcs and the players' characters use the mobs of their
  // own worlds: a player's changes reach the server with PlayerMob, and the server sends them on with this.
  struct MobState {
    enum Flag : uint8_t {
      Cracked  = 1<<0, // the lock is open (picked, or opened with the key): nobody needs to pick it again
      AllFlags = (1<<1)-1,
      };
    WorldId     world    = NoWorld; // never NoWorld (MP-38): mob ids are the ones of the world's file
    uint32_t    mob      = 0;
    int32_t     state    = NoMobState; // NoMobState..MaxMobState
    uint8_t     flags    = 0;   // Flag
    MobTrigger  trigger  = MobTrigger::None; // sent by the mob to its target in this change; never to a newcomer
    uint32_t    by       = 0;   // the player whose character made this change (a client leaves the trigger to its own
                                // world), 0: the server's world itself
    std::vector<MobItem> items; // containers only: all of their contents, at most MaxInventoryItems, sorted by instance

    bool operator == (const MobState& o) const = default;
    };

  // what a player's character does with a mob
  enum class MobMove : uint8_t {
    State = 1, // uses it: the mob is in state now
    Take  = 2, // takes items out of a container
    Put   = 3, // puts items into a container
    };

  // player -> server, reliable: a player's character has used a mob of the player's world (MP-24). The server does
  // the same to its mob and sends the change to everybody (MobState). A Take is answered with MobTaken: somebody else
  // may have taken the items first.
  struct PlayerMob {
    uint32_t    playerId = 0;
    uint32_t    entityId = 0;   // the character (PlayerSpawn::entityId)
    WorldId     world    = NoWorld; // the world of the mob, never NoWorld (MP-38)
    uint32_t    mob      = 0;
    MobMove     move     = MobMove::State;
    int32_t     state    = NoMobState; // State: NoMobState..MaxMobState; NoMobState otherwise
    uint8_t     flags    = 0;   // State: MobState::Flag; 0 otherwise
    MobTrigger  trigger  = MobTrigger::None; // State: sent by the mob on the way; None otherwise
    uint32_t    instance = 0;   // Take, Put: script symbol of the item, never 0; 0 otherwise
    uint32_t    count    = 0;   // Take, Put: how many, 1..MaxInventoryCount; 0 otherwise
    };

  // server -> player, reliable: the answer to the player's Take: how many of the items were still in the container and
  // are the player's now; the player gives the rest back (its character has taken them already)
  struct MobTaken {
    WorldId     world    = NoWorld; // the world of the mob, never NoWorld (MP-38)
    uint32_t    mob      = 0;
    uint32_t    instance = 0;   // never 0
    uint32_t    count    = 0;   // asked for, 1..MaxInventoryCount
    uint32_t    granted  = 0;   // 0..count
    };

  // Stats of the players' characters (MP-29)
  constexpr size_t StatAttributes = 8; // ATR_HITPOINTS..ATR_REGENERATEMANA (C_NPC.attribute)
  constexpr size_t StatProtections = 8; // C_NPC.protection, by damage type
  constexpr size_t StatHitChances = 5; // C_NPC.hitchance: unused, one-handed, two-handed, bow, crossbow

  // what makes a character strong: its attributes (hit points, mana, strength, dexterity, regeneration and their
  // maximums), protection, the skill with its weapons and its progress (level, experience, learning points). Absolute
  // values in PlayerStats, changes in PlayerStatChange.
  struct Stats {
    std::array<int32_t,StatAttributes>  attributes = {};
    std::array<int32_t,StatProtections> protection = {};
    std::array<int32_t,StatHitChances>  hitChance  = {};
    int32_t     level   = 0;
    int32_t     exp     = 0;
    int32_t     expNext = 0;
    int32_t     lp      = 0;

    bool operator == (const Stats& o) const = default;
    };

  // server -> client, reliable: the stats of a player's character in the server's world (MP-29). The server owns
  // them: it deals the damage, regenerates hit points and mana, gives the experience and applies what the players
  // report with PlayerStatChange. Sent whenever they change (or ack does), and to a newcomer right after Welcome for
  // every player. Every client takes them over: for its own character on top of the changes the server hasn't
  // applied yet (after ack), for the copies of the others as they are.
  struct PlayerStats {
    uint32_t    playerId = 0;
    uint32_t    entityId = 0;   // the character (PlayerSpawn::entityId)
    uint32_t    ack      = 0;   // PlayerStatChange::seq of the latest change of this player applied, 0: none yet
    Stats       stats;

    bool operator == (const PlayerStats& o) const = default;
    };

  // player -> server, reliable: the player's own world has changed the stats of its character by delta: an item's
  // effect (a potion, a ring or amulet put on or taken off), a fall, the mana of a spell (MP-29). The server applies the
  // change to its own copy of the character and answers with PlayerStats; until then the player keeps it on top of the
  // server's stats. seq grows with every change of one player, never 0.
  struct PlayerStatChange {
    uint32_t    playerId = 0;
    uint32_t    entityId = 0;   // the character (PlayerSpawn::entityId)
    uint32_t    seq      = 0;
    Stats       delta;
    };

  constexpr size_t MaxNoticeLength = 256;
  constexpr size_t MaxFontLength   = 64;

  // server -> player, reliable: what the server's scripts showed on the screen or played as a sound for the player's
  // character, e.g. "Experience + 40", a level up and its sound when the player's character has killed an npc
  // (MP-30). The player shows it as its own scripts would have.
  struct ScriptNotice {
    enum class Kind : uint8_t {
      Print       = 1, // PrintScreen: text at x, y (percent of the screen, -1: centered), font, for time seconds
      Sound       = 2, // Snd_Play: the sound effect named text
      };
    Kind        kind = Kind::Print;
    std::string text;           // never empty
    std::string font;           // Print only
    int32_t     x    = -1;
    int32_t     y    = -1;
    int32_t     time = 0;

    bool operator == (const ScriptNotice& o) const = default;
    };

  // player -> server, reliable: the player's character has walked into a passage to another world (a change-level
  // trigger, MP-31). A player doesn't change worlds on its own: the server decides who goes. Today it sends every player
  // (ChangeWorld) once all of their characters are near the one at the passage, and tells them to gather otherwise;
  // with parallel worlds (MP-41) it can send this player alone.
  struct PlayerPortal {
    uint32_t    playerId = 0;
    uint32_t    entityId = 0;   // the character (PlayerSpawn::entityId), never 0
    WorldId     world    = NoWorld; // the world the passage is in, never NoWorld
    std::string name;           // the world file the passage leads to, never empty
    std::string wayPoint;       // where in that world, empty: its start point
    };

  // server -> client, reliable: the client's player is now in world `world` of the server, named name: the client
  // loads that world and puts its character at wayPoint (empty: the start point), keeping its items and stats. What is
  // still under way for the world it leaves is dropped (MP-31).
  struct ChangeWorld {
    WorldId     world    = NoWorld; // never NoWorld
    std::string name;           // never empty
    std::string wayPoint;
    };

  // Movers (MP-32): the gates, lifts, drawbridges, ... placed with the world, moved by triggers. A mover is named by its
  // place among the movers of the world (World::movers), the same in every world loaded from the same world file.
  // what a mover is doing (MoveTrigger::State)
  enum class MoverMotion : uint8_t {
    Idle      = 0, // stands at frame
    Loop      = 1, // goes round and round
    Open      = 2, // goes towards target
    OpenTimed = 3, // stays open until it closes by itself
    Close     = 4, // goes back towards target
    SingleKey = 5, // goes to target, one keyframe of a mover moved key by key
    };
  constexpr uint32_t MaxMoverFrames = 1024;
  // the target of a mover that has none
  constexpr uint32_t NoMoverFrame   = uint32_t(-1);

  // server -> client, reliable: a mover of the server's world has started or stopped moving, or was switched on or off
  // (MP-32). The server owns the triggers of its world: its npcs and the characters of all players walk into them there
  // (a pressure plate, a trap), and its movers follow; the clients' worlds only play it back. Sent whenever a mover
  // starts, turns or stops, not for every keyframe it passes; to a newcomer right after Welcome for every mover changed
  // since the world was loaded.
  struct MoverState {
    enum Flag : uint8_t {
      Disabled = 1<<0, // switched off (a trigger's T_Disable): touching it does nothing
      AllFlags = (1<<1)-1,
      };
    WorldId     world  = NoWorld; // never NoWorld: mover ids are the ones of the world's file
    uint32_t    mover  = 0;
    MoverMotion motion = MoverMotion::Idle;
    uint8_t     flags  = 0;      // Flag
    uint32_t    frame  = 0;      // the keyframe it is at or has left last, < MaxMoverFrames
    uint32_t    target = NoMoverFrame; // the keyframe it goes to, < MaxMoverFrames, or NoMoverFrame
    uint32_t    time   = 0;      // ms since it left frame (OpenTimed: since it got open)

    bool operator == (const MoverState& o) const = default;
    };

  // server -> player, reliable: a spell has reached the player's character in the server's world (MP-33): a freeze,
  // sleep, whirlwind, ... The server's copy of the character runs no scripts, so the player's own world does what the
  // victim of the spell does there: it runs the character's perception of magic (PERC_ASSESSMAGIC) with attacker as
  // the caster, and the script puts the character into its magic state (ZS_MagicFreeze, ...). Sent as the spell
  // reaches the character, whether it is a projectile or a spell cast straight at it. The other players see the
  // state's animations with PlayerState (anims).
  struct MagicHit {
    uint32_t    attacker = 0;   // entity id of the caster, 0: none or unknown to the network
    uint32_t    target   = 0;   // entity id of the player's character, never 0
    int32_t     spell    = 0;   // spell id (C_ITEM::spell), >= 0

    bool operator == (const MagicHit& o) const = default;
    };

  // the attributes a player's world may change on another player's character (C_NPC.attribute indexes)
  enum class Attribute : uint8_t {
    HitPoints = 0, // ATR_HITPOINTS
    Mana      = 2, // ATR_MANA
    };

  // player -> server, reliable: the scripts of the player's world have changed the hit points or mana of another
  // player's character by value (MP-33): a heal cast on it, the life a drain spell gives back to its caster. The server
  // owns the stats of every character (MP-29): it changes them in its world and sends them on with PlayerStats. A
  // player's own character's changes go with PlayerStatChange instead.
  struct AttributeChange {
    uint32_t    playerId = 0;
    uint32_t    target   = 0;   // entity id of another player's character, never 0
    Attribute   attribute = Attribute::HitPoints;
    int32_t     value    = 0;   // never 0, |value| <= MaxAttributeChange
    };
  constexpr int32_t MaxAttributeChange = 1000000;

  // server -> client, reliable: an npc of the server's world has shot an arrow or bolt, or emitted a spell (MP-34). Its
  // animations come with NpcStates; the client fires the arrow or emits the spell again from its copy of the npc when
  // its playback of the npc's states reaches time (the server's clock, NpcStates::time): at target, where the client
  // has it, else along dx,dy,dz, like a player's shot (PlayerAttack). Only the server's arrow or spell deals damage
  // (Hit) and puts a player's character into a magic state (MagicHit). Sent to the clients whose players' characters
  // are near the npc (NetSession::NpcViewDistance).
  struct NpcAttack {
    WorldId     world    = NoWorld; // never NoWorld
    uint32_t    entityId = 0;   // the npc (SpawnEntity::entityId), never 0
    uint32_t    time     = 0;
    uint32_t    target   = 0;   // entity id of the character aimed at, 0: none
    AttackMove  move     = AttackMove::Shoot; // Shoot or Cast only
    float       dx = 0, dy = 0, dz = 0; // initial velocity of the arrow or spell projectile, 0,0,0: none
    uint32_t    spell    = 0;   // Cast: script symbol of the rune or scroll (never 0); Shoot: 0
    uint8_t     level    = 0;   // Cast: level the spell was charged to, 1..MaxSpellLevel; Shoot: 0

    bool operator == (const NpcAttack& o) const = default;
    };

  // most creatures one summon spell calls up
  constexpr uint8_t MaxSummonCount = 16;

  // player -> server, reliable: the scripts of the player's world have called up count creatures of instance next to
  // the player's character (Wld_SpawnNpcRange of a summon spell, MP-34). Clients create no npcs of their own: the server
  // spawns them next to its copy of the character, as summoned by that player (Npc::netOwner): they follow that
  // character instead of the server's hero, and the experience for their kills is that player's (MP-30).
  struct PlayerSummon {
    uint32_t    playerId = 0;
    uint32_t    entityId = 0;   // the summoner (PlayerSpawn::entityId), never 0
    WorldId     world    = NoWorld; // the world the character is in, never NoWorld
    uint32_t    instance = 0;   // script symbol of the creature (C_NPC), never 0
    uint8_t     count    = 0;   // 1..MaxSummonCount

    bool operator == (const PlayerSummon& o) const = default;
    };

  using Message = std::variant<Hello,Welcome,Reject,Chat,PlayerJoined,PlayerLeft,PlayerSpawn,PlayerState,WorldTime,
                               PlayerAttack,Hit,SpawnEntity,DespawnEntity,NpcStates,PlayerItem,ItemTaken,
                               PlayerInventory,MobState,PlayerMob,MobTaken,PlayerStats,PlayerStatChange,ScriptNotice,
                               WorldInfo,PlayerPortal,ChangeWorld,MoverState,MagicHit,AttributeChange,
                               NpcAttack,PlayerSummon,InventoryChange,LootTaken>;

  std::vector<uint8_t> encode(const Message& msg);
  // Returns nothing for truncated, oversized or unknown packets.
  // A Hello with a foreign version decodes to just its version (the rest of its layout is unknown).
  std::optional<Message> decode(const uint8_t* data, size_t size);

  // Server side: returns the Reject to send back, or nothing when the Hello is acceptable.
  std::optional<Reject> checkHello(const Hello& hello);
  // Human-readable text of a rejection, for the client to show to the player.
  std::string           describe(const Reject& reject, uint16_t clientVersion = Version);
  }
