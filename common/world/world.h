#pragma once

#include <Tempest/VertexBuffer>
#include <Tempest/IndexBuffer>
#include <Tempest/Matrix4x4>
#include <deque>
#include <map>
#include <optional>
#include <string>
#include <functional>

#include <zenkit/World.hh>

#include "graphics/worldview.h"
#include "graphics/lightgroup.h"
#include "graphics/meshobjects.h"
#include "game/gamescript.h"
#include "physics/dynamicworld.h"
#include "net/netinterpolator.h"
#include "net/networldsync.h"
#include "worldobjects.h"
#include "worldsound.h"
#include "waypoint.h"
#include "waymatrix.h"

class GameSession;
class Focus;
class WayMatrix;
class VisualFx;
class GlobalEffects;
class ParticleFx;
class Interactive;
class MoveTrigger;
class VersionInfo;
class GlobalFx;

class World final {
  public:
    World()=delete;
    World(const World&)=delete;
    World(GameSession& game, std::string_view file, bool startup, std::function<void(int)> loadProgress);
    ~World();

    void                 createPlayer(std::string_view cls);
    void                 insertPlayer(std::unique_ptr<Npc>&& npc, std::string_view waypoint);
    void                 setPlayer(Npc* npc);
    void                 postInit();
    std::string_view     name() const { return wname; }

    void                 load(Serialize& fin );
    void                 save(Serialize& fout);

    uint32_t             npcId(const Npc* ptr) const;
    Npc*                 npcById(uint32_t id);
    uint32_t             npcCount() const;

    uint32_t             mobsiId(const Interactive* ptr) const;
    Interactive*         mobsiById(uint32_t id);
    uint32_t             mobsiCount() const;

    // the movers (gates, lifts, ...) in the order the world file placed them, the same in every world loaded from it
    MoveTrigger*         moverById(uint32_t id);
    uint32_t             moverCount() const;

    uint32_t             itmId(const void* ptr) const;
    Item*                itmById(uint32_t id);

    const WayPoint*      findPoint(std::string_view name, bool inexact=true) const;
    const WayPoint*      findWayPoint(std::string_view name) const;
    const WayPoint*      findWayPoint(const Tempest::Vec3& pos) const;
    const WayPoint*      findWayPoint(const Tempest::Vec3& pos, const std::function<bool(const WayPoint&)>& f) const;
    const WayPoint*      findWayPoint(const Tempest::Vec3& pos, std::string_view name) const;

    const WayPoint*      findFreePoint(const Npc& pos,           std::string_view name) const;
    const WayPoint*      findFreePoint(const Tempest::Vec3& pos, std::string_view name) const;

    const WayPoint*      findNextFreePoint(const Npc& pos, std::string_view name) const;
    const WayPoint*      findNextWayPoint(const Npc &npc) const;
    const WayPoint*      findNextPoint(const WayPoint& pos) const;

    const WayPoint&      startPoint() const;
    const WayPoint&      deadPoint() const;

    void                 detectNpcNear(std::function<void(Npc&)> f);
    void                 detectNpc (const Tempest::Vec3& p, const float r, const std::function<void(Npc&)>& f);
    void                 detectItem(const Tempest::Vec3& p, const float r, const std::function<void(Item&)>& f);

    WayPath              wayTo(const Npc& pos,const WayPoint& end) const;

    WorldView*           view()     const { return wview.get();    }
    DynamicWorld*        physic()   const { return wdynamic.get(); }
    GlobalEffects*       globalFx() const { return globFx.get();   }

    GameScript&          script()   const;
    GameSession&         gameSession() const { return game; }
    auto                 version()  const -> const VersionInfo&;

    void                 assignRoomToGuild(std::string_view room, int32_t guildId);
    int32_t              guildOfRoom(const Tempest::Vec3& pos);
    int32_t              guildOfRoom(std::string_view portalName);

    void                 runEffect(Effect&& e);
    void                 stopEffect(const VisualFx& vfx);

    GlobalFx             addGlobalEffect(std::string_view what, uint64_t len, const std::string* argv, size_t argc);
    MeshObjects::Mesh    addView(std::string_view visual) const;
    MeshObjects::Mesh    addView(std::string_view visual, int32_t headTex, int32_t teetTex, int32_t bodyColor) const;
    MeshObjects::Mesh    addView(const zenkit::IItem& itm);
    MeshObjects::Mesh    addView(const ProtoMesh* visual);
    MeshObjects::Mesh    addAtachView (const ProtoMesh::Attach& visual, const int32_t version);
    MeshObjects::Mesh    addStaticView(const ProtoMesh* visual, bool staticDraw);
    MeshObjects::Mesh    addStaticView(std::string_view visual);
    MeshObjects::Mesh    addDecalView (const zenkit::VisualDecal& decal);
    LightGroup::Light    addLight(const zenkit::VLight& vob);
    LightGroup::Light    addLight(std::string_view preset);
    PfxEmitter           addPfxView(std::string_view visual);
    PfxEmitter           addPfxView(const ParticleFx* effect);
    PfxEmitter           addPfxView(const zenkit::VirtualObject& vob);

    void                 updateAnimation(uint64_t dt);
    void                 resetPositionToTA();

    auto                 takeHero() -> std::unique_ptr<Npc>;
    Npc*                 player() const { return npcPlayer; }

    // Characters of the other players of a multiplayer session; player() stays the local one.
    // Kept in sync with the session by NetWorldSync.
    // Naming: remote... are only the other players' characters; net... is whatever concerns the network session, such
    // as the session's player ids (netPlayer, netPlayerId, Npc::netOwner) or the queues NetWorldSync sends and takes.
    struct RemotePlayer final {
      uint32_t        playerId = 0;
      Npc*            npc      = nullptr;
      NetInterpolator motion;          // states received for npc, played back smoothly
      uint16_t        anim     = 0;    // AnimationSolver::Anim of the last state played back
      // items of the player's character as its player last sent them (MP-23), none yet; given to npc unless applied
      std::optional<std::vector<NetProtocol::InventoryItem>> inventory;
      bool            inventoryApplied = false;
      std::deque<NetProtocol::PlayerAttack> attacks; // received, waiting for the playback of motion to reach them
      std::deque<NetProtocol::PlayerItem>   items;   // likewise: items taken, dropped, used (MP-22)
      bool            unconscious = false; // the player's own character was unconscious in the last state played back
      std::vector<std::string> anims;      // animations of the player's character using a mob, as last played back (MP-24)
      };
    auto                 remotePlayers() const -> const std::vector<RemotePlayer>& { return remotePl; }
    auto                 remotePlayers()       -> std::vector<RemotePlayer>&       { return remotePl; }
    Npc*                 remotePlayer(uint32_t playerId) const;
    // Spawns the default player character (PC_HERO) as a NetProxy npc, or returns the existing one.
    Npc*                 addRemotePlayer(uint32_t playerId, std::string_view name, const Tempest::Vec3& pos, float rotation);
    void                 removeRemotePlayer(uint32_t playerId);
    // multiplayer host: the copies of the other players' characters are left out of the world before it is stored
    // away (a world left through a passage keeps no copies, MP-31)
    void                 removeRemotePlayers();
    bool                 isRemotePlayer(const Npc& npc) const;
    // Multiplayer: the session's id of the player whose character npc is (player() or another player's), 0 for npcs.
    uint32_t             netPlayerId(const Npc& npc) const;
    // Multiplayer: the character of player playerId in this world: player() or another player's (remotePlayer);
    // nullptr when it has none.
    Npc*                 netPlayer(uint32_t playerId) const;
    // The player character nearest to npc: player() or, in multiplayer, another player's character (MP-21).
    // With preferUp a player who is down is taken only when every player is down. nullptr: no player.
    Npc*                 nearestPlayer(const Npc& npc, bool preferUp) const;
    // Multiplayer client: spawns an npc of the host's world (NetProtocol::SpawnEntity) as a NetProxy npc, the
    // only way a client gets npcs: addNpc refuses there (MP-19). Returns nullptr for an unknown instance.
    Npc*                 addNetNpc(size_t npcInstance, const Tempest::Vec3& pos, float rotation);
    // multiplayer client: NetSession::entitiesVersion() the npcs and items of this world were last brought in line
    // with; uint64_t(-1) to have them checked again
    uint64_t             netNpcsVersion() const { return netNpcsVer; }
    void                 setNetNpcsVersion(uint64_t v) { netNpcsVer = v; }
    // multiplayer client: how the npcs of the host's world are played back (MP-20), by network id
    struct NetNpc final {
      const Npc*               npc = nullptr; // the npc the states are for: an id the host reuses names another one
      NetNpcInterpolator       motion;       // states received from the host, played back smoothly
      std::vector<std::string> anims;        // animations of the last state played back
      uint64_t                 lastSeen = 0; // local time the last state arrived
      bool                     unconscious = false; // unconscious in the last state played back
      std::deque<NetProtocol::NpcAttack> attacks; // shots and spells, waiting for the playback of motion (MP-34)
      };
    auto                 netNpcs() -> std::map<uint32_t,NetNpc>& { return netNpcMotion; }
    auto                 netEntities() -> NetEntityRegistry& { return wobj.netEntities(); }
    // Hits on characters with a network id (Npc::reportNetHit), for the multiplayer host to send
    // to the clients; kept until taken, at most MaxNetHits of them.
    static constexpr size_t MaxNetHits = 256;
    void                 addNetHit(const NetProtocol::Hit& hit);
    auto                 takeNetHits() -> std::vector<NetProtocol::Hit>;
    // Multiplayer host: what its scripts showed or played for the character of another player (MP-30), for
    // NetWorldSync to send to that player; kept until taken, at most MaxNetHits of them.
    void                 addNetNotice(uint32_t playerId, NetProtocol::ScriptNotice notice);
    auto                 takeNetNotices() -> std::vector<std::pair<uint32_t,NetProtocol::ScriptNotice>>;
    // Multiplayer host: what this world has changed in the inventory of another player's character (MP-43): items its
    // scripts have taken or given (delta below or above 0), or the hero has taken from the felled character (byHero),
    // for NetWorldSync to have the player do the same; ignored elsewhere and for npcs; at most MaxNetHits of them.
    struct NetItemChange final {
      uint32_t playerId = 0;
      uint32_t instance = 0;
      int64_t  delta    = 0;
      bool     byHero   = false;
      };
    void                 addNetItemChange(const Npc& npc, size_t instance, int64_t delta, bool byHero = false);
    auto                 takeNetItemChanges() -> std::vector<NetItemChange>;
    // Multiplayer host: spells that have reached the character of another player (Npc::reportNetMagic, MP-33), for
    // NetWorldSync to send to that player; kept until taken, at most MaxNetHits of them.
    void                 addNetMagic(const NetProtocol::MagicHit& m);
    auto                 takeNetMagic() -> std::vector<NetProtocol::MagicHit>;
    // Multiplayer client: what the scripts of this world did to the hit points or mana of another player's character
    // (MP-33), for NetWorldSync to send to the host; kept until taken, at most MaxNetHits of them.
    void                 addNetAttributeChange(const NetProtocol::AttributeChange& c);
    auto                 takeNetAttributeChanges() -> std::vector<NetProtocol::AttributeChange>;
    // Multiplayer client: creatures the scripts of this world have summoned next to the local hero (MP-34), for
    // NetWorldSync to have the host spawn them; kept until taken, at most MaxNetHits of them. entityId, world and
    // playerId are filled in by the sender.
    void                 addNetSummon(const NetProtocol::PlayerSummon& s);
    auto                 takeNetSummons() -> std::vector<NetProtocol::PlayerSummon>;
    // Multiplayer client: what putting items on and taking them off has changed in the stats of the local hero since
    // the last call (Inventory::setSlot). The host's copy of the hero equips the same items and gets the same change
    // on its own (MP-23), so NetWorldSync leaves it out of what the hero's world reports (MP-29).
    void                 addNetStatShift(const NetProtocol::Stats& before, const NetProtocol::Stats& after);
    auto                 takeNetStatShift() -> NetProtocol::Stats;
    Npc*                 findNpcByInstance(size_t instance, size_t n = 0);
    Item*                findItemByInstance(size_t instance, size_t n = 0);
    std::string_view     roomAt(const Tempest::Vec3& arr);

    void                 scaleTime(uint64_t& dt);
    void                 tick(uint64_t dt);
    uint64_t             tickCount() const;
    void                 setDayTime(int32_t h,int32_t min);
    // multiplayer client: takes the host's clock over (see NetWorldSync)
    void                 setTime(gtime t);
    gtime                time() const;

    Focus                validateFocus(const Focus& def);
    Focus                findFocus(const Npc& pl, const Focus &def);
    Focus                findFocus(const Focus& def);
    bool                 testFocusNpc(Npc *def);

    void                 triggerOnStart(bool firstTime);
    void                 triggerEvent(const TriggerEvent& e);
    // The local hero walks into a passage to another world. In multiplayer the host decides who goes (MP-31): the
    // passage is kept for NetWorldSync (takeNetPortal) and the world is not changed here.
    void                 triggerChangeWorld(std::string_view world, std::string_view wayPoint);
    // multiplayer: the passage the local hero has walked into since the last call, nothing when none
    struct NetPortal final {
      std::string world, wayPoint;
      };
    auto                 takeNetPortal() -> std::optional<NetPortal>;
    // multiplayer: the game goes to wayPoint of world (the host's decision, MP-31), as a passage would in singleplayer
    void                 netChangeWorld(std::string_view world, std::string_view wayPoint);
    void                 execTriggerEvent(const TriggerEvent& e);
    void                 enableDefTrigger(AbstractTrigger& t);
    void                 enableTicks (AbstractTrigger& t);
    void                 disableTicks(AbstractTrigger& t);
    void                 setCurrentCs(CsCamera* cs);
    CsCamera*            currentCs() const;
    bool                 isCutsceneLock() const;
    void                 enableCollizionZone (CollisionZone& z);
    void                 disableCollizionZone(CollisionZone& z);

    Interactive*         availableMob(const Npc &pl, std::string_view name);
    Interactive*         findInteractive(const Npc& pl);
    void                 setMobRoutine(gtime time, std::string_view scheme, int32_t state);

    void                 marchInteractives(DbgPainter& p) const;
    void                 marchPoints      (DbgPainter& p) const;
    void                 marchCsCameras   (DbgPainter& p) const;
    void                 drawVobBoxNpcNear(DbgPainter& p) const;

    AiOuputPipe*         openDlgOuput(Npc &player, Npc &npc);
    void                 aiOutputSound(Npc &player, std::string_view msg);
    bool                 isInDialog() const;

    bool                 isTargeted (Npc& npc);
    // A multiplayer client creates no npcs of its own, the host spawns them (addNetNpc): these return nullptr there
    Npc*                 addNpc     (std::string_view name, std::string_view     at);
    Npc*                 addNpc     (size_t npcInstance,    std::string_view     at);
    Npc*                 addNpc     (size_t npcInstance,    const Tempest::Vec3& at);
    void                 removeNpc  (Npc& npc);

    Item*                addItem    (size_t itemInstance,   std::string_view     at);
    Item*                addItem    (const zenkit::VItem& vob);
    Item*                addItem    (size_t itemInstance, const Tempest::Vec3&      pos);
    Item*                addItemDyn (size_t itemInstance, const Tempest::Matrix4x4& pos, size_t owner);
    // On a multiplayer client the four above add nothing and return nullptr: the host has the items on the
    // ground, the client only the ones it spawns (addNetItem, MP-22).

    // npc drops count of an item from its inventory (taking it out is up to the caller); animated: it plays the drop
    // animation. In multiplayer, what the local hero drops is sent (takeNetItemEvents); only the host puts it down:
    // returns nullptr on a client and for the characters of other players.
    Item*                dropItem   (Npc& from, size_t itemInstance, size_t count, const Tempest::Matrix4x4& pos, bool animated);
    // Multiplayer client: spawns an item on the ground of the host's world (NetProtocol::SpawnEntity); dynamic: a
    // dropped one, which falls. Returns nullptr for an unknown instance.
    Item*                addNetItem (size_t itemInstance, const Tempest::Matrix4x4& pos, size_t count, bool dynamic,
                                     size_t owner = size_t(-1));
    // Multiplayer client: the local hero takes item from the ground. Only the host can give it, so the item is held
    // aside until the host answers (takeNetTake) and the request is sent (takeNetItemEvents). nullptr: not an item
    // of the host's world.
    Item*                netTakeItem(Item& item);
    // multiplayer client: the item the local hero is taking with network id itemId, gone from the ones held aside
    auto                 takeNetTake(uint32_t itemId) -> std::unique_ptr<Item>;
    bool                 isNetTake(uint32_t itemId) const { return netTakes.count(itemId)>0; }
    void                 clearNetTakes();
    // Multiplayer: what the local hero has done with items (taken, dropped, used), for NetWorldSync to send;
    // kept until taken, at most MaxNetHits of them. entityId and playerId are filled in by the sender.
    void                 addNetItemEvent(const NetProtocol::PlayerItem& e);
    auto                 takeNetItemEvents() -> std::vector<NetProtocol::PlayerItem>;
    // Multiplayer client: what the local hero has taken out of containers and put into them (MP-24), for NetWorldSync
    // to send; kept until taken, at most MaxNetHits of them. entityId and playerId are filled in by the sender.
    void                 addNetMobEvent(const NetProtocol::PlayerMob& e);
    auto                 takeNetMobEvents() -> std::vector<NetProtocol::PlayerMob>;
    // Multiplayer: the mobs of this world as NetWorldSync last saw them, one per mob (World::mobsiById) once filled
    struct NetMob final {
      int32_t                           state    = NetProtocol::NoMobState;
      uint8_t                           flags    = 0;  // NetProtocol::MobState::Flag
      uint32_t                          triggers = 0;  // Interactive::useTriggerCount
      std::vector<NetProtocol::MobItem> items;         // containers
      uint32_t                          by       = 0;  // host: the player whose character changed it last, until sent
      };
    auto                 netMobs() -> std::vector<NetMob>& { return netMobCache; }
    // multiplayer client: the host's changes of the mobs the local hero was using when they came, by mob; applied once
    // it lets go of them
    auto                 netMobsDeferred() -> std::map<uint32_t,NetProtocol::MobState>& { return netMobWait; }
    // Multiplayer: the movers of this world as NetWorldSync last saw them, one per mover (World::moverById) once filled
    // (MP-32)
    auto                 netMovers() -> std::vector<NetProtocol::MoverState>& { return netMoverCache; }
    // Multiplayer: what NetWorldSync keeps of this world from frame to frame (MP-38)
    auto                 netSync() -> NetWorldSync::State&;
    size_t               itemCount() const;
    auto                 takeItem   (Item& it) -> std::unique_ptr<Item>;
    void                 removeItem (Item& it);
    size_t               hasItems(std::string_view tag, size_t itemCls);

    Bullet&              shootBullet(const Item &itmId, const Npc& npc, const Npc* target, const Interactive* inter);
    Bullet&              shootSpell(const Item &itm, const Npc &npc, const Npc *target);

    void                 sendPassivePerc  (Npc& self, Npc& other, int32_t perc);
    void                 sendPassivePerc  (Npc& self, Npc& other, Npc& victim, int32_t perc);
    void                 sendPassivePerc  (Npc& self, Npc& other, Item& item, int32_t perc);
    void                 sendPassivePerc  (Npc& self, Npc& other, Npc& victim, Item& item, int32_t perc);

    void                 sendImmediatePerc(Npc& self, Npc& other, Npc& victim, int32_t perc);
    void                 sendImmediatePerc(Npc& self, Npc& other, Npc& victim, Item& item, int32_t perc);

    bool                 isInSfxRange(const Tempest::Vec3& pos) const;
    bool                 canSeeSoundSource(const Tempest::Vec3& pos) const;
    bool                 isInPfxRange(const Tempest::Vec3& pos) const;

    void                 addDlgSound(const Tempest::Sound& snd, const Tempest::Vec3& pos, float range);

    void                 addWeaponHitEffect(Npc& src, const Bullet* srcArrow, Npc& reciver);
    void                 addWeaponBlkEffect(ItemMaterial src, ItemMaterial reciver, const Tempest::Matrix4x4& pos);
    void                 addLandHitEffect  (ItemMaterial src, zenkit::MaterialGroup reciver, const Tempest::Matrix4x4& pos,
                                            float volumeMul = 1.f);

    void                 addTrigger    (AbstractTrigger* trigger);
    void                 addMover      (MoveTrigger* mover);
    void                 addInteractive(Interactive* inter);
    void                 addStartPoint (const Tempest::Vec3& pos, const Tempest::Vec3& dir, std::string_view name);
    void                 addFreePoint  (const Tempest::Vec3& pos, const Tempest::Vec3& dir, std::string_view name);
    void                 addSound      (const zenkit::VirtualObject& vob);
    void                 addSound      (WorldSound::SoundType type, std::string_view s, const Tempest::Vec3& pos, float range, bool freeSlot,
                                        float volumeMul = 1.f);
    Sound                addSound      (WorldSound::SoundType type, const Tempest::Sound& s, const Tempest::Vec3& pos, float range, bool freeSlot,
                                        std::string_view slot, float volumeMul, bool loop);
    Sound                addSoundHandle(WorldSound::SoundType type, std::string_view s, const Tempest::Vec3& pos, float range, bool freeSlot,
                                        float volumeMul = 1.f);

    void                 invalidateVobIndex();

  private:
    const zenkit::IFocus& searchPolicy(const Npc& pl, TargetCollect& collAlgo, TargetType& collType, WorldObjects::SearchFlg& opt) const;
    std::string                           wname;
    GameSession&                          game;

    std::unique_ptr<WayMatrix>            wmatrix;

    struct BspSector final {
      int32_t guild=GIL_NONE;
      };

    struct {
      std::vector<zenkit::BspNode>        nodes;
      std::vector<zenkit::BspSector>      sectors;
      std::vector<std::uint64_t>          leaf_node_indices;
      std::vector<BspSector>              sectorsData;
      } bsp;

    Npc*                                  npcPlayer=nullptr;
    std::vector<RemotePlayer>             remotePl;
    std::vector<NetProtocol::Hit>         netHits;
    std::vector<std::pair<uint32_t,NetProtocol::ScriptNotice>> netNotices;
    std::vector<NetProtocol::MagicHit>    netMagic;
    std::vector<NetItemChange>            netItemChanges;
    std::vector<NetProtocol::AttributeChange> netAttributeChanges;
    std::vector<NetProtocol::PlayerSummon> netSummons;
    NetProtocol::Stats                    netStatShift;
    std::vector<NetProtocol::PlayerItem>  netItemEvents;
    std::vector<NetProtocol::PlayerMob>   netMobEvents;
    std::vector<NetMob>                   netMobCache;
    std::map<uint32_t,NetProtocol::MobState> netMobWait;
    std::vector<NetProtocol::MoverState>  netMoverCache;
    uint64_t                              netNpcsVer = uint64_t(-1);
    std::map<uint32_t,NetNpc>             netNpcMotion;
    std::unique_ptr<NetWorldSync::State>  netSyncState;
    std::optional<NetPortal>              netPortal;

    std::unique_ptr<DynamicWorld>         wdynamic;
    std::unique_ptr<WorldView>            wview;
    std::unique_ptr<GlobalEffects>        globFx;
    WorldSound                            wsound;
    WorldObjects                          wobj;
    std::unique_ptr<Npc>                  lvlInspector;
    // multiplayer client: items the local hero is taking, by network id, until the host answers
    std::map<uint32_t,std::unique_ptr<Item>> netTakes;

    auto         roomAt(const zenkit::BspNode &node) -> std::string_view;
    auto         portalAt(std::string_view tag) -> BspSector*;

    void         initScripts(bool firstTime);

    void         addHitEffect(std::string_view src, std::string_view reciver, std::string_view scheme,
                              const Tempest::Matrix4x4& pos, float volumeMul = 1.f);
    };
