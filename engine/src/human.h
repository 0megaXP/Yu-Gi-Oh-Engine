// Move-policy examples from real players' games, judged by the engine.
//
// A real game followed here (follow.h, its replay: the setup and every answer) is walked through,
// and at each real decision of either player (a Main or Battle Phase play, a chain window, using
// an effect or not) with two or more answers, the engine values every answer with a short search
// from that player's view (LiveDuel::value_moves: the other player's hidden cards guessed). The
// player's choice becomes a policy example (policy.h, the format `ygoe-cli policy-train` reads),
// weighted by how the engine rates it:
//   - within 0.02 of the engine's best answer: full weight;
//   - worse: exp(-(gap - 0.02) / 0.05), at least 0.1 (a gap of 0.07 counts about a third);
// all times kHumanScale (real players' choices count more than the bots' own searches).
// Every replay teaches; the engine decides how much each move does. When players keep making a
// move the engine rates low and win with it, the value network's training on those games'
// positions (tools/ml/train.py, replay positions count 3 times) raises the engine's rating.
#pragma once
#include <functional>
#include <string>
#include <vector>

namespace ygoe {

namespace json { class Value; }
class CardDB;
class ScriptCache;

constexpr double kHumanScale = 2.0;

struct HumanExampleConfig {
	int iterations = 160;          // per decision
	double decision_seconds = 1.0; // at most, per decision
	double game_seconds = 30;      // at most, per game: the decisions after are left out
	int guesses = 4;               // of the other player's hidden cards
	int max_decisions = 80;        // per game
	int threads = 1;
	int players = 3;               // whose decisions: bit 0 player 0, bit 1 player 1
	// also a {"kind":"qgame"} line (teach.h) with up to 2 moves the engine rated 0.1 or more below
	// its own, as positions to ask Filippo about
	bool teach = false;
	// called with each example as it's made (besides the returned list)
	std::function<void(const std::string&)> on_example;
};

struct HumanExampleStats {
	int decisions = 0;   // real decisions with 2+ answers seen
	int examples = 0;    // written
	double weight = 0;   // sum of the examples' weights (before kHumanScale)
	int full = 0;        // examples the engine rated within 0.02 of its best
	std::string error;
};

// `replay_json`: a followed game ({"setup","responses",...}: FollowResult::replay). One JSON line
// per example: {"kind":"hex","game":game,"g":game,"o":[features per answer],"p":[rule prior],
// "t":[one-hot: the player's choice],"w":weight,"gap":engine best - choice}.
std::vector<std::string> human_examples(const CardDB& db, ScriptCache& scripts, const std::string& replay_json, const std::string& game,
                                        const HumanExampleConfig& cfg, HumanExampleStats* stats = nullptr);

std::vector<std::string> human_examples(const CardDB& db, ScriptCache& scripts, const json::Value& replay, const std::string& game,
                                        const HumanExampleConfig& cfg, HumanExampleStats* stats = nullptr);

// Start positions for self-play from a replay where every card is known (a duel played in the
// app's simulator): one {"kind":"start",...} line (the format follow.h writes, `ygoe-cli selfplay
// --starts` reads) at the turn player's first Main Phase 1 decision of each turn from turn 2 on,
// at most `max_starts`.
std::vector<std::string> replay_starts(const CardDB& db, ScriptCache& scripts, const json::Value& replay, int max_starts = 6,
                                       std::string* error = nullptr);

// The weight of a choice the engine rates `gap` below its best answer (before kHumanScale).
double human_weight(double gap);

}  // namespace ygoe
