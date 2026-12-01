#include "evaluate.h"
#include "eval_params.h"
#include "nonengine.h"
#include "valuenet.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <map>

#include "ocgapi_constants.h"

namespace ygoe {

namespace {
constexpr uint32_t kStatusDisabled = 0x1;  // STATUS_DISABLED
}

Evaluator::Evaluator(const CardDB& db, const Deck& d0, const Deck& d1) : db_(db) {
	profile_[0] = profile_deck(db, d0);
	profile_[1] = profile_deck(db, d1);
	sets_[0] = dominant_setcodes(db, d0);
	sets_[1] = dominant_setcodes(db, d1);
	const Deck* decks[2] = {&d0, &d1};
	for(int p = 0; p < 2; ++p)
		for(const auto* list : {&decks[p]->main, &decks[p]->extra})
			for(uint32_t code : *list) {
				const CardInfo* c = db.get(db.script_id(code));
				if(!c || !(c->type & TYPE_MONSTER) || !(c->type & TYPE_EFFECT))
					continue;
				++effect_monsters_[p];
				for(int bit = 0; bit < 8; ++bit)
					if(c->attribute & (1u << bit))
						++by_attribute_[p][bit];
			}
	for(int p = 0; p < 2; ++p)
		for(const auto* list : {&decks[p]->main, &decks[p]->extra})
			for(uint32_t code : *list) {
				std::string t = db.text(db.script_id(code));
				for(auto& ch : t)
					ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
				fills_st_zones_[p] = fills_st_zones_[p] || t.find("spell & trap zone as a face-up continuous spell") != std::string::npos;
			}
	// Interruptions that hit a whole column (Infinite Impermanence: negate a monster, and the
	// Spell/Trap Zone cards in its column can't be activated that turn): how likely each deck
	// holds one in its opening six cards.
	for(int p = 0; p < 2; ++p) {
		int k = 0;
		for(uint32_t code : decks[p]->main) {
			const uint32_t sid = db.script_id(code);
			if(!db.cares_about_columns(sid))
				continue;
			const CardRole& r = role(static_cast<uint8_t>(p), sid);
			bool hits = false;
			for(const auto& in : r.interrupts)
				hits = hits || in.kind == Interrupt::NegateEffect;
			k += hits;
		}
		const double n = std::max<size_t>(decks[p]->main.size(), 40);
		column_threat_[p] = k ? 1.0 - std::pow(1.0 - k / n, 6.0) : 0.0;
	}
	net_ = db.value_net();
	params_ = db.eval_params();
	arch_[0] = archetype_key(db, d0);
	arch_[1] = archetype_key(db, d1);
	// B3: each hand trap's measured value in this matchup (nonengine.h), going first and second
	// averaged (the position doesn't say who went first); the whole format when the matchup has
	// too few games. Weighted by the games behind it: none below 10, full from 300.
	if(const NeValues* nv = db.nonengine_values().get()) {
		const uint16_t key[2] = {arch_[0], arch_[1]};
		for(int p = 0; p < 2; ++p)
			for(uint32_t code : decks[p]->main) {
				const uint32_t sid = db.script_id(code);
				if(ht_measured_[p].count(sid) || !role(static_cast<uint8_t>(p), sid).hand_trap)
					continue;
				double sum = 0, games = 0;
				for(uint16_t opp : {key[1 - p], static_cast<uint16_t>(0)}) {
					for(bool first : {true, false})
						if(const NeValues::Entry* e = nv->get(key[p], opp, first, sid); e && e->games >= 10) {
							sum += e->delta * e->games;
							games += e->games;
						}
					if(games > 0)
						break;  // the matchup's own measure when there is one
				}
				ht_measured_[p][sid] = games > 0 ? (sum / games) * std::min(1.0, games / 2 / 300.0) : 0.0;
			}
	}
}

uint32_t Evaluator::locked_attributes(uint64_t hint) const {
	{
		std::lock_guard<std::mutex> lock(mu_);
		auto it = lock_cache_.find(hint);
		if(it != lock_cache_.end())
			return it->second;
	}
	std::string t = db_.description(hint);
	for(auto& ch : t)
		ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
	uint32_t mask = 0;
	if(t.find("cannot activate") != std::string::npos && t.find("monster") != std::string::npos) {
		static const std::pair<const char*, uint32_t> names[] = {
			{"earth", ATTRIBUTE_EARTH}, {"water", ATTRIBUTE_WATER}, {"fire", ATTRIBUTE_FIRE}, {"wind", ATTRIBUTE_WIND},
			{"light", ATTRIBUTE_LIGHT}, {"dark", ATTRIBUTE_DARK}, {"divine", ATTRIBUTE_DIVINE}};
		for(auto& [n, bit] : names)
			if(t.find(n) != std::string::npos)
				mask |= bit;
		// a lock by location ("monsters in your hand, GY, and banishment"), in the high bits
		const size_t in = t.find("monsters in your");
		if(in != std::string::npos) {
			const std::string w = t.substr(in);
			if(w.find("hand") != std::string::npos)
				mask |= static_cast<uint32_t>(LOCATION_HAND) << 16;
			if(w.find("gy") != std::string::npos || w.find("graveyard") != std::string::npos)
				mask |= static_cast<uint32_t>(LOCATION_GRAVE) << 16;
			if(w.find("banish") != std::string::npos)
				mask |= static_cast<uint32_t>(LOCATION_REMOVED) << 16;
		}
	}
	std::lock_guard<std::mutex> lock(mu_);
	lock_cache_[hint] = mask;
	return mask;
}

double Evaluator::measured_hand_trap(uint8_t p, uint32_t code) const {
	auto it = ht_measured_[p & 1].find(db_.script_id(code));
	return it == ht_measured_[p & 1].end() ? 0.0 : it->second;
}

bool Evaluator::effect_locked(const Board& b, uint8_t p, uint32_t code, uint32_t loc) const {
	return effect_locked(b.hints[p & 1], code, loc);
}

bool Evaluator::effect_locked(const std::vector<uint64_t>& hints, uint32_t code, uint32_t loc) const {
	uint32_t locked = 0;
	for(uint64_t h : hints)
		locked |= locked_attributes(h);
	if(!locked)
		return false;
	const CardInfo* c = db_.get(code);
	if(!c || !(c->type & TYPE_MONSTER))
		return false;
	return (c->attribute & locked & 0xffff) || (loc & (locked >> 16));
}

const CardRole& Evaluator::role(uint8_t owner, uint32_t code) const {
	std::lock_guard<std::mutex> lock(mu_);
	auto it = roles_[owner].find(code);
	if(it == roles_[owner].end())
		it = roles_[owner].emplace(code, classify(db_, code, sets_[owner])).first;
	return it->second;
}

Evaluation Evaluator::evaluate(const Board& b, uint8_t me, uint8_t next, bool ended, int winner, bool want_notes) const {
	Evaluation ev;
	if(ended) {
		ev.raw = winner == me ? 50 : (winner == 1 - me ? -50 : 0);
		ev.score = winner == me ? 1.0 : (winner == 1 - me ? 0.0 : 0.5);
		return ev;
	}
	double held_off[2] = {0, 0};  // interruptions the defending side holds
	for(uint8_t p = 0; p < 2; ++p) {
		const bool defending = p != next;
		const DeckProfile& opp = profile_[1 - p];
		double v = 0;
		// Lasting locks on this player ("cannot activate the effects of EARTH... monsters for the
		// rest of the Duel", from activating a Dominus trap from the hand): those monsters'
		// interruptions are gone now, and every later turn loses that share of the deck.
		uint32_t locked = 0;
		for(uint64_t h : b.hints[p])
			locked |= locked_attributes(h);
		if(locked && effect_monsters_[p] > 0) {
			int hit = 0;
			// Share of the deck's effect monsters that lock covers (a monster with several
			// attribute bits counts once per matching bit; attributes are single in practice).
			for(int bit = 0; bit < 8; ++bit)
				if(locked & (1u << bit))
					hit += by_attribute_[p][bit];
			v -= 3.0 * std::min(1.0, double(hit) / effect_monsters_[p]);
		}
		auto locked_out = [&](const CardView& cv) {
			if(!locked)
				return false;
			const CardInfo* c = db_.get(cv.code);
			if(!c || !(c->type & TYPE_MONSTER) || (cv.type & (TYPE_SPELL | TYPE_TRAP)))
				return false;
			return (c->attribute & locked & 0xffff) || (cv.loc & (locked >> 16));
		};
		// Board-dependent parts (CardRole::tiers / rider_type / gy_target).
		auto lower_name = [&](uint32_t code) {
			std::string n = db_.name(code);
			for(auto& ch : n)
				ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
			return n;
		};
		auto count_in = [&](uint32_t loc, const std::string& name, bool monsters) {
			int n = 0;
			auto zone = [&](const std::vector<CardView>& z) {
				for(const auto& c : z) {
					if(!c.code)
						continue;
					const CardInfo* ci = db_.get(c.code);
					if(monsters && !(ci && (ci->type & TYPE_MONSTER)))
						continue;
					if(!name.empty() && lower_name(c.code).find(name) == std::string::npos)
						continue;
					++n;
				}
			};
			if(loc & LOCATION_MZONE)
				zone(b.mzone[p]);
			if(loc & LOCATION_SZONE)
				zone(b.szone[p]);
			if(loc & LOCATION_GRAVE)
				zone(b.grave[p]);
			if(loc & LOCATION_REMOVED)
				zone(b.banished[p]);
			if(loc & LOCATION_HAND)
				zone(b.hand[p]);
			return n;
		};
		auto tier_worth = [&](const CardRole& r) {
			if(r.tiers.empty())
				return 0.0;
			const int n = count_in(r.tier_loc, r.tier_name, r.tier_monsters);
			double w = 0;
			for(const auto& t : r.tiers)
				if(n >= t.min)
					w += t.value;
			return w * (defending ? 1.0 : 0.6);
		};
		bool controls_type[5] = {false, false, false, false, false};  // fusion synchro xyz link (any)
		for(const auto& c : b.mzone[p])
			if(c.code && (c.pos & POS_FACEUP)) {
				const CardInfo* ci = db_.get(c.code);
				const uint32_t ty = ci ? ci->type : 0;
				controls_type[0] |= (ty & TYPE_FUSION) != 0;
				controls_type[1] |= (ty & TYPE_SYNCHRO) != 0;
				controls_type[2] |= (ty & TYPE_XYZ) != 0;
				controls_type[3] |= (ty & TYPE_LINK) != 0;
			}
		auto conditions = [&](const CardRole& r) {
			double f = 1.0;
			if(r.rider_type) {
				const bool ok = (r.rider_type == TYPE_FUSION && controls_type[0]) || (r.rider_type == TYPE_SYNCHRO && controls_type[1]) ||
				                (r.rider_type == TYPE_XYZ && controls_type[2]) || (r.rider_type == TYPE_LINK && controls_type[3]);
				f *= ok ? 1.0 : 0.5;
			}
			if(!r.gy_target.empty() && count_in(LOCATION_GRAVE, r.gy_target, true) == 0)
				f *= 0.5;
			return f;
		};
		// Best interrupt a card offers from where it currently is.
		auto interrupts_from = [&](const CardView& cv, uint32_t loc, const char* where) {
			if(locked_out(cv))
				return 0.0;
			const CardRole& r = role(p, cv.code);
			double best = 0, second = 0;
			const Interrupt* best_in = nullptr;
			for(const auto& in : r.interrupts) {
				if(!(in.range & loc))
					continue;
				double val = interrupt_value(in, opp);
				if(val > best) {
					second = best;
					best = val;
					best_in = &in;
				} else if(val > second) {
					second = val;
				}
			}
			double total = (best + 0.35 * second) * conditions(r);
			// Its once-per-turn uses already spent this turn, during the other player's turn (the
			// one it would interrupt): little left of it until that turn ends (they come back on
			// later turns). Only when all of its interruptions here are once per turn.
			// A column interruption on the field reaches only some of the opponent's cards (an
			// Angelechy Bastion its own column, Castellan the adjacent ones...): with nothing in
			// reach now it is worth less (they will play where it can't reach when they can). A
			// Set Infinite Impermanence also negates the Spell/Trap effects in its column.
			if(best_in && (loc & (LOCATION_MZONE | LOCATION_SZONE))) {
				const ColumnRule& cr = r.column;
				const bool as_monster = loc == LOCATION_MZONE;
				const bool st_card = !(cv.type & TYPE_MONSTER);
				const int col = column_of(cv.con, static_cast<uint8_t>(loc), cv.seq);
				if((cr.mon || cr.st) && col >= 0 && (as_monster || st_card)) {
					const int reach = column_reach(cr, col, b, static_cast<uint8_t>(1 - p));
					total *= reach > 0 ? 1.0 : 0.5;
				}
				if(cr.st_column && loc == LOCATION_SZONE && (cv.pos & POS_FACEDOWN) && col >= 0) {
					ColumnRule same;
					same.st = kColSame;
					total += 0.08 * std::min(2, column_reach(same, col, b, static_cast<uint8_t>(1 - p)));
				}
			}
			if(cv.opt_total > 0 && b.turn_player != p && best_in) {
				bool all_once = true;
				for(const auto& in : r.interrupts)
					if(in.range & loc)
						all_once &= in.once;
				if(all_once)
					total *= 0.2 + 0.8 * double(cv.opt_left) / cv.opt_total;
			}
			if(!defending)
				total *= 0.35;  // on your own turn they mostly protect the combo
			if(want_notes && best_in && defending)
				ev.notes.push_back({p, cv.code, where, best_in->name(), total});
			if(defending)
				held_off[p] += total;
			return total;
		};
		// At low LP, while the other player is about to attack, any monster that can block one
		// attack is worth more (a spare hand trap set or summoned as a wall).
		const double wall = defending && b.lp[p] < 4000 ? 0.45 * (1.0 - std::max(0, b.lp[p]) / 4000.0) : 0.0;
		std::map<uint32_t, int> copies;  // hand traps already counted in this hand
		bool controls = false;  // any card on this player's field
		for(const auto* z : {&b.mzone[p], &b.szone[p]})
			for(const auto& c : *z)
				controls |= c.code != 0;
		for(const auto& cv : b.hand[p]) {
			// "If you control no cards": with a board it can't be used from the hand. A dead card,
			// worth little (the one to discard or shuffle away for a cost).
			if(controls && role(p, cv.code).needs_empty_field) {
				v += defending ? 0.12 : 0.3;
				continue;
			}
			double iv = interrupts_from(cv, LOCATION_HAND, "hand");
			{
				// A Trap usable from the hand: only in the opponent's first turn for some (Opening to
				// e4); and what activating it from there locks costs the deck's own monsters that share
				// (Dominus Impulse in a LIGHT deck is worth little from the hand; Purge there, its full worth).
				const CardRole& hr = role(p, cv.code);
				if(hr.from_hand && hr.from_hand_first_turn && b.turn > 1)
					iv = 0;
				if(hr.from_hand && hr.hand_lock && effect_monsters_[p] > 0) {
					int hit = 0;
					for(int bit = 0; bit < 8; ++bit)
						if(hr.hand_lock & (1u << bit))
							hit += by_attribute_[p][bit];
					iv *= 1.0 - std::min(1.0, double(hit) / effect_monsters_[p]);
				}
				// a lock by location (the deck's hand traps and GY effects, until the end of the next turn)
				if(hr.from_hand && hr.hand_lock_locs)
					iv *= 0.7;
			}
			if(iv > 0 && role(p, cv.code).hand_trap) {
				// A hand trap is worth most where it is: hidden in the hand, used when it counts.
				// A second copy of the same one adds less. What it can stop needs the other player
				// to have something to play: with one card left in their hand it is worth less, with
				// none much less (then a hand trap with ATK, Skull Meister, may be worth more
				// attacking: the search weighs the two).
				int n = copies[cv.code]++;
				const size_t left = b.hand[1 - p].size();
				iv = (iv + 0.15) * (n == 0 ? 1.0 : 0.55) * (left == 0 ? 0.4 : left == 1 ? 0.7 : 1.0);
				// what the card is measured to win in this matchup (B3, eval_params.h), within ±0.35
				if(params_ && params_->hand_trap_prior != 0)
					iv = std::max(0.0, iv + std::clamp(params_->hand_trap_prior * measured_hand_trap(p, cv.code), -0.35, 0.35));
			}
			v += std::max(iv, defending ? 0.3 : 0.55);
		}
		for(const auto& cv : b.mzone[p]) {
			if(!cv.code)
				continue;
			// A monster the other player owns (handed over by an effect) is mostly a body that
			// will go back or be used up; it is not that player's engine.
			if(cv.owner != p) {
				v += 0.1;
				// ...unless it gives them a way to remove one of the owner's cards
				if((cv.pos & POS_FACEUP) && !(cv.status & kStatusDisabled))
					v += role(cv.owner, cv.code).field_removal * (defending ? 0.4 : 1.0);
				continue;
			}
			const bool live = (cv.pos & POS_FACEUP) && !(cv.status & kStatusDisabled);
			double body = (cv.pos & POS_FACEUP) ? 0.35 + 0.35 * std::min(cv.atk, 4000) / 4000.0 : 0.3;
			double iv = (cv.status & kStatusDisabled) ? 0 : interrupts_from(cv, LOCATION_MZONE, "field");
			if(role(p, cv.code).hand_trap && !locked_out(cv)) {
				// On the field a hand trap is seen and can be dealt with before it is used: its effect
				// counts half, and its body only for its ATK (a 0 ATK one, Ash, adds next to nothing;
				// Skull Meister's 1700 is a beater). (At low LP the wall below still counts.) A locked
				// one (a Dominus on its Attribute) is just a monster: the body above.
				body = (cv.pos & POS_FACEUP) ? 0.05 + 0.45 * std::min(cv.atk, 4000) / 4000.0 : 0.05;
				iv *= 0.5;
			}
			body += wall;
			double extra = 0;
			if(live) {
				const CardRole& r = role(p, cv.code);
				extra = r.passive(LOCATION_MZONE) * (defending ? 1.0 : 0.6) + (r.reusable(LOCATION_MZONE) ? 0.08 : 0.0) + tier_worth(r);
			}
			// removing it gives its controller something back (a floater): it holds up better
			// against the other player's turn
			extra += role(p, cv.code).floats * (defending ? 1.0 : 0.4);
			v += body + iv + extra;
		}
		// Tribute readiness: a monster in the hand that needs tributes to be Normal Summoned (Evil
		// Box, Level 6) comes out only with something to tribute on the field. A spare body there (a
		// Set monster, a hand trap, a weak one) makes it a play for the next turn: part of its worth
		// as an attacker. (Without this, the search, which looks to the end of the opponent's reply,
		// never Sets the tribute a turn early, and the monster stays in the hand for the duel.)
		{
			int spare = 0;
			for(const auto& cv : b.mzone[p])
				if(cv.code && cv.owner == p &&
				   (!(cv.pos & POS_FACEUP) || role(p, cv.code).hand_trap || cv.atk < 1200 || (cv.type & TYPE_TOKEN)))
					++spare;
			double ready = 0;
			if(spare > 0)
				for(const auto& cv : b.hand[p]) {
					const CardInfo* c = db_.get(cv.code);
					if(!c || !(c->type & TYPE_MONSTER) || c->is_extra_deck() || (c->type & TYPE_SPSUMMON) || role(p, cv.code).hand_trap)
						continue;
					const int need = c->lv() >= 7 ? 2 : c->lv() >= 5 ? 1 : 0;
					if(need == 0 || spare < need)
						continue;
					ready = std::max(ready, 0.2 + 0.5 * std::min(c->atk, 4000) / 4000.0);
				}
			v += ready;
		}
		for(const auto& cv : b.szone[p]) {
			if(!cv.code)
				continue;
			const bool facedown = cv.pos & POS_FACEDOWN;
			double iv = (cv.status & kStatusDisabled) ? 0 : interrupts_from(cv, LOCATION_SZONE, facedown ? "set" : "S/T zone");
			if(facedown) {
				// Set, a Trap that could wait in the hand takes a zone: one the deck's own cards
				// (Angelechy Synchros placed as Continuous Spells) need.
				const double zone = role(p, cv.code).from_hand ? (fills_st_zones_[p] ? 0.12 : 0.03) : 0.0;
				v += std::max(iv, 0.1) - zone;
				continue;
			}
			// Face-up Spell/Trap Zone cards are worth what they do from there: static effects,
			// effects you can use again, interruptions. A card with nothing to do there (e.g. a
			// monster placed as a Continuous Spell that has no Spell-Zone effect) is nearly dead.
			const CardRole& r = role(p, cv.code);
			double worth = (cv.status & kStatusDisabled) ? 0
			                                             : r.passive(LOCATION_SZONE) + (r.reusable(LOCATION_SZONE) ? 0.15 * conditions(r) : 0.0) +
			                                                   tier_worth(r);
			worth += r.floats * (defending ? 1.0 : 0.4);
			v += std::max(0.05, iv + worth);
		}
		// Facing a deck with a column interruption (Infinite Impermanence): a Set or face-up
		// Spell/Trap that can interrupt, in the same column as a monster that can, is lost with it
		// to one card. Spread them out.
		if(defending && column_threat_[1 - p] > 0) {
			auto col = [](const CardView& c, bool monster) -> int {
				if(monster)
					return c.seq == 5 ? 1 : c.seq == 6 ? 3 : static_cast<int>(c.seq);
				return c.seq < 5 ? static_cast<int>(c.seq) : -1;
			};
			bool key_monster[5] = {false, false, false, false, false};
			for(const auto& cv : b.mzone[p])
				if(cv.code && cv.owner == p && (cv.pos & POS_FACEUP) && !role(p, cv.code).interrupts.empty()) {
					int c = col(cv, true);
					if(c >= 0 && c < 5)
						key_monster[c] = true;
				}
			for(const auto& cv : b.szone[p]) {
				int c = cv.code ? col(cv, false) : -1;
				if(c >= 0 && key_monster[c] && !role(p, cv.code).interrupts.empty())
					v -= 0.15 * column_threat_[1 - p];
			}
		}
		for(const auto& cv : b.grave[p]) {
			// A card with an effect to use from the GY is a resource there (Angelechy Verdict and
			// Disturbance: what Angelechy Problem should discard); most others are spent.
			double iv = interrupts_from(cv, LOCATION_GRAVE, "GY");
			double later = locked_out(cv) ? 0.0 : role(p, cv.code).gy_effect * (defending ? 0.8 : 1.0);
			v += 0.03 + std::max(iv, later);
		}
		v += 0.02 * b.extra[p].size();
		// Cards a cost banished face-down (Pot of Prosperity / Extravagance from the Extra Deck,
		// Pot of Desires from the Deck) are gone for the duel: the deck's own Extra Deck monsters
		// (Angelechy's Synchros: its combo) are a real loss, a generic one little, a second copy
		// less. Cards that left the Extra Deck to be played are not counted: they did their job.
		{
			std::map<uint32_t, int> copies;
			for(const auto& cv : b.banished[p]) {
				if(!cv.code || !(cv.pos & POS_FACEDOWN) || cv.owner != p)
					continue;
				const CardInfo* c = db_.get(cv.code);
				if(!c)
					continue;
				const int n = copies[cv.code]++;
				const bool core = role(p, cv.code).engine;
				if(c->is_extra_deck())
					v -= core ? (n == 0 ? 0.12 : 0.07) : 0.06;  // (a generic one is in the list for a line too)
				else
					v -= core ? 0.015 : 0.005;  // (Pot of Desires's 10: a cost decks accept)
			}
		}
		// Within reach of the other player's column removal on the field (their Angelechy Bastion's
		// column, Castellan's adjacent ones): those cards are the ones it can take.
		{
			const uint8_t o = static_cast<uint8_t>(1 - p);
			int exposed = 0;
			for(const auto& oc : b.mzone[o]) {
				if(!oc.code || !(oc.pos & POS_FACEUP) || (oc.status & 0x1))
					continue;
				const CardRole& orole = role(o, oc.code);
				if(!(orole.column.mon || orole.column.st) || orole.field_removal <= 0)
					continue;
				exposed += std::min(2, column_reach(orole.column, column_of(o, LOCATION_MZONE, oc.seq), b, p));
			}
			v -= 0.06 * std::min(exposed, 4);
		}
		// Life points: worth more the lower they get, so bots push damage and protect themselves.
		if(b.lp[p] <= 0)
			v -= 50;
		else
			v += 2.5 * std::min(b.lp[p], 8000) / 8000.0 - (b.lp[p] <= 2000 ? 0.6 : 0.0);
		// A grind deck: its card advantage (cards in hand and on its field; a card played from the
		// hand to the field still counts, one spent for nothing doesn't).
		if(b.turn >= 2 && grind_[p] > 0) {
			int cards = static_cast<int>(b.hand[p].size());
			for(const auto* z : {&b.mzone[p], &b.szone[p]})
				for(const auto& c : *z)
					cards += c.code && !(c.type & TYPE_TOKEN) ? 1 : 0;
			v += grind_[p] * cards;
		}
		ev.value[p] = v;
	}
	// A free turn: cards in the hand of the player about to take their turn are worth more when
	// nothing on the other side can stop them. Without this, passing with a full hand looks
	// almost even, and giving the opponent cards (e.g. through Mulcharmy Fuwalos draws) looks
	// as costly as leaving them an open field.
	if(next < 2) {
		const uint8_t def = static_cast<uint8_t>(1 - next);
		ev.value[next] += 0.45 * b.hand[next].size() * std::exp(-held_off[def] / 1.5);
	}
	ev.raw = ev.value[me] - ev.value[1 - me];
	// The learned correction (trained so the score predicts who wins), split between the sides.
	if(net_) {
		const double c = net_->has_cards() ? net_->correction(features(b, me, next, ev.value), card_ids(b, me))
		                                   : net_->correction(features(b, me, next, ev.value));
		ev.value[me] += c / 2;
		ev.value[1 - me] -= c / 2;
		ev.raw += c;
	}
	ev.score = 1.0 / (1.0 + std::exp(-ev.raw / 2.5));
	if(want_notes)
		std::sort(ev.notes.begin(), ev.notes.end(), [](auto& a, auto& c) { return a.value > c.value; });
	return ev;
}

namespace {
uint32_t card_hash(uint32_t a, uint32_t b, uint32_t c, uint32_t d) {
	uint64_t h = 0x9E3779B97F4A7C15ull ^ (uint64_t(a) << 48) ^ (uint64_t(b) << 40) ^ (uint64_t(d) << 24) ^ c;
	h ^= h >> 33;
	h *= 0xff51afd7ed558ccdull;
	h ^= h >> 33;
	h *= 0xc4ceb9fe1a85ec53ull;
	h ^= h >> 33;
	return static_cast<uint32_t>(h) & (Evaluator::kCardFeatureDim - 1);
}
}  // namespace

std::vector<uint32_t> Evaluator::card_ids(const Board& b, uint8_t me) const {
	std::vector<uint32_t> ids;
	for(uint8_t side = 0; side < 2; ++side) {
		const uint8_t p = side == 0 ? me : static_cast<uint8_t>(1 - me);
		const uint32_t faces = arch_[1 - p] + 1u;  // +1: 0 is "every matchup"
		auto add = [&](uint32_t code, uint32_t where) {
			if(!code)
				return;
			const uint32_t sid = db_.script_id(code);
			ids.push_back(card_hash(side, where, sid, 0));
			ids.push_back(card_hash(side, where, sid, faces));
		};
		for(const auto& c : b.hand[p])
			add(c.code, 1);
		for(const auto& c : b.mzone[p])
			add(c.code, (c.pos & POS_FACEUP) ? 2 : 3);
		for(const auto& c : b.szone[p])
			add(c.code, (c.pos & POS_FACEUP) ? 4 : 5);
		for(const auto& c : b.grave[p])
			add(c.code, 6);
		for(const auto& c : b.banished[p])
			add(c.code, 7);
		// next turn (C3): each monster in the hand that needs tributes to be Normal Summoned, ready
		// (enough spare monsters on the field) or waiting, by its ATK in 500s: what the search, which
		// looks to the end of the opponent's reply, can't see pay off
		int spare = 0;
		for(const auto& c : b.mzone[p])
			if(c.code && c.owner == p && (!(c.pos & POS_FACEUP) || role(p, c.code).hand_trap || c.atk < 1200 || (c.type & TYPE_TOKEN)))
				++spare;
		for(const auto& c : b.hand[p]) {
			const CardInfo* ci = c.code ? db_.get(c.code) : nullptr;
			if(!ci || !(ci->type & TYPE_MONSTER) || ci->is_extra_deck() || (ci->type & TYPE_SPSUMMON) || ci->lv() < 5)
				continue;
			const int need = ci->lv() >= 7 ? 2 : 1;
			const uint32_t atk = static_cast<uint32_t>(std::min(std::max(ci->atk, 0), 4999) / 500);
			ids.push_back(card_hash(side, spare >= need ? 8 : 9, atk, 0));
			ids.push_back(card_hash(side, spare >= need ? 8 : 9, atk, faces));
		}
	}
	return ids;
}

std::vector<float> Evaluator::features(const Board& b, uint8_t me, uint8_t next, const double value[2]) const {
	std::vector<float> f;
	f.reserve(kFeatures);
	for(uint8_t s : {me, static_cast<uint8_t>(1 - me)}) {
		const uint8_t p = s;
		bool controls = false;
		for(const auto* z : {&b.mzone[p], &b.szone[p]})
			for(const auto& c : *z)
				controls = controls || c.code != 0;
		int hts = 0, hand_iv = 0, dead = 0;
		for(const auto& cv : b.hand[p]) {
			const CardRole& r = role(p, cv.code);
			hts += r.hand_trap;
			hand_iv += !r.interrupts.empty();
			dead += controls && r.needs_empty_field;
		}
		int mons = 0, up = 0, extra_mons = 0, mon_iv = 0;
		double atk = 0, max_atk = 0;
		for(const auto& cv : b.mzone[p]) {
			if(!cv.code)
				continue;
			++mons;
			if(cv.pos & POS_FACEUP) {
				++up;
				atk += cv.atk;
				max_atk = std::max<double>(max_atk, cv.atk);
				mon_iv += !role(p, cv.code).interrupts.empty();
			}
			extra_mons += (cv.type & (TYPE_FUSION | TYPE_SYNCHRO | TYPE_XYZ | TYPE_LINK)) != 0;
		}
		int set_st = 0, set_iv = 0, up_st = 0, field = 0;
		for(const auto& cv : b.szone[p]) {
			if(!cv.code)
				continue;
			if(cv.seq == 5) {
				++field;
				continue;
			}
			if(cv.pos & POS_FACEDOWN) {
				++set_st;
				set_iv += !role(p, cv.code).interrupts.empty();
			} else {
				++up_st;
			}
		}
		int gy_eff = 0;
		for(const auto& cv : b.grave[p])
			gy_eff += role(p, cv.code).gy_effect > 0;
		f.push_back(static_cast<float>(std::min(b.lp[p], 16000) / 8000.0));
		f.push_back(static_cast<float>(b.hand[p].size()));
		f.push_back(static_cast<float>(hts));
		f.push_back(static_cast<float>(hand_iv));
		f.push_back(static_cast<float>(dead));
		f.push_back(static_cast<float>(mons));
		f.push_back(static_cast<float>(up));
		f.push_back(static_cast<float>(atk / 3000.0));
		f.push_back(static_cast<float>(max_atk / 3000.0));
		f.push_back(static_cast<float>(extra_mons));
		f.push_back(static_cast<float>(mon_iv));
		f.push_back(static_cast<float>(set_st));
		f.push_back(static_cast<float>(set_iv));
		f.push_back(static_cast<float>(up_st));
		f.push_back(static_cast<float>(field));
		f.push_back(static_cast<float>(b.grave[p].size() / 10.0));
		f.push_back(static_cast<float>(gy_eff));
		f.push_back(static_cast<float>(b.banished[p].size() / 10.0));
		f.push_back(static_cast<float>(b.deck[p].size() / 40.0));
		f.push_back(static_cast<float>(b.extra[p].size() / 15.0));
		f.push_back(static_cast<float>(b.hints[p].size()));
		f.push_back(static_cast<float>(value[p] / 10.0));
	}
	f.push_back(next == me ? 1.0f : 0.0f);
	f.push_back(b.turn_player == me ? 1.0f : 0.0f);
	f.push_back(static_cast<float>(std::min<uint32_t>(b.turn, 20) / 10.0));
	f.push_back(static_cast<float>((value[me] - value[1 - me]) / 10.0));
	return f;
}

}  // namespace ygoe
