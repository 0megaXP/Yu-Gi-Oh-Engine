// Teaching the engine: positions where Filippo's judgement teaches the most, and his answers.
//
// Self-play games and followed real games record candidate decisions (TeachRecorder):
//   - "close": the search's two best answers within 0.03 of each other (the engine can't tell);
//   - "regret": the deciding player's rating fell by 0.25 or more within 2 turns of the move;
//   - "second": the first Main Phase 1 play of turn 2 (going second);
//   - "handtrap": a hand trap in hand could be used, Set or summoned;
//   - "human": a real player's move the engine rated 0.1 or more below its own (human.h).
// Each game with candidates becomes one {"kind":"qgame"} line: the game as a replay (the setup
// and every answer) and its candidates, each at a step of the replay ("to": the answers before
// it). tools/ml/teach.py picks about 30 a run into review-queue.json on ml-data; the app's Teach
// screen rebuilds each position (Engine::create_live with "replay" and "replay_to"), shows the
// legal answers and uploads Filippo's choice (review-answers-*.jsonl).
//
// His answers (teach_answers): each becomes a policy example at weight kTeachWeight (trusted:
// the engine's rating doesn't discount it) and a value position after the move; and
// teach_check() counts how many of them a bot picks (the keep check and "matches Filippo").
#pragma once
#include <cstdint>
#include <functional>
#include <memory>
#include <iosfwd>
#include <string>
#include <vector>

namespace ygoe {

namespace json { class Value; }
class CardDB;
class ScriptCache;
class LiveDuel;
struct Decision;
struct SearchOutput;
class ValueNet;
class Policy;

constexpr double kTeachWeight = 10.0;

struct TeachCandidate {
	std::string src;   // close, regret, second, handtrap, human
	size_t to = 0;     // the replay's answers before the decision
	int player = 0;    // who decides
	int turn = 0;
	std::string phase;
	std::string type;  // the decision's kind ("idle", "chain", ...)
	std::vector<std::string> labels;  // the legal answers
	std::vector<double> means;        // the search's rating of each (-1: not searched)
	std::vector<int> visits;
	std::string pick;                 // the engine's answer
	std::string human;                // "human": the real player's answer
	double gap = 0;                   // close: best - second; regret: the fall; human: best - the player's
	double priority = 0;
	std::vector<std::string> recent;  // the last moves before it ("P1 chain: Ash Blossom ...")
};

// Watches one game's searches (LiveDuel::SearchHook) and keeps the candidates worth asking.
class TeachRecorder {
public:
	// Call from the search hook, before the move is played.
	void on_search(const LiveDuel& live, const Decision& d, const SearchOutput& so, const std::vector<std::string>& recent);
	// A real player's move the engine rated `gap` below its best (human.h).
	// `to`: the replay's steps before the decision (deck-top steps included).
	void on_human(const LiveDuel& live, const Decision& d, const SearchOutput& so, const std::string& chosen, double gap,
	              const std::vector<std::string>& recent, size_t to);
	// After the game: the candidates kept (regrets worked out now), at most `max` and at most
	// one per turn, the best of each kind first.
	std::vector<TeachCandidate> finish(size_t max = 2);
	bool empty() const { return records_.empty(); }

private:
	struct Rec {
		TeachCandidate c;
		double best = 0;  // the decider's rating of the position (the best answer's mean)
		bool close = false, second = false, handtrap = false, human = false;
	};
	TeachCandidate base(const LiveDuel& live, const Decision& d, const SearchOutput& so, const std::vector<std::string>& recent,
	                    double* best, double* second) const;
	std::vector<Rec> records_;
	bool second_seen_[2] = {false, false};
};

// One {"kind":"qgame"} line: `replay` = {"setup","responses"} (JSON text), deck names and
// archetype keys of players 0 and 1.
std::string teach_game_line(const std::string& game, const std::string& replay, const std::string deck[2], const int arch[2],
                            const std::vector<TeachCandidate>& cands);

struct TeachAnswerStats {
	int answers = 0;     // answers read (latest per position)
	int examples = 0;    // policy examples written
	int positions = 0;   // value positions written
	int skipped = 0;     // "skip" / "not sure", or a position that didn't rebuild
	std::vector<std::string> errors;
};

// The queue (review-queue.json: {"games":{id: replay}, "items":[...]}) and the answers
// (review-answers lines: {"id","label","also":[labels],"skip","note","key","t"}): one policy
// example per answer ("kind":"hex","src":"teach","w":kTeachWeight, the format policy-train
// reads) into `examples`, and the position after the answer ("src":"teach", train.py's format,
// "z" = the deciding player's rating of it from a search of `value_iterations`, 0 = none) into
// `positions`. Items whose id hashes into the held-out fifth (teach_held_out) give no example.
TeachAnswerStats teach_answers(const CardDB& db, ScriptCache& scripts, const json::Value& queue, const std::vector<json::Value>& answers,
                               std::ostream* examples, std::ostream* positions, int value_iterations);

// Whether an item is in the held-out fifth (not trained on; "matches Filippo" is measured there).
bool teach_held_out(const std::string& id);

struct TeachCheck {
	int checked = 0;
	int matched = 0;     // the bot picked the answer or one marked "also fine"
	int held_out = 0, held_out_matched = 0;
	std::vector<std::string> missed;  // ids
};

// The bot (`net`, `policy`; null = none) on every answered position (latest answer each, no
// skips; `only_held_out`: just the held-out fifth), `iterations` per decision; at most `max`
// positions, newest first.
TeachCheck teach_check(const CardDB& db, ScriptCache& scripts, const json::Value& queue, const std::vector<json::Value>& answers,
                       std::shared_ptr<const ValueNet> net, std::shared_ptr<const Policy> policy, int iterations, int max,
                       bool only_held_out);

}  // namespace ygoe
