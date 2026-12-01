// Reviewing a replay: at each decision of the chosen players, the engine searches the position
// as that player saw it (their hand, what they knew of the opponent's) and compares what it would
// play with what was played. Works on any replay the simulator can rebuild (its own saved duels,
// YGO Omega replays rebuilt by the follower, follow.h).
#pragma once
#include <atomic>
#include <functional>
#include <string>
#include <vector>

#include "duel.h"
#include "live.h"

namespace ygoe {

class CardDB;
class ScriptCache;

struct ReviewConfig {
	DuelSetup setup;
	std::vector<ReplayStep> steps;
	int players = 3;          // bit per player reviewed
	int iterations = 400;     // the search at each decision
	const std::atomic<bool>* cancel = nullptr;
	std::function<void(int done, int total)> progress;
};

// {"moments":[{"step","turn","phase","player","type","played","played_mean","best","best_mean",
// "loss","top":[{"label","mean","visits"}]}], "decisions", "reviewed", "cancelled"}: every decision
// reviewed (the app marks those with a loss); means are the searching player's win chance (0..1),
// played_mean null when the search never tried what was played.
std::string review_replay(const CardDB& db, ScriptCache& scripts, const ReviewConfig& cfg);

}  // namespace ygoe
