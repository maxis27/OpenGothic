#pragma once

// rapidjson's iterators derive from std::iterator, deprecated since C++17
#if defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wdeprecated-declarations"
#endif
// rapidjson's GenericStringRef::operator= assigns a const member; GCC 15 rejects it even unused
#if defined(__GNUC__) && !defined(__clang__) && __GNUC__>=15
#pragma GCC diagnostic ignored "-Wtemplate-body"
#endif
#include <rapidjson/document.h>
#if defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

// Model Context Protocol server (Streamable HTTP transport, JSON responses only).
// Listens on 127.0.0.1 only. The network thread parses requests; tool calls run on the main thread in poll().
class McpServer final {
  public:
    // thrown by a tool to refuse the call with this message (reported as a tool error)
    struct Refusal : std::runtime_error {
      using std::runtime_error::runtime_error;
      };

    class Call {
      public:
        auto  arg (std::string_view name) const -> const rapidjson::Value*;
        auto  str (std::string_view name, std::string_view def = "") const -> std::string_view;
        auto  num (std::string_view name, double def) const -> double;
        bool  flag(std::string_view name, bool def) const;

        void  text (std::string_view s);
        void  image(const std::vector<uint8_t>& data, std::string_view mimeType);
        void  error(std::string_view s);

        // Set by a tool that needs more frames; called once per frame until it returns true.
        std::function<bool(Call&)> pending;
        uint64_t                   startTime = 0;

      private:
        struct Content {
          bool        isImage = false;
          std::string data;
          std::string mimeType;
          };

        std::string          tool;
        rapidjson::Document  args;
        std::vector<Content> content;
        bool                 isError  = false;
        bool                 done     = false; // main thread
        bool                 running  = false; // main thread: inside run() or pending(); a modal game loop there polls again
        bool                 detached = false; // main thread: answered early (modal game loop); later output is dropped
        bool                 finished = false; // guarded by McpServer::sync

      friend class McpServer;
      };

    // What a tool lets the client do. -mcp-tools picks the highest tier that is offered (input < assist < inspect < all):
    // Input   - what a human player has: the screen, keyboard and mouse;
    // Assist  - player actions done for the client (walk, take, talk), knowing only what the player can see;
    // Inspect - game rules kept, but with full knowledge (NPCs through walls, coordinates, waypoint map, game state);
    // All     - adds what the game itself offers beyond normal play: the console and Marvin mode.
    enum class Tier : uint8_t {
      Input,
      Assist,
      Inspect,
      All,
      };

    struct Tool {
      std::string                name;
      std::string                description;
      std::string                inputSchema; // JSON object
      Tier                       tier = Tier::Inspect;
      std::function<void(Call&)> run;
      };

    explicit McpServer(uint16_t port);
    ~McpServer();

    void addTool(Tool t);
    // before start(): tools above this tier are left out of tools/list and refused
    // the tier can be lowered while running (lower_tools), never raised
    void setMaxTier(Tier t) { maxTier.store(t); }
    Tier tier() const { return maxTier.load(); }
    // before start(): append every finished call to this JSON Lines file
    void setCallLog(std::string path) { callLogPath = std::move(path); }
    bool start();
    void poll();

    uint16_t port() const { return listenPort; }
    // main thread: a tool call is running over several frames
    bool     hasPending() const { return !active.empty(); }

    static auto tierName(Tier t) -> const char*;


  private:
    struct Request {
      std::string method;
      std::string path;
      std::string origin;
      std::string body;
      };

    void        threadFunc();
    void        serveConnection(intptr_t sock);
    bool        readRequest(intptr_t sock, Request& req);
    void        sendResponse(intptr_t sock, int code, std::string_view status, std::string_view body);
    std::string handleRpc(const rapidjson::Value& msg);
    void        callTool(const std::string& name, const rapidjson::Value* args, rapidjson::Value& result, rapidjson::Document::AllocatorType& a);
    std::string toolsListJson() const;
    bool        isOffered(const Tool& t) const { return t.tier<=maxTier.load(); }
    void        finishCall(const Call& c, uint64_t now);

    struct Connection {
      std::thread                       thread;
      std::shared_ptr<std::atomic_bool> done;
      };

    uint16_t                           listenPort = 0;
    intptr_t                           listenSock = -1;
    std::thread                        thread;
    std::atomic_bool                   stop{false};

    std::vector<Tool>                  tools;
    std::atomic<Tier>                  maxTier{Tier::All};
    int                                pollDepth = 0; // main thread
    std::string                        callLogPath;
    FILE*                              callLog = nullptr;
    std::vector<Connection>            connections;

    std::mutex                         sync;
    std::condition_variable            cv;
    std::deque<std::shared_ptr<Call>>  queue;
    std::vector<std::shared_ptr<Call>> active;
  };
