// BotAPI — TCP JSON-Lines game interface for BotBarony.
// See botapi.hpp for protocol documentation.

#include "botapi.hpp"

// Barony headers
#include "../main.hpp"
#include "../game.hpp"
#include "../entity.hpp"
#include "../stat.hpp"
#include "../player.hpp"
#include "../items.hpp"
#include "../monster.hpp"
#include "../input.hpp"
#include "../ui/Frame.hpp"
#include "../ui/Button.hpp"
#include "../ui/MainMenu.hpp"

#include <cstdio>
#include <cstring>
#include <cerrno>
#include <cmath>
#include <string>
#include <sstream>
#include <algorithm>

#ifndef _WIN32
#  include <sys/socket.h>
#  include <netinet/in.h>
#  include <arpa/inet.h>
#  include <unistd.h>
#  include <fcntl.h>
#  include <sys/select.h>
#endif

// ─── Globals (declared extern in botapi.hpp) ──────────────────────────────────

BotFrameInput botapi_input;
bool          botapi_active = false;

// ─── Singleton ────────────────────────────────────────────────────────────────

BotAPI& BotAPI::get() {
    static BotAPI instance;
    return instance;
}

// ─── Lifecycle ────────────────────────────────────────────────────────────────

void BotAPI::start(int port) {
#ifdef _WIN32
    WSADATA wsa;
    WSAStartup(MAKEWORD(2,2), &wsa);
#endif

    listen_fd_ = socket(AF_INET, SOCK_STREAM, 0);
    if (listen_fd_ < 0) {
        printlog("[BotAPI] socket() failed: %s\n", strerror(errno));
        return;
    }

    int opt = 1;
    setsockopt(listen_fd_, SOL_SOCKET, SO_REUSEADDR, (const char*)&opt, sizeof(opt));

    // Non-blocking so BotAPI::tick() never stalls the game loop.
    fcntl(listen_fd_, F_SETFL, O_NONBLOCK);

    struct sockaddr_in addr{};
    addr.sin_family      = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK); // localhost only
    addr.sin_port        = htons(port);

    if (bind(listen_fd_, (struct sockaddr*)&addr, sizeof(addr)) < 0) {
        printlog("[BotAPI] bind() failed on port %d: %s\n", port, strerror(errno));
        close(listen_fd_);
        listen_fd_ = -1;
        return;
    }

    listen(listen_fd_, 1);
    printlog("[BotAPI] Listening on 127.0.0.1:%d\n", port);
}

void BotAPI::stop() {
    closeClient();
    if (listen_fd_ >= 0) {
        close(listen_fd_);
        listen_fd_ = -1;
    }
}

// ─── Main tick (called every game frame) ──────────────────────────────────────

void BotAPI::tick() {
    if (listen_fd_ < 0) return;

    // 1. Try to accept a new client (non-blocking).
    acceptPendingClient();

    // 2. Read commands from connected client.
    if (client_fd_ >= 0) {
        readFromClient();
    }

    // 3. Apply any pending movement to botapi_input.
    botapi_input = {}; // clear last frame
    if (client_fd_ >= 0 && inGame()) {
        botapi_active = true;
        if (move_ticks_ > 0) {
            botapi_input.move_forward = move_forward_;
            botapi_input.strafe       = move_strafe_;
            --move_ticks_;
        }
    } else {
        botapi_active = false;
    }

    // 4. Inject one-shot actions via Input static state (processed this frame).
    if (botapi_active) {
        if (botapi_input.use) {
            Input::mouseButtons[3] = true;  // Mouse3 = default "Use" binding
        }
        if (botapi_input.attack) {
            Input::mouseButtons[1] = true;  // Mouse1 = default "Attack" binding
        }
    }

    // 5. Process menu key queue (works in any game state, including intro).
    for (auto& kv : key_queue_) {
        if (kv.second > 0) {
            Input::keys[kv.first] = true;
            --kv.second;
        } else {
            Input::keys[kv.first] = false;
        }
    }
    key_queue_.erase(
        std::remove_if(key_queue_.begin(), key_queue_.end(),
            [](const std::pair<SDL_Keycode,int>& kv){ return kv.second <= 0; }),
        key_queue_.end());
}

// ─── Socket helpers ───────────────────────────────────────────────────────────

bool BotAPI::acceptPendingClient() {
    struct sockaddr_in caddr{};
    socklen_t clen = sizeof(caddr);
    int fd = accept(listen_fd_, (struct sockaddr*)&caddr, &clen);
    if (fd < 0) return false; // EAGAIN — nothing waiting

    // Drop existing client if we have one.
    if (client_fd_ >= 0) closeClient();

    fcntl(fd, F_SETFL, O_NONBLOCK);
    client_fd_ = fd;
    recv_buf_.clear();
    move_ticks_ = 0;
    botapi_input = {};
    printlog("[BotAPI] Client connected from %s\n", inet_ntoa(caddr.sin_addr));

    // Send a hello event so the client knows the game is ready.
    pushEvent("{\"event\":\"connected\",\"version\":\"1\"}");
    return true;
}

void BotAPI::closeClient() {
    if (client_fd_ >= 0) {
        close(client_fd_);
        client_fd_ = -1;
    }
    recv_buf_.clear();
    move_ticks_  = 0;
    botapi_input = {};
    botapi_active = false;
}

void BotAPI::readFromClient() {
    char buf[4096];
    for (;;) {
        ssize_t n = recv(client_fd_, buf, sizeof(buf) - 1, 0);
        if (n < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK) break; // nothing more this tick
            // Real error — disconnect.
            printlog("[BotAPI] Client read error: %s\n", strerror(errno));
            closeClient();
            return;
        }
        if (n == 0) {
            printlog("[BotAPI] Client disconnected.\n");
            closeClient();
            return;
        }
        buf[n] = '\0';
        recv_buf_ += buf;

        // Process all complete lines.
        std::string::size_type pos;
        while ((pos = recv_buf_.find('\n')) != std::string::npos) {
            std::string line = recv_buf_.substr(0, pos);
            recv_buf_.erase(0, pos + 1);
            if (!line.empty() && line.back() == '\r') line.pop_back();
            if (!line.empty()) processCommandLine(line);
        }
    }
}

// ─── Command dispatch ─────────────────────────────────────────────────────────
// Minimal JSON parsing (no external lib needed for command extraction).

static std::string jsonStr(const std::string& json, const std::string& key) {
    // Extract "key":"value" or "key":value from JSON. Returns "" if not found.
    std::string pattern = "\"" + key + "\"";
    auto pos = json.find(pattern);
    if (pos == std::string::npos) return "";
    pos += pattern.size();
    while (pos < json.size() && (json[pos] == ' ' || json[pos] == ':')) ++pos;
    if (pos >= json.size()) return "";
    if (json[pos] == '"') {
        ++pos;
        auto end = json.find('"', pos);
        if (end == std::string::npos) return "";
        return json.substr(pos, end - pos);
    }
    // Unquoted (number / bool / null)
    auto end = json.find_first_of(",}", pos);
    if (end == std::string::npos) end = json.size();
    return json.substr(pos, end - pos);
}

static int jsonInt(const std::string& json, const std::string& key, int def = 0) {
    auto v = jsonStr(json, key);
    if (v.empty()) return def;
    try { return std::stoi(v); } catch(...) { return def; }
}

static float jsonFloat(const std::string& json, const std::string& key, float def = 0.f) {
    auto v = jsonStr(json, key);
    if (v.empty()) return def;
    try { return std::stof(v); } catch(...) { return def; }
}

void BotAPI::processCommandLine(const std::string& line) {
    int id = jsonInt(line, "id", -1);
    std::string cmd = jsonStr(line, "cmd");

    std::string response;

    if      (cmd == "getPlayer")   response = cmdGetPlayer();
    else if (cmd == "getMonsters") response = cmdGetMonsters();
    else if (cmd == "getInventory") response = cmdGetInventory();
    else if (cmd == "getLevel")    response = cmdGetLevel();
    else if (cmd == "status")      response = cmdStatus();
    else if (cmd == "move") {
        std::string dir = jsonStr(line, "direction");
        int ticks = jsonInt(line, "ticks", 30);
        response = cmdMove(dir, ticks);
    }
    else if (cmd == "turn") {
        float angle = jsonFloat(line, "angle", 0.f);
        response = cmdTurn(angle);
    }
    else if (cmd == "attack")  response = cmdAttack();
    else if (cmd == "use")     response = cmdUse();
    else if (cmd == "wait")    response = cmdWait();
    else if (cmd == "descend") response = cmdDescend();
    else if (cmd == "menuKey") {
        std::string key = jsonStr(line, "key");
        int ticks = jsonInt(line, "ticks", 3);
        response = cmdMenuKey(key, ticks);
    }
    else if (cmd == "menuClick") {
        std::string button = jsonStr(line, "button");
        response = cmdMenuClick(button);
    }
    else if (cmd == "listButtons") {
        response = cmdListButtons();
    }
    else if (cmd == "useItemOfType") {
        int type_id = jsonInt(line, "type", -1);
        response = cmdUseItemOfType(type_id);
    }
    else {
        response = err(id, "unknown command: " + cmd);
    }

    // Patch the id into the response and send.
    if (id >= 0 && !response.empty()) {
        // Replace the placeholder "\"id\":0" that ok()/err() emit.
        // Actually we just prepend the real id.
        // Use a simple replace of the sentinel.
        std::string sentinel = "\"id\":0";
        std::string actual   = "\"id\":" + std::to_string(id);
        auto p = response.find(sentinel);
        if (p != std::string::npos) response.replace(p, sentinel.size(), actual);
    }

    response += '\n';
    if (client_fd_ >= 0) {
        send(client_fd_, response.c_str(), response.size(), MSG_NOSIGNAL);
    }
}

// ─── Response helpers ─────────────────────────────────────────────────────────

std::string BotAPI::ok(int /*id*/, const std::string& data_json) {
    return "{\"id\":0,\"ok\":true,\"data\":" + data_json + "}";
}

std::string BotAPI::err(int /*id*/, const std::string& message) {
    // Escape message minimally.
    std::string esc;
    for (char c : message) {
        if (c == '"')  esc += "\\\"";
        else if (c == '\\') esc += "\\\\";
        else esc += c;
    }
    return "{\"id\":0,\"ok\":false,\"error\":\"" + esc + "\"}";
}

bool BotAPI::inGame() const {
    return !intro && players[0] && players[0]->entity && stats[0];
}

// ─── Event push ───────────────────────────────────────────────────────────────

void BotAPI::pushEvent(const std::string& json) {
    if (client_fd_ < 0) return;
    std::string msg = json + '\n';
    send(client_fd_, msg.c_str(), msg.size(), MSG_NOSIGNAL);
}

void BotAPI::onDeath(const std::string& killer, int level, int ticks_survived) {
    char buf[256];
    snprintf(buf, sizeof(buf),
        "{\"event\":\"death\",\"killer\":\"%s\",\"level\":%d,\"ticks\":%d}",
        killer.c_str(), level, ticks_survived);
    pushEvent(buf);
}

void BotAPI::onLevelChange(int new_level) {
    char buf[64];
    snprintf(buf, sizeof(buf), "{\"event\":\"level_change\",\"level\":%d}", new_level);
    pushEvent(buf);
}

void BotAPI::onCombat(int damage, int hp, int maxhp) {
    char buf[128];
    snprintf(buf, sizeof(buf),
        "{\"event\":\"combat\",\"damage\":%d,\"hp\":%d,\"maxhp\":%d}",
        damage, hp, maxhp);
    pushEvent(buf);
}

void BotAPI::onItemPickup(const std::string& item_name, int item_type) {
    char buf[256];
    snprintf(buf, sizeof(buf),
        "{\"event\":\"item_pickup\",\"name\":\"%s\",\"type\":%d}",
        item_name.c_str(), item_type);
    pushEvent(buf);
}

// ─── Command implementations ──────────────────────────────────────────────────

std::string BotAPI::cmdStatus() {
    char buf[256];
    snprintf(buf, sizeof(buf),
        "{\"in_game\":%s,\"intro\":%s,\"level\":%d}",
        inGame() ? "true" : "false",
        intro     ? "true" : "false",
        currentlevel);
    return ok(0, buf);
}

std::string BotAPI::cmdGetLevel() {
    char buf[64];
    snprintf(buf, sizeof(buf), "{\"level\":%d}", currentlevel);
    return ok(0, buf);
}

std::string BotAPI::cmdGetPlayer() {
    if (!inGame()) return err(0, "not in game");

    Stat* st = stats[0];
    Entity* ent = players[0]->entity;

    char buf[512];
    snprintf(buf, sizeof(buf),
        "{\"hp\":%d,\"maxhp\":%d,\"mp\":%d,\"maxmp\":%d,"
        "\"str\":%d,\"dex\":%d,\"con\":%d,\"int\":%d,\"per\":%d,\"chr\":%d,"
        "\"x\":%.2f,\"y\":%.2f,\"yaw\":%.4f,\"level\":%d}",
        (int)st->HP, (int)st->MAXHP, (int)st->MP, (int)st->MAXMP,
        (int)st->STR, (int)st->DEX, (int)st->CON,
        (int)st->INT, (int)st->PER, (int)st->CHR,
        ent->x, ent->y, ent->yaw,
        currentlevel);
    return ok(0, buf);
}

std::string BotAPI::cmdGetMonsters() {
    if (!inGame()) return err(0, "not in game");

    Entity* player_ent = players[0]->entity;
    std::string arr = "[";
    bool first = true;

    for (node_t* node = map.creatures->first; node != nullptr; node = node->next) {
        Entity* e = static_cast<Entity*>(node->element);
        if (!e) continue;

        Stat* ms = e->getStats();
        if (!ms) continue;

        // Skip the player entity itself.
        if (e == player_ent) continue;

        // Skip dead entities.
        if (ms->HP <= 0) continue;

        float dx = e->x - player_ent->x;
        float dy = e->y - player_ent->y;
        float dist = std::sqrt(dx*dx + dy*dy);

        char entry[256];
        snprintf(entry, sizeof(entry),
            "{\"uid\":%u,\"type\":%d,\"hp\":%d,\"maxhp\":%d,"
            "\"x\":%.2f,\"y\":%.2f,\"dist\":%.2f}",
            (unsigned)e->getUID(),
            (int)ms->type,
            (int)ms->HP, (int)ms->MAXHP,
            e->x, e->y, dist);

        if (!first) arr += ',';
        arr += entry;
        first = false;
    }
    arr += ']';
    return ok(0, arr);
}

std::string BotAPI::cmdGetInventory() {
    if (!inGame()) return err(0, "not in game");

    std::string arr = "[";
    bool first = true;

    for (node_t* node = stats[0]->inventory.first; node != nullptr; node = node->next) {
        Item* item = static_cast<Item*>(node->element);
        if (!item) continue;

        // Get human-readable name from Barony's localisation system.
        const char* raw_name = item->getName();
        // Escape double quotes in name (rare but safe).
        std::string name;
        if (raw_name) {
            for (const char* p = raw_name; *p; ++p) {
                if (*p == '"') name += "\\\"";
                else           name += *p;
            }
        }

        char entry[512];
        snprintf(entry, sizeof(entry),
            "{\"type\":%d,\"count\":%d,\"identified\":%s,\"name\":\"%s\",\"status\":%d,\"beatitude\":%d}",
            (int)item->type,
            (int)item->count,
            item->identified ? "true" : "false",
            name.c_str(),
            (int)item->status,
            (int)item->beatitude);

        if (!first) arr += ',';
        arr += entry;
        first = false;
    }
    arr += ']';
    return ok(0, arr);
}

std::string BotAPI::cmdUseItemOfType(int type_id) {
    if (!inGame()) return err(0, "not in game");
    if (!stats[0]) return err(0, "no player stats");

    for (node_t* node = stats[0]->inventory.first; node != nullptr; node = node->next) {
        Item* item = static_cast<Item*>(node->element);
        if (!item) continue;
        if ((int)item->type != type_id) continue;

        const char* name = item->getName();
        useItem(item, 0);   // consume & apply effects
        char buf[256];
        snprintf(buf, sizeof(buf), "{\"type\":%d,\"name\":\"%s\",\"used\":true}",
                 type_id, name ? name : "");
        return ok(0, buf);
    }
    return err(0, "item type not in inventory");
}

// ── Action commands ────────────────────────────────────────────────────────────

std::string BotAPI::cmdMove(const std::string& direction, int ticks) {
    if (!inGame()) return err(0, "not in game");

    ticks = std::max(1, std::min(ticks, 300)); // clamp 1-300 ticks

    move_ticks_   = ticks;
    move_forward_ = 0.f;
    move_strafe_  = 0.f;

    if      (direction == "north" || direction == "forward") move_forward_ =  1.f;
    else if (direction == "south" || direction == "backward") move_forward_ = -1.f;
    else if (direction == "east"  || direction == "right")   move_strafe_  =  1.f;
    else if (direction == "west"  || direction == "left")    move_strafe_  = -1.f;
    else {
        move_ticks_ = 0;
        return err(0, "unknown direction: " + direction + " (use north/south/east/west)");
    }

    char buf[64];
    snprintf(buf, sizeof(buf), "{\"ticks\":%d,\"direction\":\"%s\"}", ticks, direction.c_str());
    return ok(0, buf);
}

std::string BotAPI::cmdTurn(float angle) {
    if (!inGame()) return err(0, "not in game");
    botapi_input.turn_to_yaw = angle;
    char buf[64];
    snprintf(buf, sizeof(buf), "{\"yaw\":%.4f}", angle);
    return ok(0, buf);
}

std::string BotAPI::cmdAttack() {
    if (!inGame()) return err(0, "not in game");
    botapi_input.attack = true;
    return ok(0, "{\"queued\":true}");
}

std::string BotAPI::cmdUse() {
    if (!inGame()) return err(0, "not in game");
    botapi_input.use = true;
    return ok(0, "{\"queued\":true}");
}

std::string BotAPI::cmdWait() {
    move_ticks_ = 0;
    botapi_input = {};
    return ok(0, "{\"waiting\":true}");
}

std::string BotAPI::cmdDescend() {
    if (!inGame()) return err(0, "not in game");
    botapi_input.descend = true;
    return ok(0, "{\"queued\":true}");
}

// ─── Menu navigation ──────────────────────────────────────────────────────────

SDL_Keycode BotAPI::nameToKeycode(const std::string& name) {
    if (name == "space")  return SDLK_SPACE;
    if (name == "return" || name == "enter") return SDLK_RETURN;
    if (name == "escape" || name == "esc")   return SDLK_ESCAPE;
    if (name == "up")    return SDLK_UP;
    if (name == "down")  return SDLK_DOWN;
    if (name == "left")  return SDLK_LEFT;
    if (name == "right") return SDLK_RIGHT;
    if (name == "tab")   return SDLK_TAB;
    if (name.size() == 1) return SDL_GetKeyFromName(name.c_str());
    return SDLK_UNKNOWN;
}

std::string BotAPI::cmdMenuKey(const std::string& key_name, int ticks) {
    SDL_Keycode kc = nameToKeycode(key_name);
    if (kc == SDLK_UNKNOWN)
        return err(0, "unknown key: " + key_name);
    ticks = std::max(1, std::min(ticks, 30));
    key_queue_.emplace_back(kc, ticks);
    char buf[64];
    snprintf(buf, sizeof(buf), "{\"key\":\"%s\",\"ticks\":%d}", key_name.c_str(), ticks);
    return ok(0, buf);
}

std::string BotAPI::cmdListButtons() {
    // Walk the entire UI tree and collect all visible (non-toBeDeleted) button names.
    std::string result = "[";
    bool first = true;

    std::function<void(Frame*, const std::string&)> walk = [&](Frame* f, const std::string& path) {
        if (!f) return;
        std::string here = path + "/" + f->getName();
        // findButton skips toBeDeleted buttons; iterate manually to see alive ones.
        for (auto* b : f->getButtons()) {
            if (b->isToBeDeleted()) continue;
            if (!first) result += ",";
            first = false;
            // escape button name
            std::string safe = b->getName();
            result += "{\"path\":\"" + here + "\",\"btn\":\"" + safe + "\"}";
        }
        for (auto* child : f->getFrames()) {
            walk(child, here);
        }
    };

    if (gui) walk(gui, "");
    if (MainMenu::main_menu_frame && MainMenu::main_menu_frame != gui)
        walk(MainMenu::main_menu_frame, "[mmf]");

    result += "]";
    return ok(0, result.c_str());
}

std::string BotAPI::cmdMenuClick(const std::string& button_name) {
    // Walk the global UI tree to find and activate the named button.
    if (!gui) return err(0, "gui not ready");

    // Search recursively for the button within a frame subtree.
    // Includes toBeDeleted frames in recursion (via getFrames) but
    // findButton() itself skips toBeDeleted buttons.
    std::function<Button*(Frame*)> findBtn = [&](Frame* f) -> Button* {
        if (!f) return nullptr;
        if (auto* b = f->findButton(button_name.c_str())) return b;
        for (auto* child : f->getFrames()) {
            if (auto* b = findBtn(child)) return b;
        }
        return nullptr;
    };

    // Strategy 1: search within the currently selected widget's search root.
    // This avoids matching identically-named buttons higher in the tree
    // (e.g. the main menu "back_button" when we are in the lobby sub-menu).
    Button* btn = nullptr;
    if (Widget* sel = gui->findSelectedWidget(0)) {
        if (Frame* root = sel->findSearchRoot()) {
            btn = findBtn(root);
        }
    }

    // Strategy 2: global search from gui root.
    if (!btn) btn = findBtn(gui);

    // Strategy 3: try main_menu_frame directly (in case it's outside gui).
    if (!btn && MainMenu::main_menu_frame && MainMenu::main_menu_frame != gui)
        btn = findBtn(MainMenu::main_menu_frame);

    if (!btn) return err(0, "button not found: " + button_name);

    btn->select();
    btn->activate();

    char buf[256];
    snprintf(buf, sizeof(buf), "{\"button\":\"%s\",\"clicked\":true}", button_name.c_str());
    return ok(0, buf);
}
