// Monte Carlo tree search over real duel states.
//
// Each iteration rebuilds a duel (Duel::replay), walks the tree choosing actions with UCB,
// plays the rest of the turn with a cheap policy, and scores the position with the
// Evaluator. Decisions are keyed by what they mean ("Activate X", "Select Y") rather than
// by index, so one tree is shared across determinizations of hidden information
// (single-observer information-set MCTS).
#pragma once
#include <atomic>
#include <functional>
#include <memory>
#include <string>
#include <random>
#include <vector>

#include "deck.h"
#include "duel.h"
#include "evaluate.h"

namespace ygoe {

class PieceGuide;
class Policy;

// One concrete state to search from: a duel setup plus the responses already played.
struct RootState {
	DuelSetup setup;
	std::vector<std::vector<uint8_t>> history;
};

struct Step {
	uint8_t player = 0;
	DecisionType type = DecisionType::None;
	std::string label;
	bool minor = false;
	// An activation answering the other player's chain link: interaction, not part of the
	// player's own combo (describe() marks it "Answer: ").
	bool answer = false;
	// What the move is, for rules that need it (the label is for display): the option's kind,
	// card and where it was, the decision's hint (HINTMSG_*: a selection of Synchro / Xyz / Link
	// material says so) and, for a selection, the cards picked.
	OptKind kind = OptKind::Choose;
	uint32_t code = 0;
	uint8_t loc = 0;
	uint64_t hint = 0;
	std::vector<uint32_t> picks;
};

// How much likelier a hand trap's Normal Summon / Set is than other moves in playouts and the
// Easy bot: a usable hand trap stays in the hand (summoned face-up x0.01, Set x0.1); a locked one,
// or any other card, x1.
double hand_trap_summon_factor(const Evaluator& ev, const Duel& d, const Decision& dec, const Option& o);

// The step for option `o` of decision `dec`.
Step make_step(const Decision& dec, const Option& o, bool answer = false);

// What a step is, from its fields. A step that carries only a label (rebuilt from text: the
// puzzle's arrangements, library lines) falls back to the label's wording.
inline bool step_label_only(const Step& s) { return s.kind == OptKind::Choose && s.code == 0 && s.picks.empty(); }
bool is_pass_label(const std::string& l);
// Not using anything: "Don't respond", "Don't use X", a No, "Done selecting", "Cancel".
inline bool step_pass(const Step& s) {
	return step_label_only(s) ? is_pass_label(s.label) : (s.kind == OptKind::Pass || s.kind == OptKind::No);
}
// The step is option kind `k` (or, label only, starts with `prefix`).
inline bool step_is(const Step& s, OptKind k, const char* prefix) {
	return step_label_only(s) ? s.label.rfind(prefix, 0) == 0 : s.kind == k;
}
inline bool step_phase(const Step& s) {
	return step_is(s, OptKind::ToBattle, "Go to ") || step_is(s, OptKind::ToMain2, "Go to ") || step_is(s, OptKind::ToEnd, "Go to ");
}
inline bool step_set(const Step& s) { return step_is(s, OptKind::MSet, "Set ") || step_is(s, OptKind::SSet, "Set "); }

// HINTMSG_* ids of the rules core's selections (CardScripts constant.lua).
constexpr uint64_t kHintFusionMaterial = 511, kHintSynchroMaterial = 512, kHintXyzMaterial = 513, kHintLinkMaterial = 533;
// A selection of material that has to be face-up on the field (Synchro, Xyz, Link).
inline bool face_up_material_hint(uint64_t hint) {
	const uint64_t h = hint & 0xffffffffu;
	return h == kHintSynchroMaterial || h == kHintXyzMaterial || h == kHintLinkMaterial;
}

struct Trajectory {
	size_t root = 0;                          // index into the RootState list
	std::vector<std::vector<uint8_t>> responses;  // after the root's history
	std::vector<Step> steps;
	double reward = 0;
};

// What deck guides say about playing a deck (from the app's guide videos): its starters and
// extenders, the cards to search first, and the cards to keep (not to spend as cost or
// material). It biases the searching player's playout prior; the search can still go elsewhere.
struct CardPriorities {
	std::vector<uint32_t> starters;      // script ids
	std::vector<uint32_t> extenders;
	std::vector<uint32_t> search_first;  // best first
	std::vector<uint32_t> protect;
	// Bridge cards (reach.h): they take the deck into another of its archetypes. Their plays are
	// tried first, they are searched before others and kept rather than spent.
	std::vector<uint32_t> bridges;       // strongest first
	bool empty() const {
		return starters.empty() && extenders.empty() && search_first.empty() && protect.empty() && bridges.empty();
	}
	// The playout prior's multiplier for one of the player's own options.
	double factor(const Decision& d, const Option& o, bool own_turn) const;
};

struct SearchConfig {
	int iterations = 4000;
	double seconds = 30;
	int threads = 0;              // 0 = hardware concurrency
	int horizon_turns = 1;        // stop when this many new turns have started
	double exploration = 0.6;
	double prior_bias = 0.25;     // weight of the playout policy as a fading bonus in UCB
	double max_blend = 0.5;       // share of the best-line value (vs the average) in UCB
	int max_rollout_steps = 600;
	int keep_trajectories = 6;    // best trajectories kept per first move
	const std::atomic<bool>* cancel = nullptr;  // set to true to stop early (results so far are kept)
	// Combo pieces to try (pieces.h): in `guided_share` of the iterations the searching player
	// is steered along a plan chained from these pieces, which the search then improves on.
	std::shared_ptr<const PieceGuide> guide;
	// Choices players make in replays that the engine doesn't understand yet (explain.h): inside
	// the effect of `action` (script id), choose `choose`. Strongly preferred for the searching player.
	struct Imitation {
		uint32_t action = 0, choose = 0;
	};
	std::vector<Imitation> imitate;
	double guided_share = 0.7;
	// Learned move policy (policy.h): multiplies the playout prior of every option.
	std::shared_ptr<const Policy> policy;
	// Deck-guide advice for the searching player (see CardPriorities).
	std::shared_ptr<const CardPriorities> priorities;
	uint64_t seed = 0;  // mixed into the playouts' random numbers (independent restarts)
};

struct MoveStats {
	std::string label;
	int visits = 0;
	double mean = 0;
	std::vector<Trajectory> best;  // best complete trajectories through this move
};

struct SearchOutput {
	std::vector<MoveStats> moves;     // answers to the root decision, most visited first
	std::vector<MoveStats> my_moves;  // grouped by the searching player's first real action, most played first
	int iterations = 0;
	double seconds = 0;
	int failures = 0;
	uint8_t root_player = 0;
	DecisionType root_type = DecisionType::None;
};

// One way to start the turn, judged against the opponent's hand traps (Searcher::check_openers).
struct HandTrapHit {
	uint32_t code = 0;    // the hand trap (script id)
	double chance = 0;    // that it is the one they hold (the shares add up to the chance of any)
	double damage = 0;    // the end of turn lost to its worst hit
	std::string where;    // the step it hits worst ("" if it never can)
	size_t at = 0;        // how many of the line's steps `me` had played when it hit there
	std::vector<Step> reply;  // `me`'s best play after that hit, when a search found one (the switch line)
};
// A way to start the turn (Searcher::list_openers): `me`'s first play, open now or, past this
// window, in Main Phase 1.
struct OpenerStart {
	std::string label;
	Trajectory prefix;  // from the root up to and including the play
	double prior = 0;   // the playout prior's weight for it
};
struct OpenerCheck {
	std::string label;    // the first play
	Trajectory line;      // the line planned from it, the opponent passing (on roots[line.root])
	double clean = 0;     // that line's end of turn
	double held = 0;      // the end of turn counting the hand traps
	std::vector<HandTrapHit> hits;
};

class Searcher {
public:
	Searcher(const CardDB& db, ScriptCache& scripts, const Evaluator& eval, std::vector<uint32_t> declare_pool);
	// `me` maximises; the other side minimises (adversarial on open information).
	SearchOutput run(const std::vector<RootState>& roots, uint8_t me, const SearchConfig& cfg,
	                 const std::function<void(int, double)>& progress = {});
	// Moves `player`'s Set actions in `t` to the end of their Main Phase, if the reordered line
	// replays and scores at least as well. Returns true when `t` was changed.
	// Also drops Battle Phases that pass straight to Main Phase 2.
	bool defer_sets(const RootState& root, Trajectory& t, uint8_t player, int horizon_turns);
	// Removes Normal Summons / monster Sets that add nothing (the line scores as well without
	// them), e.g. summoning a hand trap with no use for the body.
	bool drop_idle_summons(const RootState& root, Trajectory& t, uint8_t player, int horizon_turns);
	// Moves each Normal Summon (and monster Set) to the latest point of its Main Phase where the
	// line still works as well: just before the first action that needs that monster.
	bool defer_summons(const RootState& root, Trajectory& t, uint8_t player, int horizon_turns);
	// Replays t.steps by their labels from `root`, filling in responses and reward. Fails if a
	// step is no longer available or the result scores below `min_reward`.
	// With `lenient`, chain windows the steps don't answer are passed, and a "__decline__" step
	// takes the decision's pass / "no" answer.
	// With `book` too (an opening book's line: built with filler drawn from the deck's non-engine cards,
	// a different hand each build), a play of a non-engine card this hand doesn't have is skipped with its
	// choices,
	// and so is an optional effect ("Yes: ...") that isn't asked; an effect asked the other way (a chain
	// choice for a "Yes" step, or the reverse: two effects triggering together) is taken that way.
	bool replay_labels(const RootState& root, Trajectory& t, uint8_t player, int horizon_turns, double min_reward,
	                   bool lenient = false, bool book = false);
	// Removes `player`'s optional responses (chain activations, "use this effect?" yes) that add
	// nothing: the line scores as well holding the card, e.g. a hand trap on your own card or
	// on a monster that has already done its job. Holding the card keeps it for a better time.
	bool drop_idle_responses(const RootState& root, Trajectory& t, uint8_t player, int horizon_turns);
	// The turn planner. Improves a whole line of `me`'s turn: at each of `me`'s choices in it, every
	// other answer is tried, the rest of the turn played (first along the line's own later steps,
	// then also freely), and a line that ends better replaces it. The other player passes where it
	// can (the bot plans again when they interrupt). Stops after `seconds`. True if `t` changed.
	// The puzzle: `arrangements` (combo pieces put in an order, PieceGuide::arrangements) are each
	// played the same way first, for up to `arrange_seconds`; the best of them and the line is where
	// the improving starts.
	// `keep_steps`: the line's first steps are kept as they are (an opener being judged).
	bool improve_line(const RootState& root, Trajectory& t, uint8_t me, const SearchConfig& cfg, double seconds,
	                  const std::vector<std::vector<std::string>>* arrangements = nullptr, double arrange_seconds = 0,
	                  size_t keep_steps = 0);
	// Takes out `player`'s Main Phase plays that do nothing for the end of the turn (the line scores
	// as well without them): an effect activated just because it can be, a Link Summon that leads
	// nowhere, a Normal Spell set for no reason. True if `t` changed.
	bool drop_idle_plays(const RootState& root, Trajectory& t, uint8_t player, int horizon_turns);
	// After the horizon's last turn: the next turn's Draw and Standby Phase, played out (its turn
	// player only passes and draws; the other player uses its optional effects: Angelechy Endgame
	// Problem's draw, Opening to e4 placing its cards), so the board is scored as their Main Phase 1
	// starts. Responses are appended to `out` if given.
	void run_out(Duel& d, uint32_t last_turn, std::vector<std::vector<uint8_t>>* out = nullptr) const;
	// The turn goal from turn 2 on: a line that wins this turn. Playouts from the roots that look
	// for it (board breakers, the Battle Phase, attacks first; the opponent passes), for up to
	// `seconds`. Found: true, the shortest winning line in `out`.
	bool seek_lethal(const std::vector<RootState>& roots, uint8_t me, const SearchConfig& cfg, double seconds, Trajectory& out);
	// How often `t` still wins when the opponent answers: replayed on every root (each a guess of
	// their hidden cards), `me` following its steps, the opponent playing its interruptions as
	// the playouts do; `samples` games per root. The share won (0..1).
	// `value` (if given): the line's average score over those games (a win 1, a loss 0, else the
	// board when the turn ends): what the line is worth when the opponent answers.
	double win_rate(const std::vector<RootState>& roots, const Trajectory& t, uint8_t me, const SearchConfig& cfg, int samples,
	                double* value = nullptr);
	// Replays a trajectory and returns the board where it stopped.
	bool final_board(const RootState& root, const Trajectory& t, Board& out, Duel** keep = nullptr);
	// How the ways to start the turn hold up against the opponent's hand traps (openers.cpp).
	// Each opener (`me`'s first play of the turn: one from `seeds`, the search's lines, or one of
	// the plays open now or in Main Phase 1) gets a line planned with the opponent passing. Then each
	// hand trap the opponent may hold (from their hands in `roots`) hits that line where it hurts
	// most, and `me` plays on as well as it can. An opener's score: its clean end of turn, less each
	// hand trap's damage times the chance they hold it. Best first; empty when no sampled hand holds a
	// hand trap, or there is only one opener.
	std::vector<OpenerStart> list_openers(const RootState& root, uint8_t me, const SearchConfig& cfg);
	// The best line of the turn after `line`'s first `keep` steps (an opener), for up to `seconds`:
	// searches from just after them (`restarts` independent ones, the best kept), then the planner,
	// those steps kept. `line` keeps its own steps if they end better. False if nothing was found.
	bool plan_opener(const RootState& root, Trajectory& line, size_t keep, uint8_t me, const SearchConfig& cfg, double seconds,
	                 int restarts = 2);
	std::vector<OpenerCheck> check_openers(const std::vector<RootState>& roots, uint8_t me, const SearchConfig& cfg,
	                                       const std::vector<Trajectory>& seeds, double seconds, int max_openers = 5);

private:
	// The playout prior for `o` (policy, priorities, the selection rules), as the planner uses it.
	double option_weight(const Duel& duel, const Decision& dd, const Option& o, uint8_t me, const SearchConfig& cfg,
	                     int steps_this_turn) const;
	// One game from `d` to the end of the turn (or of the duel): `me` along `rest` where it can
	// (from `at`), else by the prior (times the lethal boosts with `lethal`); the other player
	// passes (`opp_passes`) or plays by the prior. Appends to `out`; returns false on a rules error.
	bool play_out(Duel& d, Trajectory& out, uint8_t me, const SearchConfig& cfg, uint32_t last_turn, const std::vector<Step>* rest,
	              size_t at, bool lethal, bool opp_passes, std::mt19937_64& rng) const;
	const CardDB& db_;
	ScriptCache& scripts_;
	const Evaluator& eval_;
	std::vector<uint32_t> pool_;
};

// Prior weight of an option in the playout policy (also the Easy bot's move choice).
double playout_weight(const Decision& d, const Option& o, uint8_t turn_player, int steps_this_turn);

// Labels of the non-trivial steps a player took, merged into readable lines.
// Steps by `player` are written plainly, the other side's with `other_prefix`.
std::vector<std::string> describe(const Trajectory& t, uint8_t player, bool include_other = false,
                                  const std::string& other_prefix = "Opp: ");
// The first non-trivial action `player` takes in a trajectory ("Pass" if none).
// The player went to the End Phase, the other player answered in that window and play went back to
// the Main Phase, where the player played on: a line that needs the opponent to waste a card (10 Dec:
// Lucina's "Go to End Phase" line, Mulcharmy Fuwalos chained to the phase change). Not an opener.
// Sets (10 Dec, Filippo): a Spell the player could activate from the hand now is seldom Set to be
// activated later (a Set card can be destroyed first; Quick-Plays, which can't be activated the turn
// they are Set, are left alone), and Sets come after the other plays (a draw or a search changes what
// is worth Setting and which zones are free): the playout prior's factor for an option.
double set_order_factor(const CardDB& db, const Decision& dec, const Option& o);
// A Spell (not a Quick-Play) Set from the hand and activated later in the line: activating it from
// the hand does the same without the risk.
bool set_then_activated(const Trajectory& t, uint8_t player, const CardDB& db);
bool bounced_back(const Trajectory& t, uint8_t player);
std::string first_action(const Trajectory& t, uint8_t player);
// The player's first action in the line ends the turn (or the line has none).
bool ends_turn(const Trajectory& t, uint8_t player);

}  // namespace ygoe
