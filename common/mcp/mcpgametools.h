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
    void wait        (McpServer::Call& c);
    void readLog     (McpServer::Call& c);

    bool parseKey(std::string_view name, Key& k) const;
    void keyEvent(const Key& k, bool down);
    Npc* npcArg  (McpServer::Call& c, std::string_view name);

    void onMarvinPrint(std::string_view s);
    void onPrint      (std::string_view s);
    void onPrintScreen(std::string_view s, int x, int y, int time, const GthFont& font);
    void onStartLoading();

    MainWindow&              owner;
    McpServer                server;
    Marvin                   marvin;
    std::string              marvinOut;
    std::deque<std::string>  messages;

    McpServer::Call*         shotCall   = nullptr;
    bool                     shotDone   = false;
    uint32_t                 shotWidth  = 0;
    bool                     shotPng    = false;
  };
