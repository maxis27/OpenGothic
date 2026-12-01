#include "mcpserver.h"

#if defined(_WIN32)
#include <winsock2.h>
#include <ws2tcpip.h>
using Sock    = SOCKET;
using SendLen = int;
static void closeSock(intptr_t s) { closesocket(SOCKET(s)); }
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
using Sock    = int;
using SendLen = size_t;
static void closeSock(intptr_t s) { ::close(int(s)); }
#endif

#include <Tempest/Application>
#include <Tempest/Log>

#include <rapidjson/stringbuffer.h>
#include <rapidjson/writer.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstring>
#include <ctime>


using namespace Tempest;

static constexpr size_t MaxHeaderSize = 64*1024;
static constexpr size_t MaxBodySize   = 4*1024*1024;

static std::string toJson(const rapidjson::Value& v) {
  rapidjson::StringBuffer                    buf;
  rapidjson::Writer<rapidjson::StringBuffer> wr(buf);
  v.Accept(wr);
  return std::string(buf.GetString(), buf.GetSize());
  }

static rapidjson::Value jsonStr(std::string_view s, rapidjson::Document::AllocatorType& a) {
  rapidjson::Value v;
  v.SetString(s.data(), rapidjson::SizeType(s.size()), a);
  return v;
  }

static constexpr size_t MaxLoggedText = 2000;

static std::string localTime() {
  const std::time_t t = std::time(nullptr);
  std::tm tm = {};
#if defined(_WIN32)
  localtime_s(&tm, &t);
#else
  localtime_r(&t, &tm);
#endif
  char buf[32] = {};
  std::strftime(buf, sizeof(buf), "%Y-%m-%dT%H:%M:%S", &tm);
  return buf;
  }

// cut at a UTF-8 character boundary
static std::string_view clipUtf8(std::string_view s, size_t max) {
  if(s.size()<=max)
    return s;
  while(max>0 && (uint8_t(s[max])&0xC0)==0x80)
    --max;
  return s.substr(0, max);
  }

static std::string base64(const std::vector<uint8_t>& data) {
  static const char tbl[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::string ret;
  ret.reserve((data.size()+2)/3*4);
  for(size_t i=0; i<data.size(); i+=3) {
    const uint32_t b0 = data[i];
    const uint32_t b1 = i+1<data.size() ? data[i+1] : 0;
    const uint32_t b2 = i+2<data.size() ? data[i+2] : 0;
    const uint32_t v  = (b0<<16) | (b1<<8) | b2;
    ret.push_back(tbl[(v>>18)&63]);
    ret.push_back(tbl[(v>>12)&63]);
    ret.push_back(i+1<data.size() ? tbl[(v>>6)&63] : '=');
    ret.push_back(i+2<data.size() ? tbl[v&63]      : '=');
    }
  return ret;
  }

static bool iequals(std::string_view a, std::string_view b) {
  if(a.size()!=b.size())
    return false;
  for(size_t i=0; i<a.size(); ++i)
    if(std::tolower(uint8_t(a[i]))!=std::tolower(uint8_t(b[i])))
      return false;
  return true;
  }

// Browsers send Origin; a page from another site must not drive the game (DNS rebinding).
static bool isLocalOrigin(std::string_view origin) {
  if(origin.empty())
    return true;
  for(auto host:{"http://localhost", "http://127.0.0.1", "http://[::1]"}) {
    const std::string_view h = host;
    if(origin.substr(0, h.size())==h && (origin.size()==h.size() || origin[h.size()]==':' || origin[h.size()]=='/'))
      return true;
    }
  return false;
  }


auto McpServer::Call::arg(std::string_view name) const -> const rapidjson::Value* {
  if(!args.IsObject())
    return nullptr;
  auto it = args.FindMember(rapidjson::StringRef(name.data(), rapidjson::SizeType(name.size())));
  if(it==args.MemberEnd() || it->value.IsNull())
    return nullptr;
  return &it->value;
  }

auto McpServer::Call::str(std::string_view name, std::string_view def) const -> std::string_view {
  auto v = arg(name);
  if(v==nullptr || !v->IsString())
    return def;
  return std::string_view(v->GetString(), v->GetStringLength());
  }

auto McpServer::Call::num(std::string_view name, double def) const -> double {
  auto v = arg(name);
  if(v==nullptr || !v->IsNumber())
    return def;
  return v->GetDouble();
  }

bool McpServer::Call::flag(std::string_view name, bool def) const {
  auto v = arg(name);
  if(v==nullptr || !v->IsBool())
    return def;
  return v->GetBool();
  }

void McpServer::Call::text(std::string_view s) {
  if(detached)
    return;
  Content c;
  c.data = std::string(s);
  content.push_back(std::move(c));
  }

void McpServer::Call::image(const std::vector<uint8_t>& data, std::string_view mimeType) {
  if(detached)
    return;
  Content c;
  c.isImage  = true;
  c.data     = base64(data);
  c.mimeType = std::string(mimeType);
  content.push_back(std::move(c));
  }

void McpServer::Call::error(std::string_view s) {
  if(detached)
    return;
  isError = true;
  text(s);
  }


McpServer::McpServer(uint16_t port)
  :listenPort(port) {
  }

McpServer::~McpServer() {
  stop.store(true);
  cv.notify_all();
  if(thread.joinable())
    thread.join();
  if(listenSock!=-1)
    closeSock(listenSock);
#if defined(_WIN32)
  WSACleanup();
#endif
  if(callLog!=nullptr)
    std::fclose(callLog);
  }

void McpServer::addTool(Tool t) {
  tools.emplace_back(std::move(t));
  }

auto McpServer::tierName(Tier t) -> const char* {
  switch(t) {
    case Tier::Input:   return "input";
    case Tier::Assist:  return "assist";
    case Tier::Inspect: return "inspect";
    case Tier::All:     return "all";
    }
  return "all";
  }

bool McpServer::start() {
  if(!callLogPath.empty() && callLog==nullptr) {
    callLog = std::fopen(callLogPath.c_str(), "ab");
    if(callLog==nullptr) {
      Log::e("MCP: unable to open call log \"", callLogPath, "\"");
      } else {
      rapidjson::Document d;
      d.SetObject();
      auto& a = d.GetAllocator();
      d.AddMember("time",    jsonStr(localTime(), a), a);
      d.AddMember("event",   "start", a);
      d.AddMember("tools",   rapidjson::StringRef(tierName(tier())), a);
      d.AddMember("port",    int(listenPort), a);
      const auto line = toJson(d) + "\n";
      std::fwrite(line.data(), 1, line.size(), callLog);
      std::fflush(callLog);
      }
    }
#if defined(_WIN32)
  WSADATA wsa = {};
  if(WSAStartup(MAKEWORD(2,2), &wsa)!=0) {
    Log::e("MCP: WSAStartup failed");
    return false;
    }
  const auto s = intptr_t(::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP));
  if(SOCKET(s)==INVALID_SOCKET) {
#else
  const auto s = intptr_t(::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP));
  if(s<0) {
#endif
    Log::e("MCP: unable to create socket");
    return false;
    }

  int reuse = 1;
  ::setsockopt(Sock(s), SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&reuse), sizeof(reuse));

  sockaddr_in addr = {};
  addr.sin_family      = AF_INET;
  addr.sin_port        = htons(listenPort);
  addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  if(::bind(Sock(s), reinterpret_cast<const sockaddr*>(&addr), sizeof(addr))!=0 ||
     ::listen(Sock(s), 8)!=0) {
    Log::e("MCP: unable to listen on 127.0.0.1:", int(listenPort));
    closeSock(s);
    return false;
    }

  listenSock = s;
  thread     = std::thread(&McpServer::threadFunc, this);
  Log::i("MCP: server listening on http://127.0.0.1:", int(listenPort), "/mcp");
  return true;
  }

void McpServer::poll() {
  {
    std::lock_guard<std::mutex> guard(sync);
    while(!queue.empty()) {
      active.push_back(std::move(queue.front()));
      queue.pop_front();
      }
  }

  if(active.empty())
    return;

  struct Depth {
    int& d;
    explicit Depth(int& d):d(d) { ++d; }
    ~Depth() { --d; }
    } depth{pollDepth};

  if(pollDepth>1) {
    // polled from inside a running call: the game entered a modal loop (a dialog waiting for input).
    // Answer the running calls now, so the client can send the input the dialog waits for.
    bool notify = false;
    for(auto& c:active) {
      if(!c->running || c->detached)
        continue;
      c->text("the game opened a modal window during this call (e.g. the save name dialog) and waits for input; "
              "the call goes on in the background");
      finishCall(*c, Application::tickCount());
      c->detached = true;
      std::lock_guard<std::mutex> guard(sync);
      c->finished = true;
      notify      = true;
      }
    if(notify)
      cv.notify_all();
    }

  // a tool can enter a modal game loop (e.g. Return on a save slot opens the save-name dialog),
  // which renders and so polls again from inside the call: iterate over a copy, because the
  // nested poll may finish and erase calls, and skip calls that are still running further up
  const auto     calls = active;
  const uint64_t now   = Application::tickCount();
  for(auto& c:calls) {
    if(c->running || c->done)
      continue;
    struct Running {
      Call& c;
      explicit Running(Call& c):c(c) { c.running = true; }
      ~Running() { c.running = false; }
      } running{*c};
    if(c->startTime==0) {
      c->startTime = now;
      auto t = std::find_if(tools.begin(), tools.end(), [&](const Tool& t){ return t.name==c->tool; });
      try {
        if(t==tools.end())
          c->error("unknown tool: " + c->tool);
        else if(!isOffered(*t))
          c->error("tool " + c->tool + " is not available with the tool set " + tierName(tier()) +
                   " (input < assist < inspect < all; see -mcp-tools and lower_tools)");
        else
          t->run(*c);
        }
      catch(const Refusal& e) {
        c->pending = nullptr;
        c->error(e.what());
        }
      catch(const std::exception& e) {
        c->pending = nullptr;
        c->error(std::string("tool failed: ") + e.what());
        }
      if(c->pending==nullptr) {
        c->done = true;
        if(!c->detached)
          finishCall(*c, now);
        }
      continue;
      }
    if(c->pending!=nullptr && c->pending(*c)) {
      c->pending = nullptr;
      c->done    = true;
      if(!c->detached)
        finishCall(*c, now);
      }
    }

  std::lock_guard<std::mutex> guard(sync);
  bool notify = false;
  for(size_t i=0; i<active.size();) {
    if(active[i]->done) {
      active[i]->finished = true;
      active.erase(active.begin()+ptrdiff_t(i));
      notify = true;
      } else {
      ++i;
      }
    }
  if(notify)
    cv.notify_all();
  }

void McpServer::finishCall(const Call& c, uint64_t now) {
  const uint64_t timeMs = now>=c.startTime ? now-c.startTime : 0;

  if(callLog==nullptr)
    return;

  rapidjson::Document d;
  d.SetObject();
  auto& a = d.GetAllocator();
  rapidjson::Value args;
  args.CopyFrom(c.args, a);

  std::string text;
  for(auto& i:c.content) {
    if(!text.empty())
      text += "\n";
    text += i.isImage ? std::string("[image]") : i.data;
    }
  const auto clipped = clipUtf8(text, MaxLoggedText);

  d.AddMember("time",    jsonStr(localTime(), a), a);
  d.AddMember("tool",    jsonStr(c.tool, a), a);
  d.AddMember("args",    args, a);
  d.AddMember("ms",      timeMs, a);
  d.AddMember("isError", c.isError, a);
  d.AddMember("result",  jsonStr(clipped, a), a);
  if(clipped.size()<text.size())
    d.AddMember("resultSize", uint64_t(text.size()), a);

  const auto line = toJson(d) + "\n";
  std::fwrite(line.data(), 1, line.size(), callLog);
  std::fflush(callLog);
  }

void McpServer::threadFunc() {
  while(!stop.load()) {
    fd_set set;
    FD_ZERO(&set);
    FD_SET(Sock(listenSock), &set);
    timeval tv = {};
    tv.tv_usec = 200*1000;
    const int r = ::select(int(listenSock+1), &set, nullptr, nullptr, &tv);
    if(r<=0)
      continue;

    const auto conn = intptr_t(::accept(Sock(listenSock), nullptr, nullptr));
#if defined(_WIN32)
    if(SOCKET(conn)==INVALID_SOCKET)
      continue;
#else
    if(conn<0)
      continue;
#endif
    // one thread per connection: a long tool call (wait, held keys) must not block the others
    auto done = std::make_shared<std::atomic_bool>(false);
    connections.push_back({std::thread([this, conn, done]() {
      serveConnection(conn);
      closeSock(conn);
      done->store(true);
      }), done});

    for(size_t i=0; i<connections.size();) {
      if(connections[i].done->load()) {
        connections[i].thread.join();
        connections.erase(connections.begin()+ptrdiff_t(i));
        } else {
        ++i;
        }
      }
    }

  for(auto& c:connections)
    c.thread.join();
  connections.clear();
  }

void McpServer::serveConnection(intptr_t sock) {
#if defined(_WIN32)
  DWORD tv = 3000;
#else
  timeval tv = {};
  tv.tv_sec = 3;
#endif
  ::setsockopt(Sock(sock), SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&tv), sizeof(tv));

  Request req;
  if(!readRequest(sock, req)) {
    sendResponse(sock, 400, "Bad Request", "");
    return;
    }
  if(!isLocalOrigin(req.origin)) {
    sendResponse(sock, 403, "Forbidden", "");
    return;
    }
  if(req.path!="/mcp" && req.path!="/") {
    sendResponse(sock, 404, "Not Found", "");
    return;
    }
  if(req.method!="POST") {
    // no server-initiated stream (SSE) support
    sendResponse(sock, 405, "Method Not Allowed", "");
    return;
    }

  rapidjson::Document doc;
  doc.Parse(req.body.data(), req.body.size());
  if(doc.HasParseError() || !doc.IsObject()) {
    sendResponse(sock, 400, "Bad Request", R"({"jsonrpc":"2.0","id":null,"error":{"code":-32700,"message":"Parse error"}})");
    return;
    }

  auto id = doc.FindMember("id");
  if(id==doc.MemberEnd() || !doc.HasMember("method")) {
    // notification or response from the client
    sendResponse(sock, 202, "Accepted", "");
    return;
    }
  sendResponse(sock, 200, "OK", handleRpc(doc));
  }

bool McpServer::readRequest(intptr_t sock, Request& req) {
  std::string buf;
  size_t      headerEnd = std::string::npos;
  char        chunk[4096];
  while(headerEnd==std::string::npos) {
    const auto n = ::recv(Sock(sock), chunk, SendLen(sizeof(chunk)), 0);
    if(n<=0)
      return false;
    buf.append(chunk, size_t(n));
    headerEnd = buf.find("\r\n\r\n");
    if(headerEnd==std::string::npos && buf.size()>MaxHeaderSize)
      return false;
    }

  const std::string_view head(buf.data(), headerEnd);
  size_t lineEnd = head.find("\r\n");
  const std::string_view first = head.substr(0, lineEnd);
  const size_t sp0 = first.find(' ');
  const size_t sp1 = first.find(' ', sp0+1);
  if(sp0==std::string_view::npos || sp1==std::string_view::npos)
    return false;
  req.method = std::string(first.substr(0, sp0));
  req.path   = std::string(first.substr(sp0+1, sp1-sp0-1));
  if(auto q = req.path.find('?'); q!=std::string::npos)
    req.path.resize(q);

  size_t contentLength = 0;
  while(lineEnd!=std::string_view::npos && lineEnd<head.size()) {
    const size_t next = head.find("\r\n", lineEnd+2);
    const auto   line = head.substr(lineEnd+2, next==std::string_view::npos ? std::string_view::npos : next-lineEnd-2);
    lineEnd = next;
    const size_t colon = line.find(':');
    if(colon==std::string_view::npos)
      continue;
    const auto key = line.substr(0, colon);
    auto       val = line.substr(colon+1);
    while(!val.empty() && val.front()==' ')
      val.remove_prefix(1);
    if(iequals(key, "content-length"))
      contentLength = size_t(std::strtoull(std::string(val).c_str(), nullptr, 10));
    else if(iequals(key, "origin"))
      req.origin = std::string(val);
    }
  if(contentLength>MaxBodySize)
    return false;

  req.body = buf.substr(headerEnd+4);
  while(req.body.size()<contentLength) {
    const auto n = ::recv(Sock(sock), chunk, SendLen(sizeof(chunk)), 0);
    if(n<=0)
      return false;
    req.body.append(chunk, size_t(n));
    }
  req.body.resize(contentLength);
  return true;
  }

void McpServer::sendResponse(intptr_t sock, int code, std::string_view status, std::string_view body) {
  std::string resp = "HTTP/1.1 " + std::to_string(code) + " " + std::string(status) + "\r\n";
  if(code==405)
    resp += "Allow: POST\r\n";
  if(!body.empty())
    resp += "Content-Type: application/json; charset=utf-8\r\n";
  resp += "Content-Length: " + std::to_string(body.size()) + "\r\n";
  resp += "Connection: close\r\n\r\n";
  resp += body;

  size_t sent = 0;
  while(sent<resp.size()) {
    const auto n = ::send(Sock(sock), resp.data()+sent, SendLen(resp.size()-sent), 0);
    if(n<=0)
      return;
    sent += size_t(n);
    }
  }

std::string McpServer::handleRpc(const rapidjson::Value& msg) {
  rapidjson::Document resp;
  resp.SetObject();
  auto& a = resp.GetAllocator();
  resp.AddMember("jsonrpc", "2.0", a);
  resp.AddMember("id", rapidjson::Value(msg["id"], a), a);

  const auto& m      = msg["method"];
  const auto  method = m.IsString() ? std::string_view(m.GetString(), m.GetStringLength()) : std::string_view();
  auto        params = msg.FindMember("params");
  const bool  hasPrm = params!=msg.MemberEnd() && params->value.IsObject();

  rapidjson::Value result(rapidjson::kObjectType);
  if(method=="initialize") {
    std::string_view version = "2025-06-18";
    if(hasPrm) {
      auto v = params->value.FindMember("protocolVersion");
      if(v!=params->value.MemberEnd() && v->value.IsString())
        version = std::string_view(v->value.GetString(), v->value.GetStringLength());
      }
    rapidjson::Value caps(rapidjson::kObjectType), toolsCap(rapidjson::kObjectType), info(rapidjson::kObjectType);
    caps.AddMember("tools", toolsCap, a);
    info.AddMember("name",    "opengothic", a);
    info.AddMember("version", "1.0", a);
    result.AddMember("protocolVersion", jsonStr(version, a), a);
    result.AddMember("capabilities",    caps, a);
    result.AddMember("serverInfo",      info, a);
    result.AddMember("instructions",
                     "Drives a running OpenGothic game. Tool calls execute on the game's main thread between frames. "
                     "Distances and positions are in centimeters (Gothic world units); rotation is in degrees.", a);
    }
  else if(method=="ping") {
    }
  else if(method=="tools/list") {
    rapidjson::Document list;
    list.Parse(toolsListJson().c_str());
    result.CopyFrom(list, a);
    }
  else if(method=="tools/call") {
    const rapidjson::Value* name = nullptr;
    const rapidjson::Value* args = nullptr;
    if(hasPrm) {
      auto n = params->value.FindMember("name");
      if(n!=params->value.MemberEnd() && n->value.IsString())
        name = &n->value;
      auto ar = params->value.FindMember("arguments");
      if(ar!=params->value.MemberEnd())
        args = &ar->value;
      }
    const auto toolName = name!=nullptr ? std::string_view(name->GetString(), name->GetStringLength()) : std::string_view();
    // a tool left out by -mcp-tools still goes to poll(), so the refusal is counted and logged
    const auto tool     = std::find_if(tools.begin(), tools.end(), [&](const Tool& t){ return t.name==toolName; });
    if(tool==tools.end()) {
      std::string msg;
      if(name==nullptr)
        msg = "missing tool name"; else
        msg = "unknown tool: " + std::string(toolName);
      rapidjson::Value err(rapidjson::kObjectType);
      err.AddMember("code",    -32602, a);
      err.AddMember("message", jsonStr(msg, a), a);
      resp.AddMember("error", err, a);
      return toJson(resp);
      }
    callTool(std::string(name->GetString(), name->GetStringLength()), args, result, a);
    }
  else {
    rapidjson::Value err(rapidjson::kObjectType);
    err.AddMember("code",    -32601, a);
    err.AddMember("message", "Method not found", a);
    resp.AddMember("error", err, a);
    return toJson(resp);
    }

  resp.AddMember("result", result, a);
  return toJson(resp);
  }

void McpServer::callTool(const std::string& name, const rapidjson::Value* args,
                         rapidjson::Value& result, rapidjson::Document::AllocatorType& a) {
  auto call = std::make_shared<Call>();
  call->tool = name;
  if(args!=nullptr)
    call->args.CopyFrom(*args, call->args.GetAllocator()); else
    call->args.SetObject();

  {
    std::unique_lock<std::mutex> guard(sync);
    queue.push_back(call);
    while(!call->finished && !stop.load())
      cv.wait_for(guard, std::chrono::milliseconds(200));
  }

  if(!call->finished) {
    // the game is shutting down; poll() will not run again
    call->content.clear();
    call->error("game is shutting down");
    }

  rapidjson::Value content(rapidjson::kArrayType);
  for(auto& c:call->content) {
    rapidjson::Value v(rapidjson::kObjectType);
    if(c.isImage) {
      v.AddMember("type",     "image", a);
      v.AddMember("data",     jsonStr(c.data, a), a);
      v.AddMember("mimeType", jsonStr(c.mimeType, a), a);
      } else {
      v.AddMember("type", "text", a);
      v.AddMember("text", jsonStr(c.data, a), a);
      }
    content.PushBack(v, a);
    }
  result.AddMember("content", content, a);
  result.AddMember("isError", call->isError, a);
  }

std::string McpServer::toolsListJson() const {
  std::string ret = R"({"tools":[)";
  bool first = true;
  for(auto& t:tools) {
    if(!isOffered(t))
      continue;
    rapidjson::Document d;
    d.SetObject();
    auto& a = d.GetAllocator();
    rapidjson::Document schema;
    schema.Parse(t.inputSchema.c_str());
    if(schema.HasParseError())
      schema.Parse(R"({"type":"object","properties":{}})");
    d.AddMember("name",        jsonStr(t.name, a), a);
    d.AddMember("description", jsonStr(t.description, a), a);
    d.AddMember("inputSchema", rapidjson::Value(schema, a), a);
    if(!first)
      ret += ",";
    first = false;
    ret += toJson(d);
    }
  ret += "]}";
  return ret;
  }
