#include "search.h"
#include "workers.h"
#include <atomic>
#include "trigger.h"
#include "policy.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <chrono>
#include <cmath>
#include <deque>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <random>
#include <thread>

#include <pthread.h>

#include "ocgapi_constants.h"
#include "pieces.h"

namespace ygoe {

double hand_trap_summon_factor(const Evaluator& ev, const Duel& d, const Decision& dec, const Option& o) {
	if((o.kind != OptKind::Summon && o.kind != OptKind::MSet) || !ev.usable_hand_trap(d.player_hints(dec.player), dec.player, o.code, LOCATION_HAND))
		return 1.0;
	return o.kind == OptKind::Summon ? 0.01 : 0.1;
}

double set_order_factor(const CardDB& db, const Decision& dec, const Option& o) {
	if(dec.type != DecisionType::Idle || (o.kind != OptKind::SSet && o.kind != OptKind::MSet))
		return 1.0;
	double w = 1.0;
	if(o.kind == OptKind::SSet) {
		const CardInfo* c = db.get(o.code);
		if(c && (c->type & TYPE_SPELL) && !(c->type & TYPE_QUICKPLAY) &&
		   std::any_of(dec.options.begin(), dec.options.end(), [&](const Option& x) {
			   return x.kind == OptKind::Activate && x.loc == LOCATION_HAND && x.code == o.code;
		   }))
			w *= 0.02;
	}
	if(std::any_of(dec.options.begin(), dec.options.end(), [](const Option& x) {
		   return x.kind == OptKind::Summon || x.kind == OptKind::SpSummon || x.kind == OptKind::Activate;
	   }))
		w *= 0.3;
	return w;
}

bool set_then_activated(const Trajectory& t, uint8_t player, const CardDB& db) {
	std::vector<uint32_t> set;
	for(const auto& s : t.steps) {
		if(s.player != player || s.type != DecisionType::Idle)
			continue;
		if(s.kind == OptKind::SSet && s.loc == LOCATION_HAND) {
			const CardInfo* c = db.get(s.code);
			if(c && (c->type & TYPE_SPELL) && !(c->type & TYPE_QUICKPLAY))
				set.push_back(db.script_id(s.code));
		} else if(s.kind == OptKind::Activate && s.loc == LOCATION_SZONE &&
		          std::find(set.begin(), set.end(), db.script_id(s.code)) != set.end())
			return true;
	}
	return false;
}

Step make_step(const Decision& dec, const Option& o, bool answer) {
	Step s;
	s.player = dec.player;
	s.type = dec.type;
	s.label = o.label;
	s.minor = dec.minor;
	s.answer = answer;
	s.kind = o.kind;
	s.code = o.code;
	s.loc = o.loc;
	s.hint = dec.hint;
	s.picks = o.codes;
	if(s.picks.empty() && o.code && (o.kind == OptKind::Select || o.kind == OptKind::Choose))
		s.picks.push_back(o.code);
	return s;
}

namespace {
// (run_workers: workers.h)
constexpr unsigned MAX_DEFAULT_THREADS = 8;
}  // namespace


namespace {

struct Node;

struct Child {
	std::string key;
	std::string label;
	Node* node = nullptr;
	double W = 0;
	double hi = 0, lo = 1;  // best and worst reward seen through this child
	int N = 0;
	int avail = 0;
	bool bad = false;  // the core rejected this answer
};

struct Node {
	uint8_t player = 0;
	int N = 0;
	std::vector<Child> children;
	Child* find(const std::string& key) {
		for(auto& c : children)
			if(c.key == key)
				return &c;
		return nullptr;
	}
};

std::string key_of(const Option& o) {
	return o.label + "|" + std::to_string(static_cast<int>(o.kind)) + "|" + std::to_string(o.loc);
}

}  // namespace

double CardPriorities::factor(const Decision& d, const Option& o, bool own_turn) const {
	if(!o.code)
		return 1.0;
	auto has = [&](const std::vector<uint32_t>& v) { return std::find(v.begin(), v.end(), o.code) != v.end(); };
	switch(d.type) {
	case DecisionType::Idle:
		// Opening plays on one's own turn: starters first, then extenders.
		if(own_turn && (o.kind == OptKind::Activate || o.kind == OptKind::Summon || o.kind == OptKind::SpSummon) &&
		   (o.loc & LOCATION_HAND)) {
			if(has(starters))
				return 3.0;
			if(has(extenders))
				return 1.5;
		}
		// a bridge's play on one's own turn, from wherever it is (the Extra Deck, the GY...)
		if(own_turn && (o.kind == OptKind::Activate || o.kind == OptKind::Summon || o.kind == OptKind::SpSummon) && has(bridges))
			return 1.6;
		return 1.0;
	case DecisionType::Card:
	case DecisionType::UnselectCard: {
		// Taking a card from the Deck: the guide's search order, best first.
		if(o.loc & LOCATION_DECK) {
			for(size_t i = 0; i < search_first.size(); ++i)
				if(search_first[i] == o.code)
					return 1.0 + 3.0 * static_cast<double>(search_first.size() - i) / static_cast<double>(search_first.size());
			for(size_t i = 0; i < bridges.size(); ++i)
				if(bridges[i] == o.code)
					return 1.0 + 1.5 * static_cast<double>(bridges.size() - i) / static_cast<double>(bridges.size());
			return 1.0;
		}
		// Choosing a card in hand or on the field (cost, material, tribute): keep the key ones.
		if((o.loc & (LOCATION_HAND | LOCATION_ONFIELD)) && (has(protect) || has(bridges)))
			return has(protect) ? 0.3 : 0.5;
		return 1.0;
	}
	case DecisionType::Tribute:
		return (o.loc & (LOCATION_HAND | LOCATION_ONFIELD)) && has(protect) ? 0.3
		     : (o.loc & (LOCATION_HAND | LOCATION_ONFIELD)) && has(bridges) ? 0.5 : 1.0;
	default:
		return 1.0;
	}
}

namespace {

// Prior weights for the playout policy: favour developing plays on your own turn and
// holding responses unless they are clearly interrupts.
//
// Setting cards is held back while anything else can still be played: a card set early can
// be destroyed or banished during your own combo, and it takes a Spell/Trap Zone that a
// later effect may need (Angelechy places Extra Deck monsters there, Pendulum decks need the
// scales, Field Spells, Equip Spells...). Once only sets are left, they are played normally.
double policy_weight(const Decision& d, const Option& o, uint8_t turn_player, int steps_this_turn) {
	const bool own_turn = d.player == turn_player;
	switch(d.type) {
	case DecisionType::Place:
		// Zones: the first one offered is the safe default (apart from one's own cards in the column).
		return !d.options.empty() && &o == &d.options.front() ? 3.0 : 1.0;
	case DecisionType::Idle: {
		bool developing = false, can_set = false;
		for(const auto& other : d.options) {
			if(other.kind == OptKind::Activate || other.kind == OptKind::SpSummon || other.kind == OptKind::Summon)
				developing = true;
			if(other.kind == OptKind::SSet)
				can_set = true;
		}
		switch(o.kind) {
		case OptKind::Activate: return 5.0;
		case OptKind::SpSummon: return 4.0;
		case OptKind::Summon: return 3.0;
		case OptKind::SSet: return developing ? 0.05 : 2.0;
		case OptKind::MSet: return developing ? 0.03 : 0.3;
		case OptKind::Reposition: return 0.05;
		case OptKind::ToBattle: return developing ? 0.15 : 1.0;  // combo in Main Phase 1, then attack
		// Before ending the turn, set what can be set (ending is still possible, just tried later).
		case OptKind::ToEnd: return can_set ? 0.02 : developing ? 0.3 + 0.03 * steps_this_turn : 1.0;
		default: return 1.0;
		}
	}
	case DecisionType::Battle:
		switch(o.kind) {
		case OptKind::Attack: return 3.0;
		case OptKind::Activate: return 1.0;
		default: return 0.6;
		}
	case DecisionType::Chain:
		if(o.kind == OptKind::Pass)
			return own_turn ? 1.0 : 3.0;
		return own_turn ? 2.0 : 1.0;
	case DecisionType::EffectYesNo:
	case DecisionType::YesNo:
		return o.kind == OptKind::Yes ? 3.0 : 1.0;
	default:
		return 1.0;
	}
}

// `p` has a monster that could attack: face-up in Attack Position. Without one, a Battle Phase
// only detours to Main Phase 2 (and from there, the End Phase closes the turn early).
bool has_attacker(const Board& b, uint8_t p) {
	for(const auto& c : b.mzone[p & 1])
		if(c.code && (c.pos & POS_FACEUP_ATTACK))
			return true;
	return false;
}

// Battles in the imagined games, played the way players do (random attacks made a Kusanagi
// board, which attacks every monster for piercing damage, look harmless):
//  - a Battle Phase decision: attack directly when nothing blocks (the strongest first), else with
//    a monster that beats something; nothing to gain: SIZE_MAX (the usual weights decide);
//  - choosing what to attack: the strongest monster it beats, else the weakest;
//  - ending Main Phase 1 with an attacker that gets through: the Battle Phase instead.
// `picked` is what the weights chose; returns the index to play (SIZE_MAX: keep `picked`).
int stat_of(const CardView& c) {
	if(c.pos & POS_FACEDOWN)
		return 1500;
	return (c.pos & POS_ATTACK) ? c.atk : c.def;
}

size_t battle_pick(const Duel& duel, const Decision& dec, size_t picked) {
	if(dec.options.empty())
		return SIZE_MAX;
	const uint8_t me = dec.player, opp = static_cast<uint8_t>(1 - dec.player);
	auto board = [&] { return duel.board(); };
	if(dec.type == DecisionType::Battle && me == duel.turn_player()) {
		const Board b = board();
		int weakest = INT32_MAX;
		bool open = true;
		for(const auto& c : b.mzone[opp])
			if(c.code)
				open = false, weakest = std::min(weakest, stat_of(c));
		size_t best = SIZE_MAX;
		int best_atk = 0;
		for(size_t i = 0; i < dec.options.size(); ++i) {
			const Option& o = dec.options[i];
			if(o.kind != OptKind::Attack)
				continue;
			int atk = 0;
			for(const auto& c : b.mzone[me])
				if(c.code == o.code && (c.seq == o.seq || atk == 0))
					atk = c.atk;
			if(atk > best_atk && (open || atk > weakest))
				best = i, best_atk = atk;
		}
		return best;
	}
	if(dec.type == DecisionType::Card && dec.hint == 549) {  // HINTMSG_ATTACKTARGET
		const Board b = board();
		int atk = 0;  // the attacker: the strongest face-up Attack Position monster (close enough)
		for(const auto& c : b.mzone[duel.turn_player()])
			if(c.code && (c.pos & POS_FACEUP_ATTACK))
				atk = std::max(atk, c.atk);
		size_t beat = SIZE_MAX, low = SIZE_MAX;
		int beat_v = -1, low_v = INT32_MAX;
		for(size_t i = 0; i < dec.options.size(); ++i) {
			const Option& o = dec.options[i];
			int v = -1;
			for(const auto& c : b.mzone[1 - duel.turn_player()])
				if(c.code && c.code == o.code && (c.seq == o.seq || v < 0))
					v = stat_of(c);
			if(v < 0)
				continue;
			if(v < atk && v > beat_v)
				beat = i, beat_v = v;
			if(v < low_v)
				low = i, low_v = v;
		}
		return beat != SIZE_MAX ? beat : low;
	}
	if(dec.type == DecisionType::Idle && picked < dec.options.size() && dec.options[picked].kind == OptKind::ToEnd &&
	   me == duel.turn_player() && duel.phase() == PHASE_MAIN1) {
		size_t battle = SIZE_MAX;
		for(size_t i = 0; i < dec.options.size(); ++i)
			if(dec.options[i].kind == OptKind::ToBattle)
				battle = i;
		if(battle == SIZE_MAX)
			return SIZE_MAX;
		const Board b = board();
		int strongest = 0, weakest = INT32_MAX;
		bool open = true;
		for(const auto& c : b.mzone[me])
			if(c.code && (c.pos & POS_FACEUP_ATTACK))
				strongest = std::max(strongest, c.atk);
		for(const auto& c : b.mzone[opp])
			if(c.code)
				open = false, weakest = std::min(weakest, stat_of(c));
		return strongest > 0 && (open || strongest > weakest) ? battle : SIZE_MAX;
	}
	return SIZE_MAX;
}

size_t weighted_pick(const std::vector<double>& w, std::mt19937_64& rng) {
	double total = 0;
	for(double x : w)
		total += x;
	if(total <= 0)
		return 0;
	std::uniform_real_distribution<double> u(0, total);
	double r = u(rng);
	for(size_t i = 0; i < w.size(); ++i) {
		r -= w[i];
		if(r <= 0)
			return i;
	}
	return w.size() - 1;
}

}  // namespace

double playout_weight(const Decision& d, const Option& o, uint8_t turn_player, int steps_this_turn) {
	return policy_weight(d, o, turn_player, steps_this_turn);
}

Searcher::Searcher(const CardDB& db, ScriptCache& scripts, const Evaluator& eval, std::vector<uint32_t> pool)
    : db_(db), scripts_(scripts), eval_(eval), pool_(std::move(pool)) {}

bool Searcher::defer_sets(const RootState& root, Trajectory& t, uint8_t player, int horizon_turns) {
	auto is_set = [&](size_t i) {
		const Step& s = t.steps[i];
		return s.player == player && s.type == DecisionType::Idle && step_set(s);
	};
	auto is_phase_end = [&](size_t i) {
		const Step& s = t.steps[i];
		return s.player == player && s.type == DecisionType::Idle &&
		       (step_is(s, OptKind::ToEnd, "Go to End Phase") || step_is(s, OptKind::ToBattle, "Go to Battle Phase"));
	};
	// A Battle Phase that only passes straight to Main Phase 2 (no attack, no effect) is a
	// detour: drop it so the turn reads Main Phase 1 → plays → end.
	std::vector<char> drop(t.steps.size(), 0);
	bool dropped = false;
	for(size_t i = 0; i < t.steps.size(); ++i) {
		const Step& s = t.steps[i];
		if(s.player != player || s.type != DecisionType::Idle || !step_is(s, OptKind::ToBattle, "Go to Battle Phase"))
			continue;
		size_t j = i + 1;
		bool idle = true;
		while(j < t.steps.size() && !(t.steps[j].player == player && t.steps[j].type == DecisionType::Battle)) {
			if(t.steps[j].type == DecisionType::Idle || (!step_pass(t.steps[j]) && !t.steps[j].minor))
				idle = false;
			++j;
		}
		if(!idle || j >= t.steps.size() || !step_is(t.steps[j], OptKind::ToMain2, "Go to Main Phase 2"))
			continue;
		// Whatever followed in Main Phase 2 now happens in Main Phase 1; anything after
		// that (End Phase) is unchanged.
		for(size_t k = i; k <= j; ++k)
			drop[k] = 1;
		dropped = true;
	}
	if(dropped) {
		Trajectory shorter = t;
		shorter.steps.clear();
		for(size_t k = 0; k < t.steps.size(); ++k)
			if(!drop[k])
				shorter.steps.push_back(t.steps[k]);
		Trajectory saved = t;
		t = std::move(shorter);
		if(!defer_sets(root, t, player, horizon_turns) && !replay_labels(root, t, player, horizon_turns, saved.reward))
			t = std::move(saved);
		return t.steps.size() != saved.steps.size() || t.responses != saved.responses;
	}

	// Build the new order: each early Set, together with everything up to the player's next
	// Main Phase action (zone choice, the chain windows the Set opened), is moved to just
	// before the player leaves that Main Phase.
	std::vector<size_t> order;
	std::vector<size_t> pending;
	bool moved = false;
	for(size_t i = 0; i < t.steps.size();) {
		if(is_set(i)) {
			size_t j = i + 1;
			while(j < t.steps.size() && t.steps[j].type != DecisionType::Idle)
				++j;
			// Only worth moving if the player still makes other Main Phase plays afterwards.
			bool later_play = false;
			for(size_t k = j; k < t.steps.size(); ++k) {
				if(t.steps[k].type == DecisionType::Idle && t.steps[k].player != player)
					break;  // the turn changed
				if(is_phase_end(k))
					break;
				if(t.steps[k].player == player && t.steps[k].type == DecisionType::Idle && !is_set(k))
					later_play = true;
			}
			if(later_play) {
				for(size_t k = i; k < j; ++k)
					pending.push_back(k);
				moved = true;
			} else {
				for(size_t k = i; k < j; ++k)
					order.push_back(k);
			}
			i = j;
			continue;
		}
		bool new_turn = !pending.empty() && t.steps[i].type == DecisionType::Idle && t.steps[i].player != player;
		if(!pending.empty() && (is_phase_end(i) || new_turn)) {
			order.insert(order.end(), pending.begin(), pending.end());
			pending.clear();
		}
		order.push_back(i);
		++i;
	}
	static const bool dbg = std::getenv("YGOE_DEFER_DEBUG") != nullptr;
	if(!moved)
		return false;
	if(!pending.empty()) {
		if(dbg) fprintf(stderr, "defer: line cut before phase end\n");
		return false;  // the line was cut before the phase ended: leave it as it is
	}
	Trajectory reordered = t;
	reordered.steps.clear();
	for(size_t k : order)
		reordered.steps.push_back(t.steps[k]);
	double before = t.reward;
	Trajectory saved = t;
	Trajectory strict = reordered;
	if(replay_labels(root, strict, player, horizon_turns, before)) {
		t = std::move(strict);
		return true;
	}
	// Moving a Set changes some later choices (which zone a card goes to, a window that now
	// opens or not): replay tolerantly, keeping the order only if the board is as good.
	if(replay_labels(root, reordered, player, horizon_turns, before, true)) {
		t = std::move(reordered);
		return true;
	}
	t = std::move(saved);
	return false;
}

bool Searcher::defer_summons(const RootState& root, Trajectory& t, uint8_t player, int horizon_turns) {
	// Each Normal Summon (or monster Set) moves to the latest point of its Main Phase where the
	// line still works with a board as good: just before the first action that needs it. If the
	// turn is interrupted before that point, the card is still in the hand. One that nothing
	// needs ends just before the phase ends (drop_idle_summons can then take it out).
	auto idle_mine = [&](const Trajectory& x, size_t k) {
		return x.steps[k].player == player && x.steps[k].type == DecisionType::Idle;
	};
	auto is_summon = [&](const Trajectory& x, size_t i) {
		const Step& s = x.steps[i];
		if(!idle_mine(x, i))
			return false;
		if(step_is(s, OptKind::Summon, "Normal Summon "))
			return true;
		return step_is(s, OptKind::MSet, "Set ") && i + 1 < x.steps.size() && x.steps[i + 1].type == DecisionType::Position;
	};
	bool changed = false;
	int tries = 0;
	for(size_t i = 0; i < t.steps.size() && tries < 24; ++i) {
		if(!is_summon(t, i))
			continue;
		size_t j = i + 1;  // the summon plus its choices and windows, up to the next Idle step
		while(j < t.steps.size() && t.steps[j].type != DecisionType::Idle)
			++j;
		// The player's later Main Phase actions it could move in front of (this phase only).
		std::vector<size_t> spots;
		for(size_t k = j; k < t.steps.size(); ++k) {
			if(t.steps[k].type == DecisionType::Idle && t.steps[k].player != player)
				break;
			if(!idle_mine(t, k))
				continue;
			spots.push_back(k);
			if(step_phase(t.steps[k]))
				break;
		}
		if(spots.size() < 2)
			continue;  // the next action is the first spot: it is already as late as it can be
		bool moved = false;
		for(size_t s = spots.size(); s-- > 1 && tries < 24;) {  // latest first; spots[0] = where it is now
			++tries;
			Trajectory cand = t;
			std::vector<Step> block(t.steps.begin() + static_cast<long>(i), t.steps.begin() + static_cast<long>(j));
			cand.steps.erase(cand.steps.begin() + static_cast<long>(i), cand.steps.begin() + static_cast<long>(j));
			const size_t at = spots[s] - (j - i);
			cand.steps.insert(cand.steps.begin() + static_cast<long>(at), block.begin(), block.end());
			const bool ok = replay_labels(root, cand, player, horizon_turns, t.reward - 0.002, true);
			if(std::getenv("YGOE_SUMMON_DEBUG"))
				std::fprintf(stderr, "defer summon '%s' before '%s': %s (%.3f vs %.3f)\n", t.steps[i].label.c_str(),
				             t.steps[spots[s]].label.substr(0, 50).c_str(), ok ? "ok" : "no", cand.reward, t.reward);
			if(ok) {
				t = std::move(cand);
				changed = moved = true;
				break;
			}
		}
		if(moved)
			i = static_cast<size_t>(-1);  // positions changed: look again from the start (each move goes later)
	}
	return changed;
}

namespace {
// Is picking `o` at `d` an activation answering the other player's chain link?
bool answering(const Duel& d, const Decision& dec, const Option& o) {
	return dec.type == DecisionType::Chain && o.kind != OptKind::Pass && d.chain_depth() > 0 &&
	       d.chain_last_owner() >= 0 && d.chain_last_owner() != dec.player;
}

}  // namespace

bool is_pass_label(const std::string& l) {
	return l == "Don't respond" || l.rfind("Don't use", 0) == 0 || l.rfind("No:", 0) == 0 || l == "Done selecting" ||
	       l == "Cancel";
}

bool Searcher::drop_idle_summons(const RootState& root, Trajectory& t, uint8_t player, int horizon_turns) {
	bool changed = false;
	for(size_t i = 0; i < t.steps.size(); ++i) {
		const Step& s = t.steps[i];
		if(s.player != player || s.type != DecisionType::Idle)
			continue;
		bool summon = step_is(s, OptKind::Summon, "Normal Summon ");
		bool mset = step_is(s, OptKind::MSet, "Set ") && i + 1 < t.steps.size() && t.steps[i + 1].type == DecisionType::Position;
		if(!summon && !mset)
			continue;
		// The step plus everything up to the player's next Main Phase action.
		size_t j = i + 1;
		bool quiet = true;  // nothing but zone/position choices and passes follow
		while(j < t.steps.size() && t.steps[j].type != DecisionType::Idle) {
			if(!t.steps[j].minor && t.steps[j].type != DecisionType::Position && t.steps[j].type != DecisionType::Place &&
			   !step_pass(t.steps[j]))
				quiet = false;
			++j;
		}
		// If the summon drew a response (a hand trap, a trigger), removing it would also remove
		// that response and the comparison would be unfair: keep it.
		if(!quiet)
			continue;
		Trajectory candidate = t;
		candidate.steps.erase(candidate.steps.begin() + static_cast<long>(i), candidate.steps.begin() + static_cast<long>(j));
		// Strict first; tolerant when taking the summon out shifts later choices (zones).
		Trajectory strict = candidate;
		bool ok = replay_labels(root, strict, player, horizon_turns, t.reward - 0.002);
		if(ok)
			candidate = std::move(strict);
		else
			ok = replay_labels(root, candidate, player, horizon_turns, t.reward - 0.002, true);
		if(ok) {
			t = std::move(candidate);
			changed = true;
			--i;  // the next step now sits at index i
		}
	}
	return changed;
}

bool Searcher::drop_idle_responses(const RootState& root, Trajectory& t, uint8_t player, int horizon_turns) {
	bool changed = false;
	int tries = 0;
	for(size_t i = 0; i < t.steps.size() && tries < 8; ++i) {
		const Step& s = t.steps[i];
		if(s.player != player || s.minor || step_pass(s))
			continue;
		if(s.type != DecisionType::Chain && !(s.type == DecisionType::EffectYesNo && step_is(s, OptKind::Yes, "Use ")))
			continue;
		// The activation and its choices, up to this player's next action.
		size_t j = i + 1;
		while(j < t.steps.size()) {
			const Step& n = t.steps[j];
			if(n.player == player && !n.minor && !step_pass(n) &&
			   (n.type == DecisionType::Idle || n.type == DecisionType::Chain || n.type == DecisionType::Battle ||
			    n.type == DecisionType::EffectYesNo))
				break;
			if(n.type == DecisionType::Idle || n.type == DecisionType::Battle)
				break;  // the other player's action: not part of this response
			++j;
		}
		++tries;
		Trajectory candidate = t;
		Step decline;
		decline.player = player, decline.type = s.type, decline.label = "__decline__";
		candidate.steps.erase(candidate.steps.begin() + static_cast<long>(i), candidate.steps.begin() + static_cast<long>(j));
		candidate.steps.insert(candidate.steps.begin() + static_cast<long>(i), decline);
		if(replay_labels(root, candidate, player, horizon_turns, t.reward - 0.005, true)) {
			t = std::move(candidate);
			changed = true;
		}
	}
	return changed;
}

void Searcher::run_out(Duel& d, uint32_t last_turn, std::vector<std::vector<uint8_t>>* out) const {
	if(std::getenv("YGOE_NO_RUN_OUT"))
		return;
	for(int guard = 0; guard < 40 && !d.ended() && d.turn() == last_turn && d.phase() < PHASE_MAIN1; ++guard) {
		const Decision& dec = d.decision();
		if(dec.options.empty())
			break;
		size_t pick = SIZE_MAX;
		const bool turn_player = dec.player == d.turn_player();
		for(size_t o = 0; o < dec.options.size() && pick == SIZE_MAX; ++o) {
			const OptKind k = dec.options[o].kind;
			if(turn_player ? (k == OptKind::Pass || k == OptKind::No)
			               : (dec.type == DecisionType::EffectYesNo || dec.type == DecisionType::YesNo ? k == OptKind::Yes
			                                                                                             : k == OptKind::Pass))
				pick = o;
		}
		if(pick == SIZE_MAX)
			pick = 0;
		const auto resp = dec.options[pick].response;
		if(!d.respond(resp))
			break;
		if(out)
			out->push_back(resp);
	}
}

bool Searcher::replay_labels(const RootState& root, Trajectory& t, uint8_t player, int horizon_turns, double min_reward,
                             bool lenient, bool book) {
	static const bool dbg = std::getenv("YGOE_DEFER_DEBUG") != nullptr;
	// Replay the steps by labels; every step must still be available.
	Duel d(db_, scripts_);
	d.set_declare_pool(pool_);
	if(!d.replay(root.setup, root.history))
		return false;
	const uint32_t root_turn = d.turn();
	Trajectory out;
	out.root = t.root;
	auto pass_index = [](const Decision& dec) {
		for(size_t o = 0; o < dec.options.size(); ++o)
			if(dec.options[o].kind == OptKind::Pass || dec.options[o].kind == OptKind::No)
				return o;
		return SIZE_MAX;
	};
	auto take = [&](size_t pick) {
		const Decision& dec = d.decision();
		auto resp = dec.options[pick].response;
		Step done = make_step(dec, dec.options[pick], answering(d, dec, dec.options[pick]));
		if(!d.respond(resp))
			return false;
		out.responses.push_back(std::move(resp));
		out.steps.push_back(std::move(done));
		return true;
	};
	// How well card b stands in for card a (10 Dec, Filippo: a body or a cost is about its stats, not the
	// card): the same card, else the same kind (monster / Spell / Trap), and for a monster its Level,
	// Attribute, Type and being a Tuner or not. 0: not a stand-in.
	auto stand_in = [&](uint32_t a, uint32_t b) -> int {
		if(!a || !b)
			return 0;
		if(db_.script_id(a) == db_.script_id(b))
			return 100;
		const CardInfo* x = db_.get(a);
		const CardInfo* y = db_.get(b);
		if(!x || !y)
			return 0;
		const uint32_t kinds = TYPE_MONSTER | TYPE_SPELL | TYPE_TRAP;
		if((x->type & kinds) != (y->type & kinds))
			return 0;
		if(!(x->type & TYPE_MONSTER))
			return 10;
		if(x->lv() != y->lv())
			return 0;
		int m = 10;
		m += ((x->type & TYPE_TUNER) == (y->type & TYPE_TUNER)) ? 8 : 0;
		m += x->attribute == y->attribute ? 4 : 0;
		m += x->race == y->race ? 4 : 0;
		return m;
	};
	// the option of this decision that best stands in for the step (same kind of option), else none
	auto stand_in_for = [&](const Decision& dec, const Step& s) -> size_t {
		size_t best = SIZE_MAX;
		int score = 0;
		for(size_t o = 0; o < dec.options.size(); ++o) {
			const Option& x = dec.options[o];
			if(x.kind != s.kind || x.loc != s.loc)
				continue;
			const int m = stand_in(s.code, x.code);
			if(m > score) {
				score = m;
				best = o;
			}
		}
		return best;
	};
	// (`book`: a play skipped, its choices skipped after it, up to the next play or chain window)
	const bool keep = book;
	auto is_filler = [&](uint32_t code) { return code && !eval_.role(player, code).engine; };
	bool skipping = false;
	for(const Step& s : t.steps) {
		if(skipping) {
			if(s.type != DecisionType::Idle && s.type != DecisionType::Chain && s.type != DecisionType::Battle)
				continue;
			skipping = false;
		}
		size_t sub_pick = SIZE_MAX;
		if(lenient) {
			// Pass windows the line does not answer (they appear or move when a response is dropped).
			int guard = 0;
			bool substituted = false;
			while(!d.ended() && guard++ < 30) {
				const Decision& dec = d.decision();
				size_t p = pass_index(dec);
				bool matches = dec.player == s.player;
				if(matches && s.label != "__decline__") {
					matches = false;
					for(const auto& o : dec.options)
						if(o.label == s.label)
							matches = true;
					// a zone step meets any zone choice (which zones are free changes with the order)
					matches = matches || s.minor || (s.type == DecisionType::Place && dec.type == DecisionType::Place);
					// a card the hand doesn't have, Summoned, Set or activated from it: one that stands in
					if(!matches && dec.type == DecisionType::Idle && s.type == DecisionType::Idle && s.loc == LOCATION_HAND &&
					   (s.kind == OptKind::Summon || s.kind == OptKind::MSet || s.kind == OptKind::SpSummon ||
					    s.kind == OptKind::SSet)) {
						sub_pick = stand_in_for(dec, s);
						matches = sub_pick != SIZE_MAX;
					}
				}
				if(matches)
					break;
				// (`book`) the same card's effect asked the other way: a chain choice where the line was
				// asked "Yes: ...?", or a "Yes: ...?" where it chose it in a chain
				if(keep && s.code && dec.player == s.player &&
				   ((s.kind == OptKind::Yes && dec.type == DecisionType::Chain) ||
				    (s.type == DecisionType::Chain && s.kind == OptKind::Activate && dec.type == DecisionType::EffectYesNo))) {
					size_t other = SIZE_MAX;
					for(size_t o = 0; o < dec.options.size(); ++o) {
						const Option& x = dec.options[o];
						const bool same_card = x.code && db_.script_id(x.code) == db_.script_id(s.code);
						if((dec.type == DecisionType::Chain && x.kind == OptKind::Activate && same_card) ||
						   (dec.type == DecisionType::EffectYesNo && x.kind == OptKind::Yes && (same_card || !x.code)))
							other = o;
					}
					if(other != SIZE_MAX) {
						if(!take(other))
							return false;
						substituted = true;
						break;
					}
				}
				if(dec.type == DecisionType::Chain && p != SIZE_MAX) {
					if(!take(p))
						return false;
					continue;
				}
				// The same kind of choice, the card it picked not there (a cost or material the hand
				// doesn't have: the opening book's lines were built with filler, 10 Dec): another pick.
				if(dec.type == s.type && dec.type != DecisionType::Idle && dec.type != DecisionType::Battle &&
				   dec.type != DecisionType::Chain && dec.player == s.player && !dec.options.empty() && s.label != "__decline__") {
					// the card that best stands in for the one picked (stand_in), else the first
					size_t pick = 0;
					int score = 0;
					for(size_t o = 0; o < dec.options.size(); ++o)
						if(int m = stand_in(s.code, dec.options[o].code); m > score) {
							score = m;
							pick = o;
						}
					if(!take(pick))
						return false;
					substituted = true;
					break;
				}
				// A choice the line never met (an effect that now resolves): take the first answer.
				if(dec.type != DecisionType::Idle && dec.type != DecisionType::Battle && !dec.options.empty() &&
				   s.label != "__decline__") {
					if(!take(0))
						return false;
					continue;
				}
				break;
			}
			if(d.ended())
				break;
			if(substituted)
				continue;
			const Decision& dec = d.decision();
			if(s.label == "__decline__") {
				size_t p = dec.player == s.player ? pass_index(dec) : SIZE_MAX;
				if(p == SIZE_MAX || !take(p))
					return false;
				continue;
			}
			// A pass the line no longer meets (the window it answered is gone): skip it.
			if(is_pass_label(s.label) && (dec.player != s.player || pass_index(dec) == SIZE_MAX))
				continue;
		}
		const Decision& dec = d.decision();
		// A zone the line chose that isn't asked now (the order changed what is free): skip it.
		if(lenient && s.type == DecisionType::Place && dec.type != DecisionType::Place)
			continue;
		// (`book`) a play of a filler card the hand doesn't have and nothing stands in for; or an
		// optional effect not asked now: skipped, with its choices
		if(lenient && keep && !d.ended() && sub_pick == SIZE_MAX && dec.player == s.player &&
		   std::none_of(dec.options.begin(), dec.options.end(), [&](const Option& o) { return o.label == s.label; }) &&
		   ((s.kind == OptKind::Yes && dec.type != DecisionType::EffectYesNo) ||
		    ((s.type == DecisionType::Idle || s.type == DecisionType::Chain) && is_filler(s.code) &&
		     (s.kind == OptKind::Summon || s.kind == OptKind::SpSummon || s.kind == OptKind::MSet || s.kind == OptKind::SSet ||
		      s.kind == OptKind::Activate)))) {
			if(dbg)
				fprintf(stderr, "replay: '%s' skipped (not in this hand / not asked)\n", s.label.c_str());
			skipping = true;
			continue;
		}
		if(d.ended() || dec.options.empty() || dec.player != s.player)
			return false;
		size_t pick = SIZE_MAX;
		for(size_t o = 0; o < dec.options.size(); ++o)
			if(dec.options[o].label == s.label) {
				pick = o;
				break;
			}
		if(pick == SIZE_MAX && sub_pick < dec.options.size())
			pick = sub_pick;
		// that zone is taken now: the default one (keeps cards apart in their columns)
		if(pick == SIZE_MAX && (s.minor || (lenient && s.type == DecisionType::Place && dec.type == DecisionType::Place)))
			pick = 0;
		if(pick == SIZE_MAX) {
			if(dbg) fprintf(stderr, "defer: step '%s' not available\n", s.label.c_str());
			return false;
		}
		auto resp = dec.options[pick].response;
		Step done = make_step(dec, dec.options[pick], answering(d, dec, dec.options[pick]));
		if(!d.respond(resp))
			return false;
		out.responses.push_back(std::move(resp));
		out.steps.push_back(std::move(done));
	}
	if(d.turn() == root_turn + static_cast<uint32_t>(horizon_turns))
		run_out(d, d.turn());
	uint8_t next = d.turn() >= root_turn + static_cast<uint32_t>(horizon_turns) ? d.turn_player()
	                                                                             : static_cast<uint8_t>(1 - d.turn_player());
	auto evr = eval_.evaluate(d.board(), player, next, d.ended(), d.winner(), dbg);
	out.reward = evr.score;
	if(dbg) {
		fprintf(stderr, "replay: me %.2f opp %.2f next P%d\n", evr.value[player], evr.value[1 - player], next);
		auto b = d.board();
		for(int pl = 0; pl < 2; ++pl) {
			std::string f;
			for(auto& c : b.hand[pl]) f += db_.name(c.code) + "; ";
			fprintf(stderr, "   P%d hand: %s\n", pl, f.c_str());
		}
	}
	if(out.reward + 0.01 < min_reward) {
		if(dbg) fprintf(stderr, "defer: reward %.3f < %.3f\n", out.reward, min_reward);
		return false;
	}
	if(dbg) fprintf(stderr, "defer: ok\n");
	t = std::move(out);
	return true;
}

bool Searcher::final_board(const RootState& root, const Trajectory& t, Board& out, Duel** keep) {
	auto* d = new Duel(db_, scripts_);
	d->set_declare_pool(pool_);
	bool ok = d->replay(root.setup, root.history);
	for(size_t i = 0; ok && i < t.responses.size(); ++i)
		ok = d->respond(t.responses[i]);
	if(ok)
		out = d->board();
	if(keep && ok)
		*keep = d;
	else
		delete d;
	return ok;
}

SearchOutput Searcher::run(const std::vector<RootState>& roots, uint8_t me, const SearchConfig& cfg,
                           const std::function<void(int, double)>& progress) {
	SearchOutput out;
	if(roots.empty())
		return out;
	std::deque<Node> nodes;
	std::mutex mu;
	nodes.emplace_back();
	Node* root = &nodes.back();
	std::vector<std::vector<Trajectory>> best_by_move;  // indexed like root->children
	struct Group {
		int count = 0;
		double sum = 0;
		std::vector<Trajectory> best;
	};
	std::map<std::string, Group> groups;  // by the searching player's first action
	auto keep_best = [&](std::vector<Trajectory>& list, const Trajectory& t) {
		if(static_cast<int>(list.size()) >= cfg.keep_trajectories && list.back().reward >= t.reward)
			return;
		list.push_back(t);
		std::sort(list.begin(), list.end(), [](auto& a, auto& b) { return a.reward > b.reward; });
		if(list.size() > static_cast<size_t>(cfg.keep_trajectories))
			list.resize(cfg.keep_trajectories);
	};

	std::atomic<int> next_iteration{0};
	std::atomic<int> done{0};
	std::atomic<int> failures{0};
	std::atomic<long> guide_steps{0}, guide_done{0}, guide_runs{0};
	const auto t0 = std::chrono::steady_clock::now();
	auto elapsed = [&] { return std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count(); };
	bool root_info_set = false;

	// What the searching player has, for chaining pieces (their own cards are the same in
	// every determinization).
	PieceResources resources;
	const bool guided = cfg.guide && !cfg.guide->empty() && cfg.guided_share > 0;
	if(guided) {
		Duel d(db_, scripts_);
		d.set_declare_pool(pool_);
		if(d.replay(roots[0].setup, roots[0].history))
			resources = resources_of(db_, d.board(), me);
	}

	auto worker = [&](unsigned tid) {
		std::mt19937_64 rng(0xC0FFEEull * (tid + 1) + roots.size() + cfg.seed * 0x9E3779B97F4A7C15ull);
		Duel duel(db_, scripts_);
		duel.set_declare_pool(pool_);
		int steps_this_turn = 0;
		std::vector<std::string> plan;  // labels of a chained-pieces plan, for this iteration
		size_t plan_pos = 0;
		auto plan_match = [&](const Option& o, size_t at) {
			if(at >= plan.size())
				return false;
			const std::string& want = plan[at];
			return o.label == want || (o.label.size() > 5 && o.label.compare(0, 5, "Yes: ") == 0 && o.label.compare(5, std::string::npos, want) == 0);
		};
		// How far ahead in the plan `o` is (0 = the next label), -1 if not within reach. A few
		// labels may be skipped: a step the line already did another way, a choice that
		// differs this time.
		auto plan_ahead = [&](const Option& o) {
			for(size_t k = 0; k < 4 && plan_pos + k < plan.size(); ++k)
				if(plan_match(o, plan_pos + k))
					return static_cast<int>(k);
			return -1;
		};
		std::uniform_real_distribution<double> unit(0, 1);
		// The card whose effect this decision belongs to: the last one the searching player
		// activated or summoned (or the chain's top card while it resolves).
		uint32_t last_action = 0;
		auto imitates = [&](const Decision& dd, const Option& o) {
			if(dd.type == DecisionType::Idle || dd.type == DecisionType::Chain || dd.type == DecisionType::Battle)
				return false;
			const uint32_t ctx1 = last_action, ctx2 = duel.chain_last_code();
			for(const auto& im : cfg.imitate)
				if(im.choose == o.code && (im.action == ctx1 || im.action == ctx2))
					return true;
			return false;
		};
		// Playout prior. Summoning or setting a hand trap usually wastes it, so those are
		// tried last (still possible: some lines need the body, e.g. as Synchro material).
		auto weight = [&](const Decision& dd, const Option& o) {
			double w = policy_weight(dd, o, duel.turn_player(), steps_this_turn);
			// learned from this deck's own good lines, so only for the searching player's options
			if(cfg.policy && dd.player == me)
				w *= cfg.policy->factor(dd, o, PolicyContext{duel.turn_player(), steps_this_turn, duel.chain_depth()});
			if(cfg.priorities && dd.player == me)
				w *= cfg.priorities->factor(dd, o, dd.player == duel.turn_player());
			// what a cost, discard, material or removal sets off (trigger.h): own triggers first,
			// the other player's last, GY effects kept out of the banishment
			w *= selection_factor(db_, dd, o);
			w *= hand_trap_summon_factor(eval_, duel, dd, o);  // (a face-up 0 ATK body: no likelier than a Set one)
			w *= set_order_factor(db_, dd, o);  // (Sets: set_order_factor)
			// The other player answering an open window (a phase change, nothing on the chain)
			// mostly throws a card away; a random opponent doing it often makes passing the turn
			// look good ("they'll waste their hand trap and I continue").
			if(dd.type == DecisionType::Chain && dd.player != duel.turn_player() && duel.chain_depth() == 0 &&
			   o.kind == OptKind::Pass)
				w *= 6;
			// Nor does a hand trap answer that player's own effect.
			if(dd.type == DecisionType::Chain && o.kind == OptKind::Activate && duel.chain_last_player() == dd.player &&
			   eval_.role(dd.player, o.code).hand_trap)
				w *= 0.05;
			if(dd.player == me && plan_ahead(o) >= 0)
				w = std::max(w, 1.0) * 25;
			if(dd.player == me && !cfg.imitate.empty() && o.code && imitates(dd, o))
				w = std::max(w, 1.0) * 12;
			return w;
		};
		while(true) {
			int it = next_iteration.fetch_add(1);
			if(it >= cfg.iterations || elapsed() > cfg.seconds || (cfg.cancel && cfg.cancel->load()))
				break;
			size_t ri = static_cast<size_t>(it) % roots.size();
			if(!duel.replay(roots[ri].setup, roots[ri].history)) {
				++failures;
				continue;
			}
			const uint32_t root_turn = duel.turn();
			uint32_t turn_seen = duel.turn();
			steps_this_turn = 0;
			plan.clear();
			plan_pos = 0;
			last_action = 0;
			if(guided && unit(rng) < cfg.guided_share)
				plan = cfg.guide->sample(resources, rng);
			Trajectory traj;
			traj.root = ri;
			std::vector<std::pair<Node*, size_t>> path;
			Node* node = root;
			bool in_tree = true;
			int steps = 0;
			{
				std::lock_guard<std::mutex> lock(mu);
				if(!root_info_set) {
					out.root_player = duel.decision().player;
					out.root_type = duel.decision().type;
					root_info_set = true;
				}
			}
			while(!duel.ended() && duel.turn() < root_turn + static_cast<uint32_t>(cfg.horizon_turns) &&
			      steps < cfg.max_rollout_steps) {
				if(duel.turn() != turn_seen) {
					turn_seen = duel.turn();
					steps_this_turn = 0;
				}
				const Decision dec = duel.decision();
				if(dec.options.empty())
					break;
				std::vector<char> tried(dec.options.size(), 0);
				// The effect of a card whose effects are negated: it does nothing and uses up the once
				// per turn (a second copy's too). Not considered while anything else can be done.
				if(dec.options.size() > 1) {
					size_t blocked = 0;
					for(size_t i = 0; i < dec.options.size(); ++i)
						if(duel.wasted_activation(dec.options[i])) {
							tried[i] = 1;
							++blocked;
						}
					if(blocked == dec.options.size())
						std::fill(tried.begin(), tried.end(), 0);
				}
				// Setting a hand trap face-down throws it away; don't consider it while
				// anything else can be done.
				if(dec.type == DecisionType::Idle && dec.options.size() > 1) {
					size_t blocked = 0;
					for(size_t i = 0; i < dec.options.size(); ++i) {
						const Option& o = dec.options[i];
						bool block = o.kind == OptKind::MSet && eval_.usable_hand_trap(duel.player_hints(dec.player), dec.player, o.code, LOCATION_HAND);
						// ...unless the same card can be Normal Summoned: if the line wants it on the
						// field (a blocker, a tribute), Set beats a face-up 0 ATK body.
						if(block)
							for(const auto& other : dec.options)
								block = block && !(other.kind == OptKind::Summon && other.code == o.code);
						// Setting a Spell you could activate from the hand right now only delays it
						// (Quick-Play Spells are the exception: they can wait for the opponent's turn).
						if(o.kind == OptKind::SSet) {
							auto c = db_.get(o.code);
							bool spell = c && (c->type & TYPE_SPELL) && !(c->type & TYPE_QUICKPLAY);
							if(spell)
								for(const auto& other : dec.options)
									if(other.kind == OptKind::Activate && other.code == o.code && other.loc == LOCATION_HAND)
										block = true;
						}
						// A Battle Phase with nothing to attack with: the same plays follow in Main Phase 2,
						// or the turn ends without them (Bot 1 going to battle with no monsters, combo cards left).
						if(o.kind == OptKind::ToBattle && !has_attacker(duel.board(), dec.player))
							block = true;
						if(block) {
							tried[i] = 1;
							++blocked;
						}
					}
					if(blocked == dec.options.size())
						std::fill(tried.begin(), tried.end(), 0);
				}
				if(std::all_of(tried.begin(), tried.end(), [](char c) { return c != 0; }))
					std::fill(tried.begin(), tried.end(), 0);  // (the two rules above together left nothing)
				bool responded = false;
				bool counted = false;  // availability counted for this visit
				while(!responded) {
					size_t idx = 0;
					Node* parent = nullptr;
					size_t chosen_index = 0;
					if(dec.minor || dec.options.size() == 1) {
						idx = 0;
						while(idx < tried.size() && tried[idx])
							++idx;
					} else if(in_tree) {
						std::lock_guard<std::mutex> lock(mu);
						node->player = dec.player;
						std::vector<size_t> present;  // child index for each option, or npos
						present.reserve(dec.options.size());
						for(size_t i = 0; i < dec.options.size(); ++i) {
							auto key = key_of(dec.options[i]);
							Child* c = node->find(key);
							if(!c) {
								node->children.push_back({key, dec.options[i].label});
								c = &node->children.back();
							}
							present.push_back(static_cast<size_t>(c - node->children.data()));
						}
						// Availability counts (ISMCTS): once per visit to this decision. (Options held
						// back up front, like setting a hand trap, must not stop the count: with avail
						// at 0 the exploration term vanishes and one unlucky playout buries a move.)
						if(!counted) {
							counted = true;
							for(size_t i = 0; i < present.size(); ++i)
								if(std::find(present.begin(), present.begin() + i, present[i]) == present.begin() + i)
									++node->children[present[i]].avail;
						}
						std::vector<size_t> unvisited;
						std::vector<double> uw;
						double best = -std::numeric_limits<double>::infinity();
						size_t best_i = SIZE_MAX;
						// Prior of each option relative to the best one: a progressive bias that
						// fades as the option gets visits, so the search tries natural orderings
						// (develop first, set last) before equivalent but worse ones.
						double max_prior = 0;
						for(size_t i = 0; i < present.size(); ++i)
							max_prior = std::max(max_prior, weight(dec, dec.options[i]));
						for(size_t i = 0; i < present.size(); ++i) {
							Child& c = node->children[present[i]];
							if(tried[i] || c.bad)
								continue;
							if(c.N == 0) {
								unvisited.push_back(i);
								uw.push_back(weight(dec, dec.options[i]));
								continue;
							}
							// Blend the average with the best line found (worst, for the opponent):
							// a turn is mostly our own choices, and random playouts after a strong
							// starter undersell it.
							double q = (1 - cfg.max_blend) * (c.W / c.N) + cfg.max_blend * (dec.player == me ? c.hi : c.lo);
							if(dec.player != me)
								q = 1.0 - q;
							double prior = max_prior > 0
							                   ? weight(dec, dec.options[i]) / max_prior
							                   : 1.0;
							double u = q + cfg.exploration * std::sqrt(std::log(std::max(1, c.avail)) / c.N) +
							           cfg.prior_bias * prior / (1.0 + c.N);
							if(u > best) {
								best = u;
								best_i = i;
							}
						}
						// A guided iteration follows its plan through the tree too.
						size_t follow = SIZE_MAX;
						if(dec.player == me && plan_pos < plan.size()) {
							int best_k = 99;
							for(size_t i = 0; i < present.size(); ++i) {
								if(tried[i] || node->children[present[i]].bad)
									continue;
								int k = plan_ahead(dec.options[i]);
								if(k >= 0 && k < best_k) {
									best_k = k;
									follow = i;
								}
							}
						}
						if(follow != SIZE_MAX) {
							idx = follow;
						} else if(!unvisited.empty()) {
							idx = unvisited[weighted_pick(uw, rng)];
						} else if(best_i != SIZE_MAX) {
							idx = best_i;
						} else {
							idx = SIZE_MAX;
						}
						if(idx != SIZE_MAX) {
							chosen_index = present[idx];
							parent = node;
						}
					} else {
						std::vector<double> w(dec.options.size());
						for(size_t i = 0; i < w.size(); ++i)
							w[i] = tried[i] ? 0 : weight(dec, dec.options[i]);
						idx = weighted_pick(w, rng);
						if(tried[idx])
							idx = SIZE_MAX;
						const size_t bp = battle_pick(duel, dec, idx);
						if(bp < dec.options.size() && !tried[bp])
							idx = bp;
					}
					if(idx == SIZE_MAX || idx >= dec.options.size())
						break;  // nothing legal left
					tried[idx] = 1;
					const Option& opt = dec.options[idx];
					const bool answer = answering(duel, dec, opt);
					if(duel.respond(opt.response)) {
						responded = true;
						traj.responses.push_back(opt.response);
						traj.steps.push_back(make_step(dec, opt, answer));
						if(dec.player == me && opt.code &&
						   (dec.type == DecisionType::Idle || dec.type == DecisionType::Chain || dec.type == DecisionType::EffectYesNo) &&
						   opt.kind != OptKind::Pass)
							last_action = opt.code;
						if(dec.player == me && plan_pos < plan.size()) {
							int k = plan_ahead(opt);
							if(k >= 0)
								plan_pos += static_cast<size_t>(k) + 1;
						}
						if(parent) {
							std::lock_guard<std::mutex> lock(mu);
							Child& c = parent->children[chosen_index];
							path.emplace_back(parent, chosen_index);
							bool expand = c.N == 0;
							if(!c.node) {
								nodes.emplace_back();
								c.node = &nodes.back();
							}
							node = c.node;
							if(expand)
								in_tree = false;
						}
					} else if(parent) {
						std::lock_guard<std::mutex> lock(mu);
						parent->children[chosen_index].bad = true;
					}
				}
				if(!responded)
					break;
				++steps;
				++steps_this_turn;
			}
			if(!plan.empty()) {
				guide_steps += static_cast<long>(plan.size());
				guide_done += static_cast<long>(std::min(plan_pos, plan.size()));
				++guide_runs;
			}
			// The next turn's Draw and Standby Phase, played out: what resolves there counts
			// (traj keeps its steps: the plan is only followed within the turn).
			if(duel.turn() == root_turn + static_cast<uint32_t>(cfg.horizon_turns))
				run_out(duel, duel.turn());
			// Who acts next decides whose interruptions count.
			uint8_t next = duel.turn() >= root_turn + static_cast<uint32_t>(cfg.horizon_turns)
			                   ? duel.turn_player()
			                   : static_cast<uint8_t>(1 - duel.turn_player());
			Evaluation ev = eval_.evaluate(duel.board(), me, next, duel.ended(), duel.winner());
			traj.reward = ev.score;
			{
				std::lock_guard<std::mutex> lock(mu);
				root->N++;
				for(auto& [n, ci] : path) {
					n->N++;
					Child& ch = n->children[ci];
					if(ch.N == 0)
						ch.hi = ch.lo = ev.score;
					ch.N++;
					ch.W += ev.score;
					ch.hi = std::max(ch.hi, ev.score);
					ch.lo = std::min(ch.lo, ev.score);
				}
				Group& g = groups[first_action(traj, me)];
				++g.count;
				g.sum += ev.score;
				keep_best(g.best, traj);
				if(!path.empty() && path[0].first == root) {
					size_t m = path[0].second;
					if(best_by_move.size() < root->children.size())
						best_by_move.resize(root->children.size());
					keep_best(best_by_move[m], traj);
				}
			}
			int d = ++done;
			if(progress && tid == 0 && d % 25 == 0)
				progress(d, elapsed());
		}
	};

	// At most 8 search threads by default: more add little, and 16 crashed the Windows app (each
	// thread also holds a copy of the duel). YGOE_THREADS overrides it (for tests).
	unsigned n = cfg.threads > 0 ? static_cast<unsigned>(cfg.threads)
	                             : std::clamp(std::thread::hardware_concurrency(), 1u, MAX_DEFAULT_THREADS);
	if(const char* e = std::getenv("YGOE_THREADS"))
		n = static_cast<unsigned>(std::max(1, std::atoi(e)));
	// Warm the script cache on one thread first so the others hit memory.
	{
		Duel warm(db_, scripts_);
		warm.replay(roots[0].setup, roots[0].history);
	}
	run_workers(n, worker);

	out.iterations = done.load();
	if(std::getenv("YGOE_SEARCH_DEBUG"))
		for(const auto& c : root->children)
			std::fprintf(stderr, "  root child N=%d avail=%d bad=%d mean=%.3f hi=%.3f %s\n", c.N, c.avail, c.bad ? 1 : 0,
			             c.N ? c.W / c.N : 0.0, c.hi, c.label.substr(0, 60).c_str());
	if(guide_runs > 0 && std::getenv("YGOE_GUIDE_DEBUG"))
		std::fprintf(stderr, "guide: %ld plans, %.0f%% of their steps followed (avg plan %.1f labels)\n", guide_runs.load(),
		             100.0 * guide_done / std::max(1L, guide_steps.load()), double(guide_steps) / guide_runs);
	out.failures = failures.load();
	out.seconds = elapsed();
	best_by_move.resize(root->children.size());
	for(size_t i = 0; i < root->children.size(); ++i) {
		const Child& c = root->children[i];
		if(c.N == 0)
			continue;
		MoveStats ms;
		ms.label = c.label;
		ms.visits = c.N;
		ms.mean = c.W / c.N;
		ms.best = best_by_move[i];
		out.moves.push_back(std::move(ms));
	}
	std::sort(out.moves.begin(), out.moves.end(), [](auto& a, auto& b) { return a.visits > b.visits; });
	for(auto& [label, g] : groups) {
		MoveStats ms;
		ms.label = label;
		ms.visits = g.count;
		ms.mean = g.sum / g.count;
		ms.best = std::move(g.best);
		out.my_moves.push_back(std::move(ms));
	}
	std::sort(out.my_moves.begin(), out.my_moves.end(), [](auto& a, auto& b) { return a.visits > b.visits; });
	return out;
}

double Searcher::option_weight(const Duel& duel, const Decision& dd, const Option& o, uint8_t me, const SearchConfig& cfg,
                               int steps_this_turn) const {
	double w = playout_weight(dd, o, duel.turn_player(), steps_this_turn);
	if(cfg.policy && dd.player == me)
		w *= cfg.policy->factor(dd, o, PolicyContext{duel.turn_player(), steps_this_turn, duel.chain_depth()});
	if(cfg.priorities && dd.player == me)
		w *= cfg.priorities->factor(dd, o, dd.player == duel.turn_player());
	w *= selection_factor(db_, dd, o);
	w *= hand_trap_summon_factor(eval_, duel, dd, o);  // (a face-up 0 ATK body: no likelier than a Set one)
	w *= set_order_factor(db_, dd, o);  // (Sets: set_order_factor)
	if(o.kind == OptKind::ToBattle && !has_attacker(duel.board(), dd.player))
		w *= 0.01;
	if(dd.options.size() > 1 && duel.wasted_activation(o))
		w *= 0.001;  // a negated card's effect: does nothing, uses up its once per turn
	return w;
}

bool Searcher::play_out(Duel& d, Trajectory& out, uint8_t me, const SearchConfig& cfg, uint32_t last_turn,
                        const std::vector<Step>* rest, size_t at, bool lethal, bool opp_passes, std::mt19937_64& rng) const {
	int steps = 0, this_turn = static_cast<int>(out.steps.size());
	while(!d.ended() && d.turn() <= last_turn && steps++ < cfg.max_rollout_steps) {
		const Decision dec = d.decision();
		if(dec.options.empty())
			break;
		size_t pick = SIZE_MAX;
		if(rest && dec.player == me)
			for(size_t k = 0; k < 6 && at + k < rest->size() && pick == SIZE_MAX; ++k) {
				const Step& s = (*rest)[at + k];
				if(s.player != dec.player)
					continue;
				for(size_t o = 0; o < dec.options.size(); ++o)
					if(dec.options[o].label == s.label) {
						pick = o;
						at += k + 1;
						break;
					}
			}
		if(pick == SIZE_MAX) {
			if(dec.minor || dec.options.size() == 1) {
				pick = 0;
			} else if(dec.player != me && opp_passes) {
				for(size_t o = 0; o < dec.options.size() && pick == SIZE_MAX; ++o)
					if(dec.options[o].kind == OptKind::Pass || dec.options[o].kind == OptKind::No)
						pick = o;
				if(pick == SIZE_MAX)
					pick = 0;
			} else {
				std::vector<double> w(dec.options.size());
				for(size_t i = 0; i < w.size(); ++i) {
					const Option& o = dec.options[i];
					w[i] = option_weight(d, dec, o, me, cfg, this_turn);
					if(lethal && dec.player == me) {
						// looking for the win: board breakers, battle; no Sets, no early End Phase
						bool breaker = false;
						if(o.code && o.kind == OptKind::Activate)
							for(const auto& in : eval_.role(me, o.code).interrupts)
								breaker |= in.kind == Interrupt::Removal || in.kind == Interrupt::NegateEffect;
						if(breaker && d.turn_player() == me)
							w[i] *= 3.0;
						if(o.kind == OptKind::ToBattle)
							w[i] *= 5.0;
						if(o.kind == OptKind::ToEnd)
							w[i] *= 0.2;
						if(o.kind == OptKind::MSet || o.kind == OptKind::SSet)
							w[i] *= 0.3;
					}
				}
				pick = weighted_pick(w, rng);
			}
			if(!dec.minor) {
				const size_t bp = battle_pick(d, dec, pick);
				if(bp < dec.options.size())
					pick = bp;
			}
		}
		const Option& o = dec.options[pick];
		Step st = make_step(dec, o, answering(d, dec, o));
		if(!d.respond(o.response))
			return false;
		out.responses.push_back(o.response);
		out.steps.push_back(std::move(st));
		++this_turn;
	}
	return true;
}

bool Searcher::seek_lethal(const std::vector<RootState>& roots, uint8_t me, const SearchConfig& cfg, double seconds, Trajectory& out) {
	if(roots.empty() || seconds <= 0)
		return false;
	const auto t0 = std::chrono::steady_clock::now();
	auto elapsed = [&] { return std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count(); };
	unsigned threads = cfg.threads > 0 ? static_cast<unsigned>(cfg.threads)
	                                   : std::clamp(std::thread::hardware_concurrency(), 1u, MAX_DEFAULT_THREADS);
	std::mutex mu;
	bool found = false;
	std::atomic<int> tries{0};
	auto work = [&](unsigned tid) {
		std::mt19937_64 rng(0xC0FFEEull * (tid + 1));
		Duel d(db_, scripts_);
		d.set_declare_pool(pool_);
		for(size_t i = tid; elapsed() < seconds && !(cfg.cancel && cfg.cancel->load()); i += threads) {
			const RootState& r = roots[i % roots.size()];
			if(!d.replay(r.setup, r.history))
				return;
			const uint32_t turn = d.turn();
			Trajectory t;
			t.root = i % roots.size();
			++tries;
			if(!play_out(d, t, me, cfg, turn, nullptr, 0, true, true, rng))
				continue;
			if(!(d.ended() && d.winner() == me))
				continue;
			t.reward = 1.0;
			std::lock_guard<std::mutex> lk(mu);
			if(!found || t.steps.size() < out.steps.size())
				out = std::move(t);
			found = true;
		}
	};
	run_workers(threads, work);
	if(std::getenv("YGOE_PLAN_DEBUG"))
		std::fprintf(stderr, "lethal: %d tries in %.1fs, %s\n", tries.load(), elapsed(), found ? "a winning line found" : "none");
	return found;
}

double Searcher::win_rate(const std::vector<RootState>& roots, const Trajectory& t, uint8_t me, const SearchConfig& cfg, int samples,
                          double* value) {
	if(roots.empty() || samples <= 0)
		return 0;
	std::atomic<int> won{0}, played{0};
	std::mutex mu;
	double total = 0;
	const size_t n = roots.size() * static_cast<size_t>(samples);
	unsigned threads = cfg.threads > 0 ? static_cast<unsigned>(cfg.threads)
	                                   : std::clamp(std::thread::hardware_concurrency(), 1u, MAX_DEFAULT_THREADS);
	std::atomic<size_t> next{0};
	auto work = [&](unsigned tid) {
		std::mt19937_64 rng(0xBADC0DEull * (tid + 7));
		Duel d(db_, scripts_);
		d.set_declare_pool(pool_);
		while(true) {
			const size_t i = next.fetch_add(1);
			if(i >= n || (cfg.cancel && cfg.cancel->load()))
				break;
			const RootState& r = roots[i % roots.size()];
			if(!d.replay(r.setup, r.history))
				continue;
			Trajectory g;
			const uint32_t turn = d.turn();
			if(!play_out(d, g, me, cfg, turn, &t.steps, 0, true, false, rng))
				continue;
			++played;
			if(d.ended() && d.winner() == me)
				++won;
			double v = 0;
			if(d.ended()) {
				v = d.winner() == me ? 1.0 : 0.0;
			} else {
				if(d.turn() == turn + 1)
					run_out(d, d.turn());
				v = eval_.evaluate(d.board(), me, d.turn_player(), false, -1).score;
			}
			std::lock_guard<std::mutex> lk(mu);
			total += v;
		}
	};
	run_workers(threads, work);
	if(value)
		*value = played > 0 ? total / played : 0.0;
	return played > 0 ? double(won) / played : 0.0;
}

bool Searcher::improve_line(const RootState& root, Trajectory& t, uint8_t me, const SearchConfig& cfg, double seconds,
                            const std::vector<std::vector<std::string>>* arrangements, double arrange_seconds, size_t keep_steps) {
	if(t.steps.empty() || seconds <= 0)
		return false;
	auto t0 = std::chrono::steady_clock::now();
	auto elapsed = [&] { return std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count(); };
	static const bool dbg = std::getenv("YGOE_PLAN_DEBUG") != nullptr;
	uint32_t root_turn = 0;
	{
		Duel d(db_, scripts_);
		d.set_declare_pool(pool_);
		if(!d.replay(root.setup, root.history))
			return false;
		root_turn = d.turn();
	}
	auto weight = [&](const Duel& duel, const Decision& dd, const Option& o, int steps_this_turn) {
		double w = playout_weight(dd, o, duel.turn_player(), steps_this_turn);
		if(cfg.policy && dd.player == me)
			w *= cfg.policy->factor(dd, o, PolicyContext{duel.turn_player(), steps_this_turn, duel.chain_depth()});
		if(cfg.priorities && dd.player == me)
			w *= cfg.priorities->factor(dd, o, dd.player == duel.turn_player());
		w *= selection_factor(db_, dd, o);
		w *= hand_trap_summon_factor(eval_, duel, dd, o);  // (a face-up 0 ATK body: no likelier than a Set one)
		w *= set_order_factor(db_, dd, o);  // (Sets: set_order_factor)
		if(o.kind == OptKind::ToBattle && !has_attacker(duel.board(), dd.player))
			w *= 0.01;
		return w;
	};
	auto pass_of = [](const Decision& dec) {
		for(size_t o = 0; o < dec.options.size(); ++o)
			if(dec.options[o].kind == OptKind::Pass || dec.options[o].kind == OptKind::No)
				return o;
		return SIZE_MAX;
	};
	// From `d` (at the end of `out`'s steps) to the end of the turn: along `rest` from `from`
	// (a step whose label is offered now, looking a few steps ahead), else the other player passes
	// and `me` plays by the playout prior.
	auto finish = [&](Duel& d, Trajectory& out, const std::vector<Step>* rest, size_t from, std::mt19937_64& rng) {
		int steps = 0, this_turn = static_cast<int>(out.steps.size());
		size_t at = from;
		while(!d.ended() && d.turn() < root_turn + static_cast<uint32_t>(cfg.horizon_turns) && steps++ < cfg.max_rollout_steps) {
			const Decision dec = d.decision();
			if(dec.options.empty())
				break;
			size_t pick = SIZE_MAX;
			if(rest && dec.player == me)
				for(size_t k = 0; k < 6 && at + k < rest->size() && pick == SIZE_MAX; ++k) {
					const Step& s = (*rest)[at + k];
					if(s.player != dec.player)
						continue;
					for(size_t o = 0; o < dec.options.size(); ++o)
						if(dec.options[o].label == s.label) {
							pick = o;
							at += k + 1;
							break;
						}
					if(pick == SIZE_MAX && s.type == DecisionType::Place && dec.type == DecisionType::Place) {
						pick = 0;
						at += k + 1;
					}
				}
			if(pick == SIZE_MAX) {
				if(dec.minor || dec.options.size() == 1) {
					pick = 0;
				} else if(dec.player != me) {  // (rest is never followed for them: see the matching above)
					pick = pass_of(dec);
					if(pick == SIZE_MAX)
						pick = 0;
				} else {
					std::vector<double> w(dec.options.size());
					for(size_t i = 0; i < w.size(); ++i)
						w[i] = weight(d, dec, dec.options[i], this_turn);
					pick = weighted_pick(w, rng);
				}
				if(!dec.minor) {
					const size_t bp = battle_pick(d, dec, pick);
					if(bp < dec.options.size())
						pick = bp;
				}
			}
			const Option& o = dec.options[pick];
			Step st = make_step(dec, o, answering(d, dec, o));
			auto resp = o.response;
			if(!d.respond(resp)) {
				// an answer the rules refuse (rare): try the first one
				if(pick == 0 || !d.respond(dec.options[0].response))
					return false;
				st.label = dec.options[0].label;
				resp = dec.options[0].response;
			}
			out.responses.push_back(std::move(resp));
			out.steps.push_back(std::move(st));
			++this_turn;
		}
		if(d.turn() == root_turn + static_cast<uint32_t>(cfg.horizon_turns))
			run_out(d, d.turn());
		uint8_t next = d.turn() >= root_turn + static_cast<uint32_t>(cfg.horizon_turns) ? d.turn_player()
		                                                                                : static_cast<uint8_t>(1 - d.turn_player());
		out.reward = eval_.evaluate(d.board(), me, next, d.ended(), d.winner()).score;
		return true;
	};
	// a duel at the start of step `k` of `line`
	auto at_step = [&](Duel& d, const Trajectory& line, size_t k) {
		std::vector<std::vector<uint8_t>> h = root.history;
		h.insert(h.end(), line.responses.begin(), line.responses.begin() + static_cast<long>(k));
		return d.replay(root.setup, h);
	};
	Trajectory cur = t;
	if(cur.responses.size() != cur.steps.size())
		return false;
	// The line as it goes when the other player passes: the plan can't count on them answering
	// (a line that ends the Main Phase to bait a quick effect, then combos after it, falls apart when
	// they don't). Every alternative below is played the same way.
	{
		Duel d(db_, scripts_);
		d.set_declare_pool(pool_);
		if(!d.replay(root.setup, root.history))
			return false;
		std::mt19937_64 rng(0x5DEECE66Dull);
		Trajectory base;
		base.root = cur.root;
		if(!finish(d, base, &cur.steps, 0, rng))
			return false;
		if(dbg)
			std::fprintf(stderr, "plan: the search's line %.3f, with the opponent passing %.3f\n", cur.reward, base.reward);
		cur = std::move(base);
	}
	unsigned threads = cfg.threads > 0 ? static_cast<unsigned>(cfg.threads)
	                                   : std::clamp(std::thread::hardware_concurrency(), 1u, MAX_DEFAULT_THREADS);
	if(const char* e = std::getenv("YGOE_THREADS"))
		threads = static_cast<unsigned>(std::max(1, std::atoi(e)));
	if(dbg && arrangements && arrangements->empty())
		std::fprintf(stderr, "puzzle: 0 of 0 arrangements of combo pieces played (none playable from this hand)\n");
	if(arrangements && !arrangements->empty()) {
		// on every thread; the planner's own time starts after it
		const auto a0 = std::chrono::steady_clock::now();
		auto a_elapsed = [&] { return std::chrono::duration<double>(std::chrono::steady_clock::now() - a0).count(); };
		std::vector<Trajectory> results(arrangements->size());
		std::vector<char> ok(arrangements->size(), 0);
		std::atomic<size_t> next{0}, tried{0};
		auto work = [&](unsigned tid) {
			std::mt19937_64 rng(0xA55E3B1Eull + tid);
			Duel d(db_, scripts_);
			d.set_declare_pool(pool_);
			while(a_elapsed() < arrange_seconds && !(cfg.cancel && cfg.cancel->load())) {
				const size_t i = next.fetch_add(1);
				if(i >= arrangements->size())
					break;
				std::vector<Step> rest;
				for(const auto& l : (*arrangements)[i])
					{
						Step st;
						st.player = me, st.type = DecisionType::Idle, st.label = l;
						rest.push_back(std::move(st));
					}
				if(!d.replay(root.setup, root.history))
					break;
				results[i].root = cur.root;
				++tried;
				ok[i] = finish(d, results[i], &rest, 0, rng);
			}
		};
		run_workers(std::min<unsigned>(threads, static_cast<unsigned>(arrangements->size())), work);
		size_t best_i = SIZE_MAX;
		for(size_t i = 0; i < results.size(); ++i)
			if(ok[i] && results[i].reward > cur.reward + 1e-6) {
				cur = results[i];
				best_i = i;
			}
		if(dbg)
			std::fprintf(stderr, "puzzle: %zu of %zu arrangements of combo pieces played; %s (%.3f)\n", tried.load(),
			             arrangements->size(), best_i == SIZE_MAX ? "none beats the search's line" : "one beats the search's line",
			             cur.reward);
		t0 = std::chrono::steady_clock::now();
	}
	const double start_reward = cur.reward;
	int tried = 0, better = 0, sweeps = 0;
	// Passes over the line, again while one improves it and there is time: a change late in the line
	// opens new choices earlier ones can use (each pass of 8 Dec found 7-9 better answers).
	for(int sweep_better = 1; sweep_better > 0 && elapsed() < seconds && !(cfg.cancel && cfg.cancel->load());) {
	sweep_better = 0;
	++sweeps;
	for(size_t k = keep_steps; k < cur.steps.size() && elapsed() < seconds && !(cfg.cancel && cfg.cancel->load()); ++k) {
		const Step s = cur.steps[k];
		if(s.player != me || s.minor)
			continue;
		Duel d(db_, scripts_);
		d.set_declare_pool(pool_);
		if(!at_step(d, cur, k))
			break;
		if(d.turn() >= root_turn + static_cast<uint32_t>(cfg.horizon_turns))
			break;
		const Decision dec = d.decision();
		if(dec.player != me || dec.options.size() < 2)
			continue;
		// the other answers, most natural first (a few: the planner has many choices to look at)
		std::vector<std::pair<double, size_t>> alts;
		for(size_t o = 0; o < dec.options.size(); ++o)
			if(dec.options[o].label != s.label)
				alts.push_back({weight(d, dec, dec.options[o], static_cast<int>(k)), o});
		std::stable_sort(alts.begin(), alts.end(), [](auto& a, auto& b) { return a.first > b.first; });
		if(alts.size() > 6)
			alts.resize(6);
		// each answer twice: along the line's later steps, and played freely
		struct Job {
			size_t option;
			bool follow;
		};
		std::vector<Job> jobs;
		for(auto& [w, o] : alts) {
			jobs.push_back({o, true});
			jobs.push_back({o, false});
		}
		std::vector<Trajectory> results(jobs.size());
		std::vector<char> ok(jobs.size(), 0);
		std::atomic<size_t> next{0};
		auto work = [&](unsigned tid) {
			std::mt19937_64 rng(0x9E3779B97F4A7C15ull ^ (k * 131 + tid));
			Duel w(db_, scripts_);
			w.set_declare_pool(pool_);
			while(true) {
				const size_t j = next.fetch_add(1);
				if(j >= jobs.size() || elapsed() > seconds || (cfg.cancel && cfg.cancel->load()))
					break;
				if(!at_step(w, cur, k))
					continue;
				Trajectory out;
				out.root = cur.root;
				out.steps.assign(cur.steps.begin(), cur.steps.begin() + static_cast<long>(k));
				out.responses.assign(cur.responses.begin(), cur.responses.begin() + static_cast<long>(k));
				const Decision wd = w.decision();
				if(jobs[j].option >= wd.options.size())
					continue;
				const Option& o = wd.options[jobs[j].option];
				out.steps.push_back(make_step(wd, o, answering(w, wd, o)));
				out.responses.push_back(o.response);
				if(!w.respond(o.response))
					continue;
				ok[j] = finish(w, out, jobs[j].follow ? &cur.steps : nullptr, k + 1, rng);
				results[j] = std::move(out);
			}
		};
		run_workers(std::min<unsigned>(threads, static_cast<unsigned>(jobs.size())), work);
		tried += static_cast<int>(jobs.size());
		size_t best = SIZE_MAX;
		for(size_t j = 0; j < jobs.size(); ++j)
			if(ok[j] && (best == SIZE_MAX || results[j].reward > results[best].reward))
				best = j;
		if(best != SIZE_MAX && results[best].reward > cur.reward + 0.004) {
			if(dbg)
				std::fprintf(stderr, "plan: step %zu '%s' -> '%s' (%s): %.3f -> %.3f\n", k, s.label.substr(0, 60).c_str(),
				             results[best].steps[k].label.substr(0, 60).c_str(), jobs[best].follow ? "same line after" : "new line after",
				             cur.reward, results[best].reward);
			cur = std::move(results[best]);
			++better;
			++sweep_better;
		}
	}
	}
	if(dbg)
		std::fprintf(stderr, "plan: %d answers tried in %.1fs (%d passes), %d better; %.3f -> %.3f\n", tried, elapsed(), sweeps, better, start_reward, cur.reward);
	const bool changed = better > 0 || cur.responses != t.responses;
	t = std::move(cur);
	return changed;
}

bool Searcher::drop_idle_plays(const RootState& root, Trajectory& t, uint8_t player, int horizon_turns) {
	// From the last play back: a play whose removal leaves the end of the turn as good goes. (The
	// last ones first: taking out a late play can't break an earlier one.)
	bool changed = false;
	int tries = 0;
	std::vector<size_t> starts;
	for(size_t i = 0; i < t.steps.size(); ++i) {
		const Step& s = t.steps[i];
		if(s.type == DecisionType::Idle && s.player != player)
			break;  // the other player's turn
		if(s.player == player && s.type == DecisionType::Idle && !step_phase(s))
			starts.push_back(i);
	}
	for(size_t n = starts.size(); n-- > 0 && tries < 30;) {
		const size_t i = starts[n];
		if(i >= t.steps.size() || t.steps[i].player != player || t.steps[i].type != DecisionType::Idle)
			continue;
		size_t j = i + 1;  // the play with its choices and the chain windows it opened
		bool quiet = true;
		while(j < t.steps.size() && t.steps[j].type != DecisionType::Idle) {
			const Step& x = t.steps[j];
			if(x.player != player && !x.minor && !step_pass(x) && x.type != DecisionType::Place)
				quiet = false;  // the other player answered it: not comparable without it
			++j;
		}
		if(!quiet)
			continue;
		++tries;
		Trajectory cand = t;
		cand.steps.erase(cand.steps.begin() + static_cast<long>(i), cand.steps.begin() + static_cast<long>(j));
		// same end, or better, without it (a small tolerance: the evaluator's noise is not a purpose)
		if(replay_labels(root, cand, player, horizon_turns, t.reward + 0.002, true) && cand.reward >= t.reward - 0.001) {
			if(std::getenv("YGOE_PLAN_DEBUG"))
				std::fprintf(stderr, "plan: dropped '%s' (%.3f -> %.3f)\n", t.steps[i].label.substr(0, 70).c_str(), t.reward, cand.reward);
			t = std::move(cand);
			changed = true;
		}
	}
	return changed;
}

bool ends_turn(const Trajectory& t, uint8_t player) {
	for(const auto& s : t.steps) {
		if(s.player != player || s.minor || step_pass(s))
			continue;
		if(s.type == DecisionType::Idle || s.type == DecisionType::Chain || s.type == DecisionType::Battle ||
		   s.type == DecisionType::EffectYesNo)
			return step_is(s, OptKind::ToEnd, "Go to End Phase");
	}
	return false;
}

bool bounced_back(const Trajectory& t, uint8_t player) {
	bool ended = false;
	for(const auto& s : t.steps) {
		if(s.player != player || s.minor)
			continue;
		if(s.kind == OptKind::ToEnd)
			ended = true;
		else if(ended && s.type == DecisionType::Idle &&
		        (s.kind == OptKind::Summon || s.kind == OptKind::SpSummon || s.kind == OptKind::MSet || s.kind == OptKind::SSet ||
		         s.kind == OptKind::Activate))
			return true;
	}
	return false;
}

std::string first_action(const Trajectory& t, uint8_t player) {
	for(const auto& s : t.steps) {
		if(s.player != player || s.minor || step_pass(s))
			continue;
		if(s.type == DecisionType::Idle || s.type == DecisionType::Chain || s.type == DecisionType::Battle ||
		   s.type == DecisionType::EffectYesNo)
			return s.label;
	}
	return "Pass";
}

std::vector<std::string> describe(const Trajectory& t, uint8_t player, bool include_other, const std::string& other_prefix) {
	std::vector<std::string> lines;
	bool last_mine = false;
	for(const auto& s : t.steps) {
		if(s.minor)
			continue;
		bool mine = s.player == player;
		if(!mine && !include_other)
			continue;
		if(step_pass(s))
			continue;
		bool starts = s.type == DecisionType::Idle || s.type == DecisionType::Chain || s.type == DecisionType::Battle ||
		              s.type == DecisionType::EffectYesNo;
		std::string text = s.label;
		if(s.type == DecisionType::YesNo && text.rfind("Yes: ", 0) == 0)
			text = text.substr(5);
		if(s.answer && mine)
			text = "Answer: " + text;  // interaction with the other player, not the combo
		if(starts || lines.empty() || mine != last_mine) {
			lines.push_back((mine ? "" : other_prefix) + text);
		} else {
			lines.back() += "  →  " + text;
		}
		last_mine = mine;
	}
	return lines;
}

}  // namespace ygoe
