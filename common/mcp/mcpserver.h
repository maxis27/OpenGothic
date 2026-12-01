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
#include <string>
#include <string_view>
#include <thread>
#include <vector>

// Model Context Protocol server (Streamable HTTP transport, JSON responses only).
// Listens on 127.0.0.1 only. The network thread parses requests; tool calls run on the main thread in poll().
class McpServer final {
  public:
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
        bool                 finished = false; // guarded by McpServer::sync

      friend class McpServer;
      };

    // What a tool lets the client do. -mcp-tools picks the highest tier that is offered:
    // Input - what a human player has (screen, keys, mouse); Inspect - game rules kept, but with full knowledge
    // (radar, map) and player actions done for the client (walk, take, talk);
    // All - adds what is beyond a player's means (console, Marvin mode) and engine internals (read_log).
    enum class Tier : uint8_t {
      Input,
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

    struct ToolStats {
      std::string name;
      uint32_t    calls  = 0;
      uint32_t    errors = 0;
      uint64_t    timeMs = 0;
      };

    explicit McpServer(uint16_t port);
    ~McpServer();

    void addTool(Tool t);
    // before start(): tools above this tier are left out of tools/list and refused
    void setMaxTier(Tier t) { maxTier = t; }
    Tier tier() const { return maxTier; }
    // before start(): append every finished call to this JSON Lines file
    void setCallLog(std::string path) { callLogPath = std::move(path); }
    bool start();
    void poll();

    uint16_t port() const { return listenPort; }
    // main thread: a tool call is running over several frames
    bool     hasPending() const { return !active.empty(); }

    // main thread: calls finished since the game started, in order of first use
    auto callStats() const -> const std::vector<ToolStats>& { return stats; }

    static auto tierName(Tier t) -> const char*;

    static void pushLog(std::string_view line);
    static auto logTail(size_t count, std::string_view filter) -> std::vector<std::string>;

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
    bool        isOffered(const Tool& t) const { return t.tier<=maxTier; }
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
    Tier                               maxTier = Tier::All;
    std::string                        callLogPath;
    FILE*                              callLog = nullptr;
    std::vector<ToolStats>             stats;
    std::vector<Connection>            connections;

    std::mutex                         sync;
    std::condition_variable            cv;
    std::deque<std::shared_ptr<Call>>  queue;
    std::vector<std::shared_ptr<Call>> active;
  };
