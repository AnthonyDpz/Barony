#pragma once
// BotAPI — bidirectional TCP JSON-Lines interface for the BotBarony controller.
//
// Architecture:
//   • Non-blocking TCP server on localhost:27015 (configurable with BOTAPI_PORT).
//   • All I/O happens inside BotAPI::tick(), called once per game-loop iteration.
//   • No threads — select() with a 0 timeout keeps the game framerate intact.
//   • One client connection at a time; old connection dropped on new connect.
//
// Protocol (JSON-Lines, UTF-8, newline-terminated):
//   Client → Server (commands):
//     {"id":1,"cmd":"getPlayer"}
//     {"id":2,"cmd":"getMonsters"}
//     {"id":3,"cmd":"getInventory"}
//     {"id":4,"cmd":"getLevel"}
//     {"id":5,"cmd":"move","direction":"north","ticks":30}
//     {"id":6,"cmd":"turn","angle":1.5707}        // radians, absolute yaw
//     {"id":7,"cmd":"attack"}
//     {"id":8,"cmd":"use"}
//     {"id":9,"cmd":"wait"}
//     {"id":10,"cmd":"descend"}
//     {"id":11,"cmd":"status"}                    // is bot active / game state
//
//   Server → Client (responses):
//     {"id":1,"ok":true,"data":{...}}
//     {"id":2,"ok":false,"error":"not in game"}
//
//   Server → Client (pushed events, no id):
//     {"event":"death","killer":"skeleton","level":3,"ticks":12345}
//     {"event":"level_change","level":4}
//     {"event":"combat","damage":8,"hp":42,"maxhp":100}
//     {"event":"item_pickup","name":"sword","type":42}
//     {"event":"game_over"}

#include <string>
#include <queue>
#include <mutex>
#include <atomic>
#include <vector>
#include <utility>
#include <SDL2/SDL.h>

#ifndef _WIN32
#  include <sys/socket.h>
#  include <netinet/in.h>
#  include <unistd.h>
#  include <fcntl.h>
#  include <sys/select.h>
#endif

static constexpr int BOTAPI_PORT = 27015;

// ─── Bot frame input ──────────────────────────────────────────────────────────
// Set by BotAPI::tick(), consumed by actPlayer() via botapi_input global.
// Values are cleared to zero/false after each game tick.

struct BotFrameInput {
    float move_forward = 0.f;   // -1 (backward) .. +1 (forward)
    float strafe       = 0.f;   // -1 (left) .. +1 (right)
    float turn_to_yaw  = -999.f;// absolute yaw target in radians, -999 = no change
    bool  attack       = false;
    bool  use          = false;
    bool  descend      = false;
};

// Global read by actPlayer() and other game-code hooks.
extern BotFrameInput botapi_input;
extern bool          botapi_active; // true while a client is connected and in-game

// ─── BotAPI class ─────────────────────────────────────────────────────────────

class BotAPI {
public:
    static BotAPI& get();

    // Called once from game.cpp main() to open the listen socket.
    void start(int port = BOTAPI_PORT);

    // Called once when the game exits.
    void stop();

    // Called every game-loop iteration (from the main game thread).
    // Performs all non-blocking I/O, processes commands, updates botapi_input.
    void tick();

    // Push a spontaneous event JSON string to the connected client, if any.
    void pushEvent(const std::string& json);

    // Helper: push standard named events
    void onDeath(const std::string& killer_name, int level, int ticks_survived);
    void onLevelChange(int new_level);
    void onCombat(int damage, int hp, int maxhp);
    void onItemPickup(const std::string& item_name, int item_type);

private:
    BotAPI() = default;
    ~BotAPI() = default;
    BotAPI(const BotAPI&) = delete;
    BotAPI& operator=(const BotAPI&) = delete;

    // ── Socket helpers ────────────────────────────────────────────────────────
    bool acceptPendingClient();
    void closeClient();
    void readFromClient();
    void processCommandLine(const std::string& line);

    // ── Command handlers (return JSON response string, without trailing \n) ──
    std::string cmdGetPlayer();
    std::string cmdGetMonsters();
    std::string cmdGetInventory();
    std::string cmdGetLevel();
    std::string cmdStatus();
    std::string cmdMove(const std::string& direction, int ticks);
    std::string cmdTurn(float angle);
    std::string cmdAttack();
    std::string cmdUse();
    std::string cmdWait();
    std::string cmdDescend();
    // Menu navigation (works in any game state, including intro)
    std::string cmdMenuKey(const std::string& key, int ticks);
    std::string cmdMenuClick(const std::string& button_name);
    std::string cmdListButtons();
    std::string cmdUseItemOfType(int type_id);

    // ── Helpers ───────────────────────────────────────────────────────────────
    static std::string ok(int id, const std::string& data_json);
    static std::string err(int id, const std::string& message);
    bool inGame() const;
    static SDL_Keycode nameToKeycode(const std::string& name);

    // ── State ─────────────────────────────────────────────────────────────────
    int listen_fd_  = -1;
    int client_fd_  = -1;

    std::string recv_buf_;

    // Pending ticks of forced movement
    int   move_ticks_    = 0;
    float move_forward_  = 0.f;
    float move_strafe_   = 0.f;

    // Pending key injections: (SDL_Keycode, ticks_remaining)
    std::vector<std::pair<SDL_Keycode, int>> key_queue_;
};
