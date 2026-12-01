// Static evaluation of a position, tuned to the opponent's deck profile.
#pragma once
#include <mutex>
#include <string>
#include <unordered_map>
#include <memory>
#include <vector>

#include "duel.h"
#include "profile.h"

namespace ygoe {

struct BoardNote {
	uint8_t player = 0;
	uint32_t code = 0;
	std::string where;
	std::string what;
	double value = 0;
};

struct Evaluation {
	double score = 0;            // reward for `me`, 0..1
	double raw = 0;              // value(me) - value(opp)
	double value[2] = {0, 0};
	std::vector<BoardNote> notes;  // interruptions each side holds, best first
};

class Evaluator {
public:
	Evaluator(const CardDB& db, const Deck& deck0, const Deck& deck1);
	// `next_player` is who takes the next turn; the other side's interruptions are what count.
	Evaluation evaluate(const Board& b, uint8_t me, uint8_t next_player, bool ended = false, int winner = -1,
	                    bool want_notes = false) const;
	const DeckProfile& profile(uint8_t p) const { return profile_[p]; }
	// The numbers the learned value network reads (valuenet.h), from `me`'s side: 22 per player
	// (yours first) and 4 about the turn. `value` are the hand-written values of both players.
	static constexpr size_t kFeatures = 48;
	std::vector<float> features(const Board& b, uint8_t me, uint8_t next, const double value[2]) const;
	// The value network's card features (B1, valuenet.h): every card of the position by whose it
	// is (me / the other player), where it is (hand, face-up or face-down monster, face-up or
	// face-down Spell/Trap, GY, banished) and its card, once alone and once with the archetype of
	// the deck it faces: ids in [0, kCardFeatureDim). A card in two features: one learned for every
	// matchup, one for this matchup. Also, for the next turn: each monster in the hand that needs
	// tributes, ready or waiting for them, by its ATK.
	static constexpr uint32_t kCardFeatureDim = 1u << 18;
	std::vector<uint32_t> card_ids(const Board& b, uint8_t me) const;
	// The learned correction (default: the CardDB's network, if any). Null: none.
	void set_value_net(std::shared_ptr<const class ValueNet> n) { net_ = std::move(n); }
	// Settings kept by the arena (eval_params.h); default: the card database's.
	void set_params(std::shared_ptr<const struct EvalParams> p) { params_ = std::move(p); }
	// The measured matchup value of a hand trap in p's hand (data/nonengine_values.json, weighted by
	// its games), before EvalParams::hand_trap_prior: 0 when not measured.
	double measured_hand_trap(uint8_t p, uint32_t code) const;
	const std::shared_ptr<const class ValueNet>& value_net() const { return net_; }
	// Replaces what a side is assumed to rely on (e.g. generic_profile() for deck-neutral scores).
	void set_profile(uint8_t p, const DeckProfile& prof) { profile_[p] = prof; }
	const CardRole& role(uint8_t owner, uint32_t code) const;
	// The effects of `code` (a monster of player p) can't be activated from `loc`: a lasting lock on
	// p (a Dominus from the hand: its Attribute, or the hand/GY/banishment). A hand trap locked like
	// that is just a monster.
	bool effect_locked(const Board& b, uint8_t p, uint32_t code, uint32_t loc) const;
	bool effect_locked(const std::vector<uint64_t>& hints, uint32_t code, uint32_t loc) const;
	// THE check of "a hand trap that can still be used from `loc`" (hand trap by role, effect not
	// locked): the evaluator, the search's move weights, the playouts and the Easy bot all ask
	// this, so a locked hand trap is a plain monster everywhere.
	bool usable_hand_trap(const Board& b, uint8_t p, uint32_t code, uint32_t loc) const {
		return usable_hand_trap(b.hints[p & 1], p, code, loc);
	}
	bool usable_hand_trap(const std::vector<uint64_t>& hints, uint8_t p, uint32_t code, uint32_t loc) const {
		return code && role(p, code).hand_trap && !effect_locked(hints, code, loc);
	}
	// A grind deck (LiveDuel::set_guide): from turn 2 on, each card it has (hand and field) is worth `w` more.
	void set_grind(uint8_t p, double w) { grind_[p & 1] = w; }

private:
	std::shared_ptr<const struct EvalParams> params_;
	uint16_t arch_[2] = {0, 0};  // the decks' archetypes (nonengine.h archetype_key)
	std::unordered_map<uint32_t, double> ht_measured_[2];  // script id -> measured delta x confidence
	const CardDB& db_;
	DeckProfile profile_[2];
	std::vector<uint16_t> sets_[2];
	// Effect monsters in each deck (Main + Extra) by attribute bit, for lasting locks.
	int effect_monsters_[2] = {0, 0};
	int by_attribute_[2][8] = {};
	// Attributes whose monster effects a hint locks (0 if the hint is not such a lock).
	uint32_t locked_attributes(uint64_t hint) const;
	mutable std::unordered_map<uint64_t, uint32_t> lock_cache_;
	mutable std::mutex mu_;
	mutable std::unordered_map<uint32_t, CardRole> roles_[2];
	double column_threat_[2] = {0, 0};
	double grind_[2] = {0, 0};
	// The deck puts its own cards in its Spell & Trap Zone ("place ... in your Spell & Trap Zone as
	// a face-up Continuous Spell": Angelechy Synchros): a zone used by a Set card is missed.
	bool fills_st_zones_[2] = {false, false};
	std::shared_ptr<const class ValueNet> net_;  // chance each deck opens with a column interruption (Imperm)
};

}  // namespace ygoe
