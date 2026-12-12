// A duel played one decision at a time: by a person (the app's duel screen) or by the bot.
#pragma once
#include <atomic>
#include <functional>
#include <map>
#include <memory>
#include <random>
#include <string>
#include <vector>

#include "deck.h"
#include "duel.h"
#include "evaluate.h"
#include "guess.h"
#include "search.h"
#include "book.h"

namespace ygoe {

enum class BotLevel { Easy, Normal, Strong };

namespace json { class Value; }
// A saved simulator duel (the app's replay file, or LiveDuel::setup_json()): its setup.
bool setup_from_json(const json::Value& v, DuelSetup& out, std::string* error = nullptr);
std::string hex(const std::vector<uint8_t>& bytes);
// A setup as JSON (seed, flags, both players' Decks in order, hands, placed cards).
std::string setup_to_json(const DuelSetup& setup);

// One step of a replay: an answer to the core's decision, or (a YGO Omega replay rebuilt by the
// follower, follow.h) cards put on top of a player's Deck so the recorded draws come in order.
struct ReplayStep {
	bool top = false;
	uint8_t player = 0;
	std::vector<uint32_t> codes;   // top: the cards, first drawn first
	std::vector<uint8_t> answer;   // otherwise
};
// A replay's "responses": hex strings (answers) and {"top":player,"codes":[...]} objects.
bool replay_steps_from_json(const json::Value& v, std::vector<ReplayStep>& out, std::string* error = nullptr);
std::string replay_steps_json(const std::vector<ReplayStep>& steps);
bool unhex(const std::string& s, std::vector<uint8_t>& out);

class LiveDuel {
public:
	// The other player's Main Deck cards `me` has seen: on the field face-up, in the GY or
	// banished, and the hand cards it knows (script id -> copies).
	std::map<uint32_t, int> seen_cards(uint8_t me) const;
	// What `me` makes of the other player's deck from those (guess.h); empty without a library.
	DeckGuess deck_guess(uint8_t me) const;
	// The decks the bots guess from (default: the CardDB's). Null: they draw the other player's
	// unseen cards from their real list.
	void set_deck_library(std::shared_ptr<const DeckLibrary> lib) { library_ = std::move(lib); library_set_ = true; }
	// Player 0 goes first. Both players start with 5 random cards from their deck.
	LiveDuel(const CardDB& db, ScriptCache& scripts, const Deck& deck0, const Deck& deck1, uint64_t seed);
	// A duel from a given position (a board taken from a real game): `sc` holds both decks,
	// hands, the cards on the field / in the GY / banished and LP, player 0 being the one whose
	// turn it is. `flags` are the rules core's duel flags (0: Master Rule 5); a position from
	// later in a game needs DUEL_ATTACK_FIRST_TURN so the turn player can attack.
	LiveDuel(const CardDB& db, ScriptCache& scripts, const Scenario& sc, uint64_t flags);
	// A saved simulator duel (setup_from_json) played up to its first `answers.size()` answers,
	// to ask the bot what it would do there (tests, simreplay --bot). ok() is false if an
	// answer isn't legal any more.
	LiveDuel(const CardDB& db, ScriptCache& scripts, const DuelSetup& setup, const std::vector<std::vector<uint8_t>>& answers);
	// The player a person controls (-1 = none). Their zone choices are asked, not answered automatically.
	void set_human(int player) {
		human_ = player;
		if(duel_)
			duel_->set_every_zone_for(player);
	}
	bool ok() const { return ok_; }
	const std::string& error() const { return error_; }

	// The whole visible state as JSON (both hands included; the app hides what it should).
	// Log lines produced since the previous call are included once.
	std::string state_json();
	// Answers the current decision with option `index`. False if it is not a legal answer.
	// A person's Card / Tribute / Sum selection can also be made card by card (state_json's
	// "pick"): kPickToggle + k picks or unpicks its card k, kPickConfirm answers with the cards
	// picked (when they make a legal selection), kPickClear unpicks them all.
	bool respond(size_t index);
	static constexpr size_t kPickToggle = 1000000, kPickConfirm = 2000000, kPickClear = 2000001;
	// Lets the bot answer the current decision. Returns the chosen label ("" if nothing to do).
	std::string bot_move(BotLevel level);
	void cancel() { cancel_ = true; }
	// Combo pieces for a player's bot (from that deck's reference boards), see pieces.h.
	// The deck's plan read from them (PieceGuide::plan): a grind deck values the cards it keeps.
	void set_guide(int player, std::shared_ptr<const PieceGuide> g);
	// The deck's opening book (book.h): going first, the bot plays the book's line for its hand when
	// one still works on the real position (YGOE_NO_BOOK=1: never).
	void set_book(int player, std::shared_ptr<const OpeningBook> b) { books_[player & 1] = std::move(b); }
	// Answer the opponent's first plays with a non-engine card unless the search rates it clearly
	// worse (12 Dec: off until the arena measures it, ygoe-cli arena --early-answer).
	void set_early_answer(int player, bool on) { early_answer_[player & 1] = on; }
	// Learned move policy (policy.h) for both bots' searches.
	void set_policy(std::shared_ptr<const class Policy> p) { policies_[0] = policies_[1] = std::move(p); }
	// One player's bot only (two bots with different policies, to compare them).
	void set_policy(int player, std::shared_ptr<const class Policy> p) { policies_[player & 1] = std::move(p); }
	// Exploration for self-play: in each player's first `moves` Main / Battle Phase decisions
	// the bot plays, with probability `p`, another well-explored move instead of its best one
	// (so the games don't all follow the same lines).
	void set_exploration(double p, int moves) {
		explore_p_ = p;
		explore_moves_ = moves;
	}
	// Called after every search a bot makes, with the decision and what the search found (the
	// visits of each answer), before the move is chosen. Self-play uses it to train the policy.
	using SearchHook = std::function<void(const Decision&, const SearchOutput&)>;
	void set_search_hook(SearchHook h) { search_hook_ = std::move(h); }
	// Non-engine timing (nonengine.h) for a player's bot: unset, the card database's. Null: none.
	void set_nonengine_timing(int player, std::shared_ptr<const class NeTiming> t) {
		ne_timing_[player & 1] = std::move(t);
		ne_timing_set_[player & 1] = true;
	}
	// Self-play: at each chance to use a non-engine card on the opponent's play, the bot's choice
	// is turned around with probability `p` (so both choices are seen), and the hook gets the
	// situation's features (nonengine.h) and whether the card was used.
	using NonEngineHook = std::function<void(uint8_t player, const std::vector<float>& features, bool used)>;
	void set_nonengine_exploration(double p, NonEngineHook h) {
		ne_explore_ = p;
		ne_hook_ = std::move(h);
	}
	// What the move policy sees at the current decision (policy.h).
	int steps_this_turn() const { return steps_this_turn_; }
	// A player's learned value network (valuenet.h): their bot's evaluation uses it. Unset: the
	// card database's (data/value_net.json), if any. Set null explicitly for none.
	void set_value_net(int player, std::shared_ptr<const class ValueNet> n) {
		nets_[player & 1] = std::move(n);
		net_set_[player & 1] = true;
	}
	// A player's evaluator settings (eval_params.h). Unset: the card database's.
	void set_eval_params(int player, std::shared_ptr<const struct EvalParams> p) {
		params_[player & 1] = std::move(p);
		params_set_[player & 1] = true;
	}
	// The search budget of a bot decision (0: the level's own). Self-play uses less to play more games.
	void set_iterations(int n) { iterations_ = n; }
	// Search threads (0: the default, every core up to 8).
	void set_threads(int n) { threads_ = n; }
	const class Evaluator& evaluator() const { return *eval_; }
	// What is known about a player's deck from past games (replays): the cards where it is
	// usually stopped, and how many plays it makes in a turn. The other bot uses it to time its
	// interruptions: on a choke point, or straight away when it holds as many interruptions as
	// that deck has plays left.
	struct DeckKnowledge {
		std::vector<uint32_t> chokes;  // script ids
		double plays = 0;              // average activations in one of its turns; 0 = unknown
	};
	void set_knowledge(int player, DeckKnowledge k) { knowledge_[player & 1] = std::move(k); }
	// Choices players make in replays that the engine doesn't understand yet, for a player's bot
	// (SearchConfig::imitate): followed unless its search finds something clearly better.
	void set_imitate(int player, std::vector<SearchConfig::Imitation> v) { imitate_[player & 1] = std::move(v); }
	// Deck-guide advice for a player's bot (SearchConfig::priorities), or null.
	void set_priorities(int player, std::shared_ptr<const CardPriorities> p) { priorities_[player & 1] = std::move(p); }

	const Duel& duel() const { return *duel_; }
	// The bot's rules on top of its search and plan, each named. A rule that changes the move
	// counts in rule_counts() and, with YGOE_RULES=1, prints "rule <name>: <from> -> <to>" (the
	// tests check them by name):
	//   open-field-attack      Battle Phase, nothing on the other field: the strongest attacker
	//                          attacks directly (no search)
	//   later-play-first       a planned Set or Normal Summon waits while the plan's next other
	//                          play of this Main Phase can be made now
	//   end-phase-to-battle    ending Main Phase 1 with a monster that can attack: Battle Phase first
	//   battle-needs-attacker  to the Battle Phase with nothing that can attack: the best other play
	//   hand-trap-beater       a hand trap summoned to attack: only if clearly better than keeping it
	//   hand-trap-body         a hand trap summoned for no Synchro/Xyz/Link: kept, or Set for a body
	//   response-margin        a card used in a chain window only for a clear gain over passing
	//                          (more for a hand card, a Dominus lock, nothing to answer)
	//   imitate                a choice players make that the engine doesn't understand yet
	//   quiet-window-pass      nothing on the chain and the move policy 90% sure to pass: passed
	//                          without a search (otherwise a quarter of the search)
	//   set-negation-first     going to the End Phase with a negating Trap it could Set: Set first
	//   evil-box-timing        Evil Box held outside the End Phase / the opponent's Draw or Standby
	//                          Phase, or with no Toon World the Perfect World of its own in the GY
	//   evil-box-target        Evil Box places its owner's Toon World the Perfect World from the GY
	//   draw-phase-first       a search in its own Draw or Standby Phase made unless clearly worse
	//                          (plays around Droll & Lock Bird)
	// (Ghost Ogre on Perfect Toon World's search and Veiler/Impermanence while it's face-up change
	// response-margin's margin.) The last five come from Filippo's notes on 3 Dec.
	const std::map<std::string, int>& rule_counts() const { return rule_counts_; }
	// The engine's valuation of every answer to the current decision: a short search from the
	// deciding player's view (the other player's hidden cards guessed `guesses` times), no plan,
	// no other rules. For judging real players' moves (human.h).
	SearchOutput value_moves(int iterations, double seconds, int guesses);
	// For saving the duel as a replay: how it was set up (decks in order, hands, seed) and the
	// answers given so far, hex. state_json() carries the setup once and each new answer once.
	std::string setup_json() const;
	const std::vector<std::vector<uint8_t>>& history() const { return history_; }
	// A replay's position for watching it: the first `upto` steps applied (the core's answers as
	// recorded, nothing resolved on top), the log and moves only of the last one. ok() false when
	// a step can't be applied any more (the engine plays it differently now).
	LiveDuel(const CardDB& db, ScriptCache& scripts, const DuelSetup& setup, const std::vector<ReplayStep>& steps, size_t upto);
	size_t replay_at() const { return replay_at_; }
	// One more step of a replay (false: it can't be played any more).
	bool apply_step(const ReplayStep& st);
	size_t replay_of() const { return replay_of_; }

private:
	void begin(const Deck& d0, const Deck& d1);
	bool respond_internal(size_t index);
	bool respond_option(const Option& opt);
	void auto_resolve();
	int choose(BotLevel level);
	// The plan's next non-Set, non-Normal-Summon play available now, when plan_[at] is one of those (-1: none).
	int later_play(const Decision& d, size_t at) const;
	// Moves the plan's next Main Phase play `label` (after `at`) to `at`. False if not in the plan.
	bool bring_forward(const std::string& label, size_t at);
	// At the end of Main Phase 1: the Battle Phase option when a monster can attack through (-1: none).
	int battle_instead(const Decision& d) const;
	// Rules from Filippo's notes (live.cpp): whether `player` has `code` in the GY / face-up on the
	// field; the Set of a negating Trap to make before going to the End Phase (-1: none); whether an
	// option is a search to make in its own Draw or Standby Phase (plays around Droll & Lock Bird).
	bool gy_has(uint8_t player, uint32_t code) const;
	bool face_up(uint8_t player, uint32_t code) const;
	int set_before_end(const Decision& d) const;
	bool draw_phase_search(const Decision& d, const Option& o) const;
	// Roots for the bot's search that hide what it can't see: in each, the other player's hand
	// cards it doesn't know (drawn, never shown) are swapped with random cards of their Deck,
	// and both Decks are shuffled (DuelSetup::Hidden, applied after the history's replay).
	std::vector<RootState> hidden_roots(uint8_t me, int samples);
	// Updates known_ after a response (hand cards drawn are hidden, the rest was seen).
	void track_knowledge();
	// `label` Normal Summons a hand trap that no later step of `line` (from `from`) uses.
	// What a hand trap's Normal Summon (`label`) is for in `line` (from `from`): material or locked
	// or not a hand trap (fine), attacking (a beater), or nothing (unused).
	enum { kSummonFine, kSummonBeater, kSummonUnused };
	int summon_use(const Decision& d, const std::string& label, const std::vector<Step>& line, size_t from) const;
	bool unused_summon(const Decision& d, const std::string& label, const std::vector<Step>& line, size_t from) const;
	// "Set <hand trap>" (a monster Set face-down)
	bool hand_trap_set(const Decision& d, const std::string& label) const;
	// `p` has a face-up card that can still do something this turn (worth negating).
	bool live_target(uint8_t p) const;
	// `p` has a face-up card with a lasting effect (a lock, a continuous effect): nothing to wait for,
	// it can only be negated while it is there.
	bool lasting_target(uint8_t p) const;
	// Per player: their deck can take its own monster off the field as a Quick Effect (Elfnote
	// Regina sending a face-up Elfnote as cost), so a negate that waits for the activation can be
	// dodged: then it is used before.
	bool dodges_[2] = {false, false};
	std::string card_json(uint32_t code) const;

	const CardDB& db_;
	ScriptCache& scripts_;
	Scenario sc_;
	DuelSetup setup_;
	std::unique_ptr<Duel> duel_;
	std::unique_ptr<Evaluator> eval_;
	std::shared_ptr<const class ValueNet> nets_[2];
	bool net_set_[2] = {false, false};
	int iterations_ = 0;
	int threads_ = 0;
	std::unique_ptr<Searcher> searcher_;
	std::vector<std::vector<uint8_t>> history_;
	size_t replay_at_ = 0, replay_of_ = 0;  // watching a replay: steps applied, steps in all
	void drop_events();
	bool setup_sent_ = false;
	size_t history_sent_ = 0;
	std::vector<std::string> log_;
	int human_ = -1;
	std::vector<uint32_t> picked_;  // a person's selection so far (respond: kPickToggle)
	std::vector<int8_t> log_players_;
	std::vector<Duel::Move> moves_;
	std::vector<Duel::Activation> activations_;
	std::vector<Duel::Pick> picks_;
	std::string last_move_;
	// The bot's current plan: the expected sequence of decision labels (both players).
	std::vector<Step> plan_;
	size_t plan_pos_ = 0;
	// Whose plan it is. The plan also holds the moves that bot expected from the other side
	// (often random playout moves); those only track whether play still follows it and are
	// never played for the other side's bot.
	int plan_player_ = -1;
	// The other bot's plan while this one decides (two bots, one each): swapped in by choose().
	std::vector<Step> other_plan_;
	size_t other_pos_ = 0;
	int other_player_ = -1;
	std::shared_ptr<const PieceGuide> guides_[2];
	std::shared_ptr<const OpeningBook> books_[2];
	bool early_answer_[2] = {false, false};
	// The book line being played (its hand traps' switch lines), the turn it was taken in, and the
	// switch line just taken (the opponent's own choices after their hand trap don't end it).
	BookLine book_line_;
	int book_player_ = -1;
	uint32_t book_turn_ = 0;
	bool book_reply_armed_ = false;
	std::shared_ptr<const class Policy> policies_[2];
	double explore_p_ = 0;
	int explore_moves_ = 0;
	int explored_[2] = {0, 0};  // Main / Battle Phase searches made so far, per player
	SearchHook search_hook_;
	std::shared_ptr<const class NeTiming> ne_timing_[2];
	bool ne_timing_set_[2] = {false, false};
	double ne_explore_ = 0;
	NonEngineHook ne_hook_;
	int steps_this_turn_ = 0;
	std::shared_ptr<const struct EvalParams> params_[2];
	std::map<std::string, int> rule_counts_;
	void rule(const char* name, const std::string& from, const std::string& to);
	bool params_set_[2] = {false, false};
	uint32_t steps_turn_ = 0;
	DeckKnowledge knowledge_[2];
	std::shared_ptr<const CardPriorities> priorities_[2];
	std::vector<SearchConfig::Imitation> imitate_[2];
	uint32_t last_action_[2] = {0, 0};  // the last card each player activated or summoned
	// The turn each player last made a real play in (Summon, Set, activation), and the turn its
	// openers were last judged against the opponent's hand traps (openers.cpp): once a turn, before
	// its first play.
	uint32_t acted_turn_[2] = {0, 0}, opener_turn_[2] = {0, 0};
	// Cards in each player's hand that the other player knows (script id -> copies), and the
	// hand as it was at the last update.
	std::map<uint32_t, int> known_[2];
	std::shared_ptr<const DeckLibrary> library_;
	bool library_set_ = false;
	const DeckLibrary* library() const { return library_set_ ? library_.get() : db_.deck_library().get(); }
	std::map<uint32_t, int> last_hand_[2];
	std::mt19937_64 rng_;
	std::atomic<bool> cancel_{false};
	bool ok_ = false;
	bool replaying_ = false;
	// What was left of the bot's plan when play left it (a draw, a response it didn't expect):
	// tried again at the next search of that turn.
	std::vector<Step> stale_plan_;
	uint32_t stale_turn_ = 0;
	uint8_t stale_player_ = 0;
	std::string error_;
};

}  // namespace ygoe
