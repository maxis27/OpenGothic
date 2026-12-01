#pragma once

#include <Tempest/Event>

#include <deque>
#include <string>
#include <vector>

#include "marvin.h"
#include "mcpserver.h"

class MainWindow;
class GthFont;
class Npc;
class Item;
class Interactive;
class WayPoint;

// Game-facing MCP tools. Enabled with the `-mcp [port]` command line option.
class McpGameTools final {
  public:
    McpGameTools(MainWindow& owner, uint16_t port);
    ~McpGameTools();

    // Runs queued tool calls; MainWindow calls it once per frame, on the main thread.
    void tick();
    // Called after a frame was submitted, before present; takes pending screenshots.
    void onFrameSubmitted();

  private:
    struct Key {
      Tempest::Event::KeyType     key    = Tempest::Event::K_NoKey;
      Tempest::Event::MouseButton button = Tempest::Event::ButtonNone;
      };

    void setupTools();
    void captureFrame(uint32_t sw, uint32_t sh);

    void gameStatus  (McpServer::Call& c);
    void getPlayer   (McpServer::Call& c);
    void listNpcs    (McpServer::Call& c);
    void getInventory(McpServer::Call& c);
    void screenshot  (McpServer::Call& c);
    void console     (McpServer::Call& c);
    void pressKeys   (McpServer::Call& c);
    void turn        (McpServer::Call& c);
    void newGame     (McpServer::Call& c);
    void loadGame    (McpServer::Call& c);
    void saveGame    (McpServer::Call& c);
    void pause       (McpServer::Call& c);
    void wait        (McpServer::Call& c);
    void mouseMove   (McpServer::Call& c);
    void lowerTools  (McpServer::Call& c);
    void findWaypoints(McpServer::Call& c);
    void pathTo      (McpServer::Call& c);
    void walkTo      (McpServer::Call& c);
    void listItems   (McpServer::Call& c);
    void takeItem    (McpServer::Call& c);
    void useItem     (McpServer::Call& c);
    void lootNpc     (McpServer::Call& c);
    void dialog      (McpServer::Call& c);
    void listMobs    (McpServer::Call& c);
    void useMob      (McpServer::Call& c);
    void takeFromMob (McpServer::Call& c);

    bool parseKey(std::string_view name, Key& k) const;
    static std::string keyName(const Key& k);
    void keyEvent(const Key& k, bool down);
    Npc* npcArg  (McpServer::Call& c, std::string_view name);
    Item* itemArg(McpServer::Call& c);
    Interactive* mobArg(McpServer::Call& c);
    auto targetWaypoint(McpServer::Call& c, std::string& err) -> const WayPoint*;

    // tool sets below inspect know only what the player can see
    bool sightOnly() const { return server.tier()<McpServer::Tier::Inspect; }
    // waypoint names, coordinates and routes: a map of the area in the inventory, or a set from inspect up
    bool knowsMap() const;
    void needMap(std::string_view what) const;

    void onMarvinPrint(std::string_view s);
    void onPrint      (std::string_view s);
    void onPrintScreen(std::string_view s, int x, int y, int time, const GthFont& font);
    void onStartLoading();
    void updatePause();

    MainWindow&              owner;
    McpServer                server;
    Marvin                   marvin;
    std::string              marvinOut;
    std::deque<std::string>  messages;
    uint64_t                 messageSeq = 0;
    // messages still on screen, for -mcp-tools input; pos is the screen slot of a PrintScreen (-1: Print)
    struct Shown {
      std::string text;
      uint64_t    until = 0;
      int         x = -1, y = -1;
      };
    std::deque<Shown>        shown;

    McpServer::Call*         shotCall   = nullptr;
    bool                     shotDone   = false;
    uint32_t                 shotWidth  = 0;
    bool                     shotPng    = false;

    bool                     holdPause  = false;
    bool                     mcpPaused  = false;
  };
