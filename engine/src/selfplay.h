// Self-play: bots playing each other, for learning (tools/ml, `ygoe-cli selfplay` / `arena`,
// and a deck's own learning in the app, learn.h).
#pragma once
#include <atomic>
#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <memory>
#include <tuple>
#include <vector>

#include "deck.h"
#include "live.h"
#include "teach.h"

namespace ygoe {

class CardDB;
class ScriptCache;
class ValueNet;
class Policy;
class PieceGuide;
class NeTiming;

// One bot's equipment.
struct EvalParams;

struct Bot {
	std::shared_ptr<const ValueNet> net;
	std::shared_ptr<const Policy> policy;
	std::shared_ptr<const PieceGuide> guide;
	std::shared_ptr<const NeTiming> timing;  // non-engine timing (nonengine.h)
	// Evaluator settings (eval_params.h); unless set, the card database's.
	std::shared_ptr<const EvalParams> params = nullptr;
	bool params_set = false;
};

struct PlayConfig {
	int iterations = 300;
	int max_turns = 14;
	double explore = 0;
	int explore_moves = 0;
	const Scenario* start = nullptr;  // a real game's position, player 0 the turn player
	int turn_offset = 0;              // that position's turn number minus 1
	double ne_explore = 0;            // non-engine choices turned around (self-play)
	LiveDuel::NonEngineHook ne_hook;
	const std::atomic<bool>* stop = nullptr;  // set: the game ends at the next move (cut)
	// A game still going after this many seconds is cut (scored as one cut at the turn limit,
	// Game::timed_out): one game the bots keep repeating something in can't hold a training up.
	// 0: no limit.
	double max_seconds = 0;
	// Called every half second while the game is played, from a watchdog thread of its own (so
	// the time shown keeps moving even while one move takes long), with how long the move being
	// played has taken so far and whether one of this game's moves didn't return after being
	// cancelled (the game is stuck).
	std::function<void(double move_seconds, bool stuck)> tick;
	// A move running longer than this many seconds is cancelled (the bot plays the best it has
	// found by then); the game's moves are kept (Game::slow_move). 0: no limit.
	double move_limit = 0;
	// Called once, from the watchdog, when a cancelled move still hasn't returned (the game is
	// stuck and won't end): the game so far as a replay (`ygoe-cli simreplay` reads it).
	std::function<void(const std::string& replay)> on_stuck;
	// Search threads for the bots (0: the default, every core up to 8).
	int threads = 0;
	// Positions to ask Filippo about (teach.h): the game's searches are watched, the candidates
	// kept in Game::teach (not for games from a start position). Null: none.
	class TeachRecorder* teach = nullptr;
};

constexpr int kCutMoves = 30;

struct Game {
	int winner = -1;     // 0 / 1, -1 draw or cut
	bool finished = false;
	double z0 = 0.5;     // result for player 0: 1, 0, 0.5 for a draw; the win chance when cut
	int lp[2] = {8000, 8000};
	int turns = 0;
	bool stopped = false;  // ended by PlayConfig::stop
	bool timed_out = false;  // cut by PlayConfig::max_seconds
	bool slow_move = false;  // a move was cancelled by PlayConfig::move_limit
	int moves = 0;
	// why a game that didn't finish was cut: "turns" (the turn limit), "time" (PlayConfig::max_seconds),
	// "moves" (4000 moves), "stopped" (PlayConfig::stop), "slow" (a move cancelled), "" if finished
	std::string why;
	double seconds = 0;
	// cut games: the kinds of decision that took the bots' thinking time, most first (at most 3):
	// {"<decision type>[: <card, when all its answers are about one card>]", decisions, seconds}
	struct Spent {
		std::string what;
		int n = 0;
		double seconds = 0;
	};
	std::vector<Spent> spent;
	// timed out or a slow move: the game's last moves (who, what); cut at the turn limit: the last
	// kCutMoves of them
	std::vector<std::string> last_moves;
	std::string replay;  // timed out or a slow move: the game as a replay ({"setup", "responses"})
	// PlayConfig::teach: the positions kept (teach.h), and the whole game as a replay for them
	std::vector<struct TeachCandidate> teach;
	std::string full_replay;
};

// The search threads training uses: every core but one (Windows stays responsive, the computer
// runs cooler), at least 1, at most 8.
int training_threads();

// Plays one game; `on_position` is called at each Main Phase decision of either player. A game
// cut at the turn limit (or stopped) is scored by the evaluator's win chance there.
Game play_game(const CardDB& db, ScriptCache& scripts, const Deck& d0, const Deck& d1, uint64_t seed, const PlayConfig& pc,
               const Bot& b0, const Bot& b1, const std::function<void(LiveDuel&)>& on_position,
               const LiveDuel::SearchHook& hook = {}, LiveDuel** expose = nullptr);

// A deck sided for one matchup (side.h): the plan's swaps applied. Cached per matchup.
class Siding {
public:
	explicit Siding(const CardDB& db) : db_(db) {}
	const Deck& sided(size_t mine, size_t theirs, bool first, const std::vector<Deck>& decks);

private:
	const CardDB& db_;
	std::map<std::tuple<size_t, size_t, bool>, Deck> cache_;
};

}  // namespace ygoe
